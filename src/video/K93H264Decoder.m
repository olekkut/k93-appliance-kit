/*
 * K93H264Decoder.m
 * K93ApplianceKit v2.0.0 - Dual-mode Apple A5 hardware H.264 decoder:
 *   1. Zero-copy AVSampleBufferDisplayLayer mode (DisplayImmediately)
 *   2. VTDecompressionSession NV12 CVPixelBufferRef callback mode
 *
 * Memory & leak hardening:
 *   - Reusable bounded C99 AVCC staging buffer (zero per-frame NSMutableData churn)
 *   - Zero-alloc raw-byte SPS/PPS deduplication before NSData/formatDesc rebuild
 *   - Direct zero-copy fast path for clean VCL AVCC buffers
 *   - Explicit IOSurface-backed NV12 destination attributes via CoreFoundation
 *   - Synchronous decompression by default (bounded max-2 async if enabled)
 *   - CVPixelBufferPoolFlush(kCVPixelBufferPoolFlushExcessBuffers) on flush,
 *     trimMemory, memory warnings, and session teardown
 *   - @autoreleasepool guards on all decode, configure, lifecycle & VT callbacks
 */

#import "video/K93H264Decoder.h"
#import "video/K93H264Parser.h"
#import <UIKit/UIKit.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static NSString * const kK93H264DecoderErrorDomain = @"K93H264DecoderErrorDomain";

/* Thread-local guard preventing re-entrant VTDecompressionSessionWaitForAsynchronousFrames deadlock */
static pthread_once_t gK93H264TLSOnce = PTHREAD_ONCE_INIT;
static pthread_key_t  gK93H264InCallbackKey;
static int            gK93H264TLSReady = 0;

static void k93H264InitTLSKey(void) {
    if (pthread_key_create(&gK93H264InCallbackKey, NULL) == 0) {
        gK93H264TLSReady = 1;
    }
}

static BOOL k93H264IsInVTCallback(void) {
    pthread_once(&gK93H264TLSOnce, k93H264InitTLSKey);
    return (gK93H264TLSReady && pthread_getspecific(gK93H264InCallbackKey) != NULL);
}

#define K93_H264_ASYNC_SLOTS 16u

/*
 * Retained weak-bridge box passed as VTDecompressionOutputCallbackRecord.decompressionOutputRefCon.
 * Released only AFTER VTDecompressionSessionInvalidate + CFRelease complete, preventing
 * ARC dealloc-resurrection UAF if an async VT callback fires during -dealloc.
 * Also owns per-session atomic inflight-async tracking so fast async callbacks can never
 * race with VTDecompressionSessionDecodeFrame return or cross-contaminate a rebuilt session.
 */
@interface K93H264DecoderCallbackBox : NSObject {
@public
    volatile int32_t  pendingAsync;
    volatile int32_t  slotState[K93_H264_ASYNC_SLOTS];
    volatile uint32_t slotCursor;
}
@property (atomic, weak) K93H264Decoder *decoder;
@end

@implementation K93H264DecoderCallbackBox
@end

static uintptr_t k93H264BoxAcquireAsyncToken(K93H264DecoderCallbackBox *box) {
    if (!box) return 0u;
    uint32_t start = __sync_fetch_and_add(&box->slotCursor, 1u);
    for (uint32_t i = 0u; i < K93_H264_ASYNC_SLOTS; ++i) {
        uint32_t idx = (start + i) % K93_H264_ASYNC_SLOTS;
        if (__sync_bool_compare_and_swap(&box->slotState[idx], 0, 1)) {
            __sync_fetch_and_add(&box->pendingAsync, 1);
            return (uintptr_t)(idx + 1u);
        }
    }
    return 0u;
}

static void k93H264BoxReleaseAsyncToken(K93H264DecoderCallbackBox *box, uintptr_t token) {
    if (!box || token == 0u || token > (uintptr_t)K93_H264_ASYNC_SLOTS) return;
    uint32_t idx = (uint32_t)(token - 1u);
    if (__sync_bool_compare_and_swap(&box->slotState[idx], 1, 0)) {
        __sync_fetch_and_sub(&box->pendingAsync, 1);
    }
}

@interface K93H264Decoder ()
@property (nonatomic, assign, readwrite) K93H264DecoderMode mode;
@property (nonatomic, strong, readwrite) AVSampleBufferDisplayLayer *displayLayer;
@property (nonatomic, copy) NSData *spsData;
@property (nonatomic, copy) NSData *ppsData;
@property (nonatomic, copy) NSData *pendingSPS;
@property (nonatomic, copy) NSData *pendingPPS;
@property (nonatomic, assign) BOOL invalidated;
@property (nonatomic, assign) BOOL displayLayerNeedsKeyframe;
@end

static void k93DecompressionOutputCallback(void *decompressionOutputRefCon,
                                           void *sourceFrameRefCon,
                                           OSStatus status,
                                           VTDecodeInfoFlags infoFlags,
                                           CVImageBufferRef imageBuffer,
                                           CMTime presentationTimeStamp,
                                           CMTime presentationDuration);

static void k93FlushVTPixelBufferPool(VTDecompressionSessionRef sess) {
    if (sess == NULL) {
        return;
    }
    CFTypeRef poolObj = NULL;
    OSStatus st = VTSessionCopyProperty(sess,
                                        kVTDecompressionPropertyKey_PixelBufferPool,
                                        kCFAllocatorDefault,
                                        &poolObj);
    if (poolObj != NULL) {
        if (st == noErr && CFGetTypeID(poolObj) == CVPixelBufferPoolGetTypeID()) {
            CVPixelBufferPoolFlush((CVPixelBufferPoolRef)poolObj,
                                   kCVPixelBufferPoolFlushExcessBuffers);
        }
        CFRelease(poolObj);
    }
}

@implementation K93H264Decoder {
    CMVideoFormatDescriptionRef _formatDesc;
    VTDecompressionSessionRef   _vtSession;
    void                       *_callbackBoxRef;
    NSLock                     *_lock;
    pthread_mutex_t             _stagingMutex;
    K93H264AVCCStaging          _staging;
    K93H264DecodeStateTracker   _state;
    BOOL                        _asynchronousDecompression;
    uint64_t                    _errorCount;
    void (^_onDecodedPixelBuffer)(CVPixelBufferRef pixelBuffer, uint64_t ptsUs);
    void (^_onError)(OSStatus status, NSString *reason);
}

@synthesize onDecodedPixelBuffer = _onDecodedPixelBuffer;
@synthesize onError = _onError;

- (instancetype)initWithMode:(K93H264DecoderMode)mode {
    self = [super init];
    if (!self) {
        return nil;
    }
    _mode = mode;
    _lock = [[NSLock alloc] init];
    pthread_mutex_init(&_stagingMutex, NULL);
    k93_h264_staging_init(&_staging, K93_H264_STAGING_KEEP_MAX_BYTES);
    k93_h264_state_init(&_state);
    _asynchronousDecompression = NO;

    if (_mode == K93H264DecoderModeDisplayLayer) {
        _displayLayer = [[AVSampleBufferDisplayLayer alloc] init];
        _displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
    }

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self
           selector:@selector(handleDidBecomeActive:)
               name:UIApplicationDidBecomeActiveNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(handleDidReceiveMemoryWarning:)
               name:UIApplicationDidReceiveMemoryWarningNotification
             object:nil];
    return self;
}

/* Thread-safe property accessors */
- (uint64_t)decodedFrameCount {
    [_lock lock];
    uint64_t v = _state.decoded_frames;
    [_lock unlock];
    return v;
}

- (uint64_t)droppedFrameCount {
    [_lock lock];
    uint64_t v = _state.dropped_frames;
    [_lock unlock];
    return v;
}

- (uint64_t)errorCount {
    [_lock lock];
    uint64_t v = _errorCount;
    [_lock unlock];
    return v;
}

- (uint64_t)recoveryCount {
    [_lock lock];
    uint64_t v = _state.recoveries;
    [_lock unlock];
    return v;
}

- (size_t)stagingBufferCapacity {
    pthread_mutex_lock(&_stagingMutex);
    size_t cap = _staging.cap;
    pthread_mutex_unlock(&_stagingMutex);
    return cap;
}

- (BOOL)asynchronousDecompression {
    [_lock lock];
    BOOL v = _asynchronousDecompression;
    [_lock unlock];
    return v;
}

- (void)setAsynchronousDecompression:(BOOL)asynchronousDecompression {
    [_lock lock];
    _asynchronousDecompression = asynchronousDecompression;
    [_lock unlock];
}

- (void (^)(CVPixelBufferRef, uint64_t))onDecodedPixelBuffer {
    [_lock lock];
    void (^cb)(CVPixelBufferRef, uint64_t) = _onDecodedPixelBuffer;
    [_lock unlock];
    return cb;
}

- (void)setOnDecodedPixelBuffer:(void (^)(CVPixelBufferRef, uint64_t))onDecodedPixelBuffer {
    void (^copied)(CVPixelBufferRef, uint64_t) = [onDecodedPixelBuffer copy];
    void (^oldCb)(CVPixelBufferRef, uint64_t) = nil;
    [_lock lock];
    oldCb = _onDecodedPixelBuffer;
    _onDecodedPixelBuffer = copied;
    [_lock unlock];
    (void)oldCb;
}

- (void (^)(OSStatus, NSString *))onError {
    [_lock lock];
    void (^cb)(OSStatus, NSString *) = _onError;
    [_lock unlock];
    return cb;
}

- (void)setOnError:(void (^)(OSStatus, NSString *))onError {
    void (^copied)(OSStatus, NSString *) = [onError copy];
    void (^oldCb)(OSStatus, NSString *) = nil;
    [_lock lock];
    oldCb = _onError;
    _onError = copied;
    [_lock unlock];
    (void)oldCb;
}

- (void)handleDidBecomeActive:(NSNotification *)note {
    (void)note;
    @autoreleasepool {
        /* iOS 8 invalidates VideoToolbox hardware sessions & DisplayLayer state across backgrounding */
        [_lock lock];
        if (!_invalidated) {
            if (_mode == K93H264DecoderModePixelBuffer && _vtSession != NULL) {
                k93_h264_state_mark_recovery_needed(&_state);
            } else if (_mode == K93H264DecoderModeDisplayLayer) {
                [_displayLayer flush];
                _displayLayerNeedsKeyframe = YES;
            }
        }
        [_lock unlock];
    }
}

- (void)handleDidReceiveMemoryWarning:(NSNotification *)note {
    (void)note;
    /* Defer off main thread so WaitForAsynchronousFrames never deadlocks with
     * a user decode callback calling dispatch_sync(dispatch_get_main_queue(), ...). */
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
        @autoreleasepool {
            [weakSelf trimMemory];
        }
    });
}

- (BOOL)isConfigured {
    [_lock lock];
    BOOL ok = (_formatDesc != NULL);
    [_lock unlock];
    return ok;
}

- (NSError *)errorWithStatus:(OSStatus)status reason:(NSString *)reason {
    return [NSError errorWithDomain:kK93H264DecoderErrorDomain
                               code:(NSInteger)status
                           userInfo:@{ NSLocalizedDescriptionKey: reason ?: @"H.264 decode error" }];
}

/* Always invoked OUTSIDE _lock so user error callbacks can safely call locked methods. */
- (void)notifyErrorStatus:(OSStatus)status reason:(NSString *)reason {
    [_lock lock];
    _errorCount++;
    void (^cb)(OSStatus, NSString *) = _onError;
    [_lock unlock];
    if (cb) {
        cb(status, reason);
    }
}

/* Must be called with _lock held; returns detached session & box to be destroyed OUTSIDE _lock. */
- (void)detachVTSessionLocked:(VTDecompressionSessionRef *)outSess callbackBox:(void **)outBox {
    *outSess = _vtSession;
    *outBox = _callbackBoxRef;
    if (_callbackBoxRef != NULL) {
        /* Nil weak back-pointer immediately BEFORE unlocking so pending oldSess callbacks
         * cannot mutate state or corrupt a newly installed session while draining. */
        ((__bridge K93H264DecoderCallbackBox *)_callbackBoxRef).decoder = nil;
    }
    _vtSession = NULL;
    _callbackBoxRef = NULL;
}

/* Always called OUTSIDE _lock to guarantee zero deadlock with async VT callbacks. */
- (void)destroyDetachedSession:(VTDecompressionSessionRef)sess callbackBox:(void *)boxRef {
    if (sess == NULL && boxRef == NULL) {
        return;
    }
    if (k93H264IsInVTCallback()) {
        /* Re-entrant teardown from inside VT output callback: defer Wait/Invalidate off VT queue. */
        dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
            @autoreleasepool {
                if (sess != NULL) {
                    VTDecompressionSessionWaitForAsynchronousFrames(sess);
                    k93FlushVTPixelBufferPool(sess);
                    VTDecompressionSessionInvalidate(sess);
                    CFRelease(sess);
                }
                if (boxRef != NULL) {
                    K93H264DecoderCallbackBox *box = (__bridge_transfer K93H264DecoderCallbackBox *)boxRef;
                    box.decoder = nil;
                }
            }
        });
        return;
    }
    if (sess != NULL) {
        VTDecompressionSessionWaitForAsynchronousFrames(sess);
        k93FlushVTPixelBufferPool(sess);
        VTDecompressionSessionInvalidate(sess);
        CFRelease(sess);
    }
    if (boxRef != NULL) {
        K93H264DecoderCallbackBox *box = (__bridge_transfer K93H264DecoderCallbackBox *)boxRef;
        box.decoder = nil;
    }
}

/* Creates a new VTDecompressionSession OUTSIDE _lock using a retained formatDesc, then swaps under _lock. */
- (BOOL)rebuildVTSessionWithFormatDesc:(CMVideoFormatDescriptionRef)fmtDesc
                                 error:(NSError **)error {
    if (fmtDesc == NULL) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Format description not configured"];
        }
        return NO;
    }

    NSError *localErr = nil;
    BOOL ok = NO;
    @autoreleasepool {
        int32_t pixFmt = (int32_t)kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        CFNumberRef pixFmtNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixFmt);
        CFDictionaryRef ioSurfaceProps = CFDictionaryCreate(kCFAllocatorDefault,
                                                            NULL,
                                                            NULL,
                                                            0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
        CFDictionaryRef destAttrs = NULL;
        if (pixFmtNum != NULL && ioSurfaceProps != NULL) {
            const void *keys[3] = {
                kCVPixelBufferPixelFormatTypeKey,
                kCVPixelBufferOpenGLESCompatibilityKey,
                kCVPixelBufferIOSurfacePropertiesKey
            };
            const void *vals[3] = {
                pixFmtNum,
                kCFBooleanTrue,
                ioSurfaceProps
            };
            destAttrs = CFDictionaryCreate(kCFAllocatorDefault,
                                           keys,
                                           vals,
                                           3,
                                           &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
        }

        if (destAttrs == NULL) {
            if (ioSurfaceProps != NULL) CFRelease(ioSurfaceProps);
            if (pixFmtNum != NULL) CFRelease(pixFmtNum);
            localErr = [self errorWithStatus:kVTAllocationFailedErr
                                      reason:@"Failed to allocate VT destination attributes"];
            ok = NO;
        } else {
            K93H264DecoderCallbackBox *box = [[K93H264DecoderCallbackBox alloc] init];
            box.decoder = self;
            void *boxRef = (__bridge_retained void *)box;

            VTDecompressionOutputCallbackRecord cbRecord;
            cbRecord.decompressionOutputCallback = k93DecompressionOutputCallback;
            cbRecord.decompressionOutputRefCon = boxRef;

            VTDecompressionSessionRef newSess = NULL;
            OSStatus status = VTDecompressionSessionCreate(kCFAllocatorDefault,
                                                           fmtDesc,
                                                           NULL,
                                                           destAttrs,
                                                           &cbRecord,
                                                           &newSess);
            CFRelease(destAttrs);
            CFRelease(ioSurfaceProps);
            CFRelease(pixFmtNum);

            if (status != noErr || newSess == NULL) {
                if (newSess != NULL) {
                    VTDecompressionSessionInvalidate(newSess);
                    CFRelease(newSess);
                }
                K93H264DecoderCallbackBox *drop = (__bridge_transfer K93H264DecoderCallbackBox *)boxRef;
                drop.decoder = nil;
                NSString *msg = [NSString stringWithFormat:@"VTDecompressionSessionCreate failed (%ld)",
                                 (long)status];
                [self notifyErrorStatus:status reason:msg];
                localErr = [self errorWithStatus:status reason:msg];
                ok = NO;
            } else {
                VTSessionSetProperty(newSess, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);

                VTDecompressionSessionRef oldSess = NULL;
                void *oldBox = NULL;
                BOOL discarded = NO;

                [_lock lock];
                if (_invalidated) {
                    discarded = YES;
                } else {
                    [self detachVTSessionLocked:&oldSess callbackBox:&oldBox];
                    _vtSession = newSess;
                    _callbackBoxRef = boxRef;
                    _state.needs_session_rebuild = 0;
                }
                [_lock unlock];

                if (discarded) {
                    [self destroyDetachedSession:newSess callbackBox:boxRef];
                    localErr = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
                    ok = NO;
                } else {
                    [self destroyDetachedSession:oldSess callbackBox:oldBox];
                    ok = YES;
                }
            }
        }
    }
    if (!ok && error && localErr) {
        *error = localErr;
    }
    return ok;
}

- (BOOL)configureWithSPS:(NSData *)sps pps:(NSData *)pps error:(NSError **)error {
    if (!sps || sps.length == 0 || !pps || pps.length == 0) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"SPS and PPS must be non-empty"];
        }
        return NO;
    }

    NSError *localErr = nil;
    BOOL ok = NO;
    @autoreleasepool {
        [_lock lock];
        if (_invalidated) {
            [_lock unlock];
            localErr = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
            ok = NO;
        } else if (_formatDesc != NULL &&
                   [_spsData isEqualToData:sps] &&
                   [_ppsData isEqualToData:pps] &&
                   !_state.needs_session_rebuild &&
                   (_mode == K93H264DecoderModeDisplayLayer || _vtSession != NULL)) {
            [_lock unlock];
            ok = YES;
        } else {
            VTDecompressionSessionRef existingSess = NULL;
            if (_mode == K93H264DecoderModePixelBuffer &&
                _vtSession != NULL &&
                !_state.needs_session_rebuild) {
                existingSess = _vtSession;
                CFRetain(existingSess);
            }
            [_lock unlock];

            const uint8_t *paramSetPtrs[2] = {
                (const uint8_t *)sps.bytes,
                (const uint8_t *)pps.bytes
            };
            const size_t paramSetSizes[2] = {
                (size_t)sps.length,
                (size_t)pps.length
            };

            CMVideoFormatDescriptionRef newDesc = NULL;
            OSStatus status = CMVideoFormatDescriptionCreateFromH264ParameterSets(
                kCFAllocatorDefault,
                2,
                paramSetPtrs,
                paramSetSizes,
                4,
                &newDesc);

            if (status != noErr || newDesc == NULL) {
                if (newDesc != NULL) {
                    CFRelease(newDesc);
                }
                if (existingSess != NULL) {
                    CFRelease(existingSess);
                }
                NSString *msg = [NSString stringWithFormat:@"CMVideoFormatDescriptionCreateFromH264ParameterSets failed (%ld)",
                                 (long)status];
                [self notifyErrorStatus:status reason:msg];
                localErr = [self errorWithStatus:status reason:msg];
                ok = NO;
            } else {
                BOOL canReuseSession = NO;
                uintptr_t existingSessId = (uintptr_t)existingSess;
                if (existingSess != NULL) {
                    canReuseSession = VTDecompressionSessionCanAcceptFormatDescription(existingSess, newDesc) ? YES : NO;
                    CFRelease(existingSess);
                    existingSess = NULL;
                }

                VTDecompressionSessionRef oldSess = NULL;
                void *oldBox = NULL;
                CMVideoFormatDescriptionRef oldDesc = NULL;
                BOOL needPixelBufferSession = NO;
                BOOL wasInvalidated = NO;

                [_lock lock];
                if (_invalidated) {
                    wasInvalidated = YES;
                } else {
                    BOOL keepCurrentSess = (canReuseSession &&
                                            _mode == K93H264DecoderModePixelBuffer &&
                                            _vtSession != NULL &&
                                            (uintptr_t)_vtSession == existingSessId &&
                                            !_state.needs_session_rebuild);
                    if (!keepCurrentSess) {
                        [self detachVTSessionLocked:&oldSess callbackBox:&oldBox];
                    }
                    oldDesc = _formatDesc;
                    _formatDesc = newDesc;
                    _spsData = [sps copy];
                    _ppsData = [pps copy];
                    _pendingSPS = nil;
                    _pendingPPS = nil;
                    k93_h264_state_on_configured(&_state,
                                                 (const uint8_t *)_spsData.bytes,
                                                 (size_t)_spsData.length,
                                                 (const uint8_t *)_ppsData.bytes,
                                                 (size_t)_ppsData.length);
                    if (_mode == K93H264DecoderModePixelBuffer && !keepCurrentSess) {
                        CFRetain(newDesc);
                        needPixelBufferSession = YES;
                    }
                }
                [_lock unlock];

                if (wasInvalidated) {
                    CFRelease(newDesc);
                    localErr = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
                    ok = NO;
                } else {
                    [self destroyDetachedSession:oldSess callbackBox:oldBox];
                    if (oldDesc != NULL) {
                        CFRelease(oldDesc);
                    }
                    if (needPixelBufferSession) {
                        ok = [self rebuildVTSessionWithFormatDesc:newDesc error:&localErr];
                        CFRelease(newDesc);
                    } else {
                        ok = YES;
                    }
                }
            }
        }
    }
    if (!ok && error && localErr) {
        *error = localErr;
    }
    return ok;
}

/*
 * Builds a CMSampleBufferRef + retained CMVideoFormatDescriptionRef from AVCC
 * VCL bytes without invoking any user callbacks (safe to run while staging
 * buffer is borrowed, then release staging buffer BEFORE submitting to VT).
 */
- (BOOL)createSampleBufferFromVCLAVCC:(const uint8_t *)vclBytes
                               length:(size_t)vclLen
                                ptsUs:(uint64_t)ptsUs
                           isKeyframe:(BOOL)isKeyframe
                         outSampleBuf:(CMSampleBufferRef *)outSampleBuf
                        outFormatDesc:(CMVideoFormatDescriptionRef *)outFormatDesc
                                error:(NSError **)error {
    if (outSampleBuf) *outSampleBuf = NULL;
    if (outFormatDesc) *outFormatDesc = NULL;

    if (!vclBytes || vclLen == 0u || !outSampleBuf || !outFormatDesc) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Empty VCL payload"];
        }
        return NO;
    }

    CMVideoFormatDescriptionRef fmtDesc = NULL;
    [_lock lock];
    if (!_invalidated && _formatDesc != NULL) {
        fmtDesc = _formatDesc;
        CFRetain(fmtDesc);
    }
    [_lock unlock];

    if (fmtDesc == NULL) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Decoder not configured or invalidated"];
        }
        return NO;
    }

    CMBlockBufferRef blockBuf = NULL;
    OSStatus status = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault,
                                                         NULL,
                                                         vclLen,
                                                         kCFAllocatorDefault,
                                                         NULL,
                                                         0,
                                                         vclLen,
                                                         kCMBlockBufferAssureMemoryNowFlag,
                                                         &blockBuf);
    if (status != noErr || blockBuf == NULL) {
        CFRelease(fmtDesc);
        if (error) {
            *error = [self errorWithStatus:status reason:@"CMBlockBufferCreateWithMemoryBlock failed"];
        }
        return NO;
    }

    status = CMBlockBufferReplaceDataBytes(vclBytes, blockBuf, 0, vclLen);
    if (status != noErr) {
        CFRelease(blockBuf);
        CFRelease(fmtDesc);
        if (error) {
            *error = [self errorWithStatus:status reason:@"CMBlockBufferReplaceDataBytes failed"];
        }
        return NO;
    }

    CMSampleTimingInfo timing;
    timing.duration = kCMTimeInvalid;
    timing.presentationTimeStamp = CMTimeMake((int64_t)ptsUs, 1000000);
    timing.decodeTimeStamp = kCMTimeInvalid;

    size_t sampleSize = vclLen;
    CMSampleBufferRef sampleBuf = NULL;
    status = CMSampleBufferCreate(kCFAllocatorDefault,
                                  blockBuf,
                                  true,
                                  NULL,
                                  NULL,
                                  fmtDesc,
                                  1,
                                  1,
                                  &timing,
                                  1,
                                  &sampleSize,
                                  &sampleBuf);
    CFRelease(blockBuf);

    if (status != noErr || sampleBuf == NULL) {
        CFRelease(fmtDesc);
        if (error) {
            *error = [self errorWithStatus:status reason:@"CMSampleBufferCreate failed"];
        }
        return NO;
    }

    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuf, true);
    if (attachments && CFArrayGetCount(attachments) > 0) {
        CFMutableDictionaryRef dict =
            (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
        if (_mode == K93H264DecoderModeDisplayLayer) {
            CFDictionarySetValue(dict, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
        }
        if (!isKeyframe) {
            CFDictionarySetValue(dict, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
        }
    }

    *outSampleBuf = sampleBuf;
    *outFormatDesc = fmtDesc;
    return YES;
}

/* Consumes and ALWAYS releases both `sampleBuf` and `fmtDesc`. */
- (BOOL)submitSampleBuffer:(CMSampleBufferRef)sampleBuf
                formatDesc:(CMVideoFormatDescriptionRef)fmtDesc
                isKeyframe:(BOOL)isKeyframe
                     error:(NSError **)error {
    if (sampleBuf == NULL || fmtDesc == NULL) {
        if (sampleBuf != NULL) CFRelease(sampleBuf);
        if (fmtDesc != NULL) CFRelease(fmtDesc);
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Invalid sample buffer"];
        }
        return NO;
    }

    if (_mode == K93H264DecoderModeDisplayLayer) {
        CFRelease(fmtDesc);
        BOOL dropNonIDR = NO;
        BOOL failedAfterFlush = NO;
        OSStatus dlErr = noErr;

        [_lock lock];
        if (_invalidated) {
            [_lock unlock];
            CFRelease(sampleBuf);
            if (error) {
                *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
            }
            return NO;
        }
        if (_displayLayer.status == AVQueuedSampleBufferRenderingStatusFailed) {
            [_displayLayer flush];
            _state.recoveries++;
            _displayLayerNeedsKeyframe = YES;
        }
        if (_displayLayerNeedsKeyframe && !isKeyframe) {
            dropNonIDR = YES;
            _state.dropped_frames++;
        } else if (!_displayLayer.isReadyForMoreMediaData) {
            if (isKeyframe) {
                /* Flush stale backlog before enqueuing fresh keyframe to bound RAM & latency */
                [_displayLayer flush];
                if (_displayLayer.status == AVQueuedSampleBufferRenderingStatusFailed) {
                    failedAfterFlush = YES;
                    dlErr = (OSStatus)(_displayLayer.error ? _displayLayer.error.code : kVTInvalidSessionErr);
                } else {
                    _displayLayerNeedsKeyframe = NO;
                    [_displayLayer enqueueSampleBuffer:sampleBuf];
                    _state.decoded_frames++;
                }
            } else {
                dropNonIDR = YES;
                _displayLayerNeedsKeyframe = YES;
                _state.dropped_frames++;
            }
        } else {
            if (_displayLayer.status == AVQueuedSampleBufferRenderingStatusFailed) {
                failedAfterFlush = YES;
                dlErr = (OSStatus)(_displayLayer.error ? _displayLayer.error.code : kVTInvalidSessionErr);
            } else {
                _displayLayerNeedsKeyframe = NO;
                [_displayLayer enqueueSampleBuffer:sampleBuf];
                _state.decoded_frames++;
            }
        }
        [_lock unlock];

        CFRelease(sampleBuf);
        if (dropNonIDR) {
            return YES;
        }
        if (failedAfterFlush) {
            NSString *msg = @"AVSampleBufferDisplayLayer remained in Failed status after flush";
            [self notifyErrorStatus:dlErr reason:msg];
            if (error) {
                *error = [self errorWithStatus:dlErr reason:msg];
            }
            return NO;
        }
        return YES;
    }

    /* PixelBuffer VTDecompressionSession mode */
    VTDecompressionSessionRef sess = NULL;
    K93H264DecoderCallbackBox *sessBox = nil;
    BOOL needRebuild = NO;
    BOOL dropBeforeKeyframe = NO;
    BOOL useAsync = NO;
    BOOL waitAsyncFirst = NO;

    [_lock lock];
    if (_invalidated) {
        [_lock unlock];
        CFRelease(sampleBuf);
        CFRelease(fmtDesc);
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
        }
        return NO;
    }
    if (k93_h264_state_should_drop_before_keyframe(&_state, isKeyframe ? 1 : 0)) {
        dropBeforeKeyframe = YES;
    } else if (_state.needs_session_rebuild || _vtSession == NULL) {
        needRebuild = YES;
        useAsync = _asynchronousDecompression;
    } else {
        sess = _vtSession;
        CFRetain(sess);
        if (_callbackBoxRef != NULL) {
            sessBox = (__bridge K93H264DecoderCallbackBox *)_callbackBoxRef;
        }
        useAsync = _asynchronousDecompression;
        if (useAsync && sessBox != nil &&
            __sync_add_and_fetch(&sessBox->pendingAsync, 0) >= K93_H264_ASYNC_MAX_INFLIGHT) {
            waitAsyncFirst = YES;
        }
    }
    [_lock unlock];

    if (dropBeforeKeyframe) {
        CFRelease(sampleBuf);
        CFRelease(fmtDesc);
        return YES;
    }

    if (needRebuild) {
        if (![self rebuildVTSessionWithFormatDesc:fmtDesc error:error]) {
            CFRelease(sampleBuf);
            CFRelease(fmtDesc);
            return NO;
        }
        [_lock lock];
        _state.recoveries++;
        if (!_invalidated && _vtSession != NULL) {
            sess = _vtSession;
            CFRetain(sess);
            if (_callbackBoxRef != NULL) {
                sessBox = (__bridge K93H264DecoderCallbackBox *)_callbackBoxRef;
            }
            useAsync = _asynchronousDecompression;
        }
        [_lock unlock];
    }

    if (sess == NULL) {
        CFRelease(sampleBuf);
        CFRelease(fmtDesc);
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder session unavailable"];
        }
        return NO;
    }

    if (waitAsyncFirst && !k93H264IsInVTCallback()) {
        VTDecompressionSessionWaitForAsynchronousFrames(sess);
    }

    VTDecodeFrameFlags flags = useAsync ? kVTDecodeFrame_EnableAsynchronousDecompression : 0;
    VTDecodeInfoFlags infoOut = 0;
    uintptr_t asyncToken = (useAsync && sessBox != nil) ? k93H264BoxAcquireAsyncToken(sessBox) : 0u;
    OSStatus status = VTDecompressionSessionDecodeFrame(sess,
                                                        sampleBuf,
                                                        flags,
                                                        (void *)asyncToken,
                                                        &infoOut);
    if (asyncToken != 0u && (status != noErr || (infoOut & kVTDecodeInfo_Asynchronous) == 0)) {
        /* Safe idempotent release: if callback already ran synchronously, CAS is a no-op. */
        k93H264BoxReleaseAsyncToken(sessBox, asyncToken);
    }
    CFRelease(sess);
    sess = NULL;
    sessBox = nil;

    BOOL notifiedError = NO;
    /* Automatic recovery on -12909 (bad data), -12903 (invalid session), or -12911 (malfunction) */
    if (status == kVTInvalidSessionErr ||
        status == kVTVideoDecoderBadDataErr ||
        status == kVTVideoDecoderMalfunctionErr) {
        NSString *msg = [NSString stringWithFormat:@"VTDecompressionSessionDecodeFrame error (%ld); recovering",
                         (long)status];
        [self notifyErrorStatus:status reason:msg];
        notifiedError = YES;
        [_lock lock];
        _state.recoveries++;
        k93_h264_state_mark_recovery_needed(&_state);
        [_lock unlock];

        if ([self rebuildVTSessionWithFormatDesc:fmtDesc error:NULL]) {
            if (isKeyframe) {
                [_lock lock];
                _state.needs_keyframe = 0;
                if (!_invalidated && _vtSession != NULL) {
                    sess = _vtSession;
                    CFRetain(sess);
                    if (_callbackBoxRef != NULL) {
                        sessBox = (__bridge K93H264DecoderCallbackBox *)_callbackBoxRef;
                    }
                }
                [_lock unlock];
                if (sess != NULL) {
                    infoOut = 0;
                    uintptr_t retryToken = (useAsync && sessBox != nil) ? k93H264BoxAcquireAsyncToken(sessBox) : 0u;
                    status = VTDecompressionSessionDecodeFrame(sess,
                                                               sampleBuf,
                                                               flags,
                                                               (void *)retryToken,
                                                               &infoOut);
                    if (retryToken != 0u && (status != noErr || (infoOut & kVTDecodeInfo_Asynchronous) == 0)) {
                        k93H264BoxReleaseAsyncToken(sessBox, retryToken);
                    }
                    CFRelease(sess);
                    sess = NULL;
                    sessBox = nil;
                    if (status != noErr) {
                        notifiedError = NO;
                    }
                }
            }
        }
    }

    CFRelease(sampleBuf);
    CFRelease(fmtDesc);

    if (status != noErr) {
        NSString *msg = [NSString stringWithFormat:@"VTDecompressionSessionDecodeFrame failed (%ld)",
                         (long)status];
        if (!notifiedError) {
            [self notifyErrorStatus:status reason:msg];
        }
        if (error) {
            *error = [self errorWithStatus:status reason:msg];
        }
        return NO;
    }

    return YES;
}

- (BOOL)applyScannedSPS:(const uint8_t *)spsPtr
                 spsLen:(size_t)spsLen
                    pps:(const uint8_t *)ppsPtr
                 ppsLen:(size_t)ppsLen
                 hasVCL:(BOOL)hasVCL
                  error:(NSError **)error {
    if (!spsPtr && !ppsPtr) {
        return YES;
    }

    NSData *useSPS = nil;
    NSData *usePPS = nil;
    BOOL shouldConfigure = NO;

    [_lock lock];
    if (_invalidated) {
        [_lock unlock];
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
        }
        return NO;
    }

    /* Zero-alloc fast path: steady-state keyframes repeating identical SPS+PPS */
    BOOL spsSame = (spsPtr != NULL && spsLen > 0u && _spsData != nil &&
                    _spsData.length == spsLen &&
                    memcmp(_spsData.bytes, spsPtr, spsLen) == 0);
    BOOL ppsSame = (ppsPtr != NULL && ppsLen > 0u && _ppsData != nil &&
                    _ppsData.length == ppsLen &&
                    memcmp(_ppsData.bytes, ppsPtr, ppsLen) == 0);

    if (spsPtr != NULL && ppsPtr != NULL && spsSame && ppsSame &&
        _formatDesc != NULL &&
        !_state.needs_session_rebuild &&
        (_mode == K93H264DecoderModeDisplayLayer || _vtSession != NULL)) {
        [_lock unlock];
        return YES;
    }

    BOOL spsChangedStandalone = (spsPtr != NULL && spsLen > 0u && !spsSame && ppsPtr == NULL);
    if (spsPtr != NULL && spsLen > 0u) {
        _pendingSPS = spsSame ? _spsData : [NSData dataWithBytes:spsPtr length:spsLen];
        if (spsChangedStandalone && !hasVCL) {
            /* Standalone changed SPS arriving before its paired PPS: wait for new PPS. */
            _pendingPPS = nil;
        }
    }
    if (ppsPtr != NULL && ppsLen > 0u) {
        _pendingPPS = ppsSame ? _ppsData : [NSData dataWithBytes:ppsPtr length:ppsLen];
    }

    NSData *candSPS = _pendingSPS ?: _spsData;
    NSData *candPPS = _pendingPPS ?: (spsChangedStandalone && !hasVCL ? nil : _ppsData);
    if (candSPS.length > 0 && candPPS.length > 0) {
        BOOL needApply = (_formatDesc == NULL ||
                          _state.needs_session_rebuild ||
                          (_mode == K93H264DecoderModePixelBuffer && _vtSession == NULL) ||
                          ![_spsData isEqualToData:candSPS] ||
                          ![_ppsData isEqualToData:candPPS]);
        if (needApply) {
            useSPS = candSPS;
            usePPS = candPPS;
            shouldConfigure = YES;
        }
    }
    [_lock unlock];

    if (shouldConfigure) {
        return [self configureWithSPS:useSPS pps:usePPS error:error];
    }
    return YES;
}

- (BOOL)decodeAnnexBBytes:(const uint8_t *)bytes
                   length:(size_t)length
                    ptsUs:(uint64_t)ptsUs
                    error:(NSError **)error {
    if (!bytes || length == 0u) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Empty Annex-B frame"];
        }
        return NO;
    }

    NSError *localErr = nil;
    BOOL ok = NO;
    @autoreleasepool {
        K93H264AccessUnitScan scan;
        if (k93_h264_scan_annexb_au(bytes, length, &scan) != 0) {
            localErr = [self errorWithStatus:kVTParameterErr reason:@"Malformed Annex-B frame"];
            ok = NO;
        } else if (![self applyScannedSPS:scan.sps spsLen:scan.sps_len
                                      pps:scan.pps ppsLen:scan.pps_len
                                   hasVCL:(scan.has_vcl ? YES : NO)
                                    error:&localErr]) {
            ok = NO;
        } else if (!scan.has_vcl) {
            if (scan.sps != NULL || scan.pps != NULL || scan.has_sei) {
                ok = YES;
            } else {
                localErr = [self errorWithStatus:kVTParameterErr
                                          reason:@"No H.264 NAL units found in Annex-B buffer"];
                ok = NO;
            }
        } else {
            CMSampleBufferRef sampleBuf = NULL;
            CMVideoFormatDescriptionRef fmtDesc = NULL;
            BOOL built = NO;

            pthread_mutex_lock(&_stagingMutex);
            int isTransient = 0;
            uint8_t *dst = k93_h264_staging_acquire(&_staging, scan.vcl_avcc_bytes, &isTransient);
            if (!dst) {
                pthread_mutex_unlock(&_stagingMutex);
                localErr = [self errorWithStatus:kVTAllocationFailedErr
                                          reason:@"Failed to allocate AVCC staging buffer"];
            } else {
                size_t packedLen = 0u;
                if (k93_h264_pack_annexb_vcl_avcc(bytes, length, dst, scan.vcl_avcc_bytes, &packedLen) == 0 &&
                    packedLen > 0u) {
                    built = [self createSampleBufferFromVCLAVCC:dst
                                                         length:packedLen
                                                          ptsUs:ptsUs
                                                     isKeyframe:(scan.has_idr ? YES : NO)
                                                   outSampleBuf:&sampleBuf
                                                  outFormatDesc:&fmtDesc
                                                          error:&localErr];
                } else {
                    localErr = [self errorWithStatus:kVTParameterErr
                                              reason:@"Failed to convert Annex-B VCL NALUs to AVCC"];
                }
                k93_h264_staging_release(&_staging, dst, isTransient);
                pthread_mutex_unlock(&_stagingMutex);
            }

            if (built) {
                ok = [self submitSampleBuffer:sampleBuf
                                   formatDesc:fmtDesc
                                   isKeyframe:(scan.has_idr ? YES : NO)
                                        error:&localErr];
            } else {
                ok = NO;
            }
        }
    }
    if (!ok && error && localErr) {
        *error = localErr;
    }
    return ok;
}

- (BOOL)decodeAnnexBFrame:(NSData *)annexBData
                    ptsUs:(uint64_t)ptsUs
                    error:(NSError **)error {
    if (!annexBData || annexBData.length == 0) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Empty Annex-B frame"];
        }
        return NO;
    }
    return [self decodeAnnexBBytes:(const uint8_t *)annexBData.bytes
                            length:(size_t)annexBData.length
                             ptsUs:ptsUs
                             error:error];
}

- (BOOL)decodeAVCCBytes:(const uint8_t *)bytes
                 length:(size_t)length
                  ptsUs:(uint64_t)ptsUs
             isKeyframe:(BOOL)isKeyframe
                  error:(NSError **)error {
    if (!bytes || length < 5u) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Empty or malformed AVCC frame"];
        }
        return NO;
    }

    NSError *localErr = nil;
    BOOL ok = NO;
    @autoreleasepool {
        K93H264AccessUnitScan scan;
        if (k93_h264_scan_avcc_au(bytes, length, &scan) != 0) {
            localErr = [self errorWithStatus:kVTParameterErr reason:@"Malformed AVCC frame"];
            ok = NO;
        } else if (![self applyScannedSPS:scan.sps spsLen:scan.sps_len
                                      pps:scan.pps ppsLen:scan.pps_len
                                   hasVCL:(scan.has_vcl ? YES : NO)
                                    error:&localErr]) {
            ok = NO;
        } else if (!scan.has_vcl) {
            if (scan.sps != NULL || scan.pps != NULL || scan.has_sei) {
                ok = YES;
            } else {
                localErr = [self errorWithStatus:kVTParameterErr
                                          reason:@"No H.264 NAL units found in AVCC buffer"];
                ok = NO;
            }
        } else {
            BOOL detectedIDR = (isKeyframe || scan.has_idr) ? YES : NO;
            CMSampleBufferRef sampleBuf = NULL;
            CMVideoFormatDescriptionRef fmtDesc = NULL;
            BOOL built = NO;

            if (scan.is_direct_avcc) {
                /* Zero-copy direct path: input AVCC contains only VCL/SEI NALUs */
                built = [self createSampleBufferFromVCLAVCC:bytes
                                                     length:length
                                                      ptsUs:ptsUs
                                                 isKeyframe:detectedIDR
                                               outSampleBuf:&sampleBuf
                                              outFormatDesc:&fmtDesc
                                                      error:&localErr];
            } else {
                pthread_mutex_lock(&_stagingMutex);
                int isTransient = 0;
                uint8_t *dst = k93_h264_staging_acquire(&_staging, scan.vcl_avcc_bytes, &isTransient);
                if (!dst) {
                    pthread_mutex_unlock(&_stagingMutex);
                    localErr = [self errorWithStatus:kVTAllocationFailedErr
                                              reason:@"Failed to allocate AVCC staging buffer"];
                } else {
                    size_t packedLen = 0u;
                    if (k93_h264_pack_avcc_vcl(bytes, length, dst, scan.vcl_avcc_bytes, &packedLen) == 0 &&
                        packedLen > 0u) {
                        built = [self createSampleBufferFromVCLAVCC:dst
                                                             length:packedLen
                                                              ptsUs:ptsUs
                                                         isKeyframe:detectedIDR
                                                       outSampleBuf:&sampleBuf
                                                      outFormatDesc:&fmtDesc
                                                              error:&localErr];
                    } else {
                        localErr = [self errorWithStatus:kVTParameterErr
                                                  reason:@"Failed to pack AVCC VCL NALUs"];
                    }
                    k93_h264_staging_release(&_staging, dst, isTransient);
                    pthread_mutex_unlock(&_stagingMutex);
                }
            }

            if (built) {
                ok = [self submitSampleBuffer:sampleBuf
                                   formatDesc:fmtDesc
                                   isKeyframe:detectedIDR
                                        error:&localErr];
            } else {
                ok = NO;
            }
        }
    }
    if (!ok && error && localErr) {
        *error = localErr;
    }
    return ok;
}

- (BOOL)decodeAVCCFrame:(NSData *)avccData
                  ptsUs:(uint64_t)ptsUs
             isKeyframe:(BOOL)isKeyframe
                  error:(NSError **)error {
    if (!avccData || avccData.length < 5u) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"Empty or malformed AVCC frame"];
        }
        return NO;
    }
    return [self decodeAVCCBytes:(const uint8_t *)avccData.bytes
                          length:(size_t)avccData.length
                           ptsUs:ptsUs
                      isKeyframe:isKeyframe
                           error:error];
}

- (void)handleDecodedBuffer:(CVImageBufferRef)imageBuffer
                     status:(OSStatus)status
                  infoFlags:(VTDecodeInfoFlags)infoFlags
                        pts:(CMTime)pts {
    if (status != noErr) {
        if (status == kVTVideoDecoderBadDataErr ||
            status == kVTInvalidSessionErr ||
            status == kVTVideoDecoderMalfunctionErr) {
            [_lock lock];
            k93_h264_state_mark_recovery_needed(&_state);
            [_lock unlock];
        }
        [self notifyErrorStatus:status
                         reason:[NSString stringWithFormat:@"Async decode callback error (%ld)",
                                 (long)status]];
        return;
    }
    if ((infoFlags & kVTDecodeInfo_FrameDropped) != 0 || !imageBuffer) {
        if ((infoFlags & kVTDecodeInfo_FrameDropped) != 0) {
            [_lock lock];
            _state.dropped_frames++;
            [_lock unlock];
        }
        return;
    }

    void (^cb)(CVPixelBufferRef, uint64_t) = nil;
    [_lock lock];
    if (!_invalidated) {
        _state.decoded_frames++;
        cb = _onDecodedPixelBuffer;
    }
    [_lock unlock];

    if (!cb) {
        return;
    }

    uint64_t ptsUs = 0u;
    if (CMTIME_IS_NUMERIC(pts) && pts.timescale > 0) {
        if (pts.timescale == 1000000) {
            ptsUs = (pts.value > 0) ? (uint64_t)pts.value : 0u;
        } else {
            CMTime scaled = CMTimeConvertScale(pts, 1000000, kCMTimeRoundingMethod_Default);
            if (CMTIME_IS_NUMERIC(scaled) && scaled.value > 0) {
                ptsUs = (uint64_t)scaled.value;
            }
        }
    }

    /*
     * imageBuffer is borrowed from VideoToolbox's CVPixelBufferPool for the
     * duration of this callback; VideoToolbox releases it upon return.
     */
    cb((CVPixelBufferRef)imageBuffer, ptsUs);
}

- (void)flush {
    @autoreleasepool {
        VTDecompressionSessionRef sess = NULL;
        [_lock lock];
        if (_mode == K93H264DecoderModeDisplayLayer) {
            [_displayLayer flush];
            _displayLayerNeedsKeyframe = YES;
        } else if (_vtSession != NULL) {
            sess = _vtSession;
            CFRetain(sess);
        }
        [_lock unlock];

        if (sess != NULL) {
            if (!k93H264IsInVTCallback()) {
                VTDecompressionSessionWaitForAsynchronousFrames(sess);
            }
            k93FlushVTPixelBufferPool(sess);
            CFRelease(sess);
        }
    }
}

- (void)trimMemory {
    @autoreleasepool {
        VTDecompressionSessionRef sess = NULL;
        [_lock lock];
        if (!_invalidated && _vtSession != NULL) {
            sess = _vtSession;
            CFRetain(sess);
        }
        [_lock unlock];

        if (sess != NULL) {
            if (!k93H264IsInVTCallback()) {
                VTDecompressionSessionWaitForAsynchronousFrames(sess);
            }
            k93FlushVTPixelBufferPool(sess);
            CFRelease(sess);
        }

        pthread_mutex_lock(&_stagingMutex);
        k93_h264_staging_trim(&_staging);
        pthread_mutex_unlock(&_stagingMutex);
    }
}

- (void)invalidate {
    @autoreleasepool {
        [[NSNotificationCenter defaultCenter] removeObserver:self];

        VTDecompressionSessionRef oldSess = NULL;
        void *oldBox = NULL;
        CMVideoFormatDescriptionRef oldDesc = NULL;
        void (^oldDecodeCb)(CVPixelBufferRef, uint64_t) = nil;
        void (^oldErrorCb)(OSStatus, NSString *) = nil;

        [_lock lock];
        if (!_invalidated) {
            _invalidated = YES;
            [self detachVTSessionLocked:&oldSess callbackBox:&oldBox];
            oldDesc = _formatDesc;
            _formatDesc = NULL;
            [_displayLayer flushAndRemoveImage];
            oldDecodeCb = _onDecodedPixelBuffer;
            oldErrorCb = _onError;
            _onDecodedPixelBuffer = nil;
            _onError = nil;
            _spsData = nil;
            _ppsData = nil;
            _pendingSPS = nil;
            _pendingPPS = nil;
            _state.configured = 0;
        }
        [_lock unlock];

        (void)oldDecodeCb;
        (void)oldErrorCb;
        oldDecodeCb = nil;
        oldErrorCb = nil;

        [self destroyDetachedSession:oldSess callbackBox:oldBox];
        if (oldDesc != NULL) {
            CFRelease(oldDesc);
        }

        pthread_mutex_lock(&_stagingMutex);
        k93_h264_staging_free(&_staging);
        pthread_mutex_unlock(&_stagingMutex);
    }
}

- (void)dealloc {
    [self invalidate];
    pthread_mutex_destroy(&_stagingMutex);
}

@end

static void k93DecompressionOutputCallback(void *decompressionOutputRefCon,
                                           void *sourceFrameRefCon,
                                           OSStatus status,
                                           VTDecodeInfoFlags infoFlags,
                                           CVImageBufferRef imageBuffer,
                                           CMTime presentationTimeStamp,
                                           CMTime presentationDuration) {
    (void)presentationDuration;
    @autoreleasepool {
        K93H264DecoderCallbackBox *box = (__bridge K93H264DecoderCallbackBox *)decompressionOutputRefCon;
        if (box && sourceFrameRefCon != NULL) {
            k93H264BoxReleaseAsyncToken(box, (uintptr_t)sourceFrameRefCon);
        }
        K93H264Decoder *decoder = box ? box.decoder : nil;
        if (decoder) {
            pthread_once(&gK93H264TLSOnce, k93H264InitTLSKey);
            void *prev = gK93H264TLSReady ? pthread_getspecific(gK93H264InCallbackKey) : NULL;
            if (gK93H264TLSReady) {
                (void)pthread_setspecific(gK93H264InCallbackKey, (const void *)(uintptr_t)1u);
            }
            [decoder handleDecodedBuffer:imageBuffer
                                  status:status
                               infoFlags:infoFlags
                                     pts:presentationTimeStamp];
            if (gK93H264TLSReady) {
                (void)pthread_setspecific(gK93H264InCallbackKey, prev);
            }
        }
    }
}
