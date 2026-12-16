/*
 * K93H264Decoder.m
 * K93ApplianceKit - Dual-mode Apple A5 hardware H.264 decoder:
 *   1. Zero-copy AVSampleBufferDisplayLayer mode (DisplayImmediately)
 *   2. VTDecompressionSession NV12 CVPixelBufferRef callback mode
 * Automatic CMVideoFormatDescription rebuild on SPS/PPS changes and
 * session recovery on -12909 (kVTVideoDecoderBadDataErr) / kVTInvalidSessionErr.
 */

#import "video/K93H264Decoder.h"
#import "video/K93H264Parser.h"
#import <UIKit/UIKit.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static NSString * const kK93H264DecoderErrorDomain = @"K93H264DecoderErrorDomain";

/*
 * Retained weak-bridge box passed as VTDecompressionOutputCallbackRecord.decompressionOutputRefCon.
 * Released only AFTER VTDecompressionSessionInvalidate + CFRelease complete, preventing
 * ARC dealloc-resurrection UAF if an async VT callback fires during -dealloc.
 */
@interface K93H264DecoderCallbackBox : NSObject
@property (atomic, weak) K93H264Decoder *decoder;
@end

@implementation K93H264DecoderCallbackBox
@end

@interface K93H264Decoder ()
@property (nonatomic, assign, readwrite) K93H264DecoderMode mode;
@property (nonatomic, strong, readwrite) AVSampleBufferDisplayLayer *displayLayer;
@property (nonatomic, copy) NSData *spsData;
@property (nonatomic, copy) NSData *ppsData;
@property (nonatomic, copy) NSData *pendingSPS;
@property (nonatomic, copy) NSData *pendingPPS;
@property (nonatomic, assign) BOOL invalidated;
@property (nonatomic, assign) BOOL needsSessionRebuild;
@property (nonatomic, assign) BOOL displayLayerNeedsKeyframe;
@end

static void k93DecompressionOutputCallback(void *decompressionOutputRefCon,
                                           void *sourceFrameRefCon,
                                           OSStatus status,
                                           VTDecodeInfoFlags infoFlags,
                                           CVImageBufferRef imageBuffer,
                                           CMTime presentationTimeStamp,
                                           CMTime presentationDuration);

@implementation K93H264Decoder {
    CMVideoFormatDescriptionRef _formatDesc;
    VTDecompressionSessionRef   _vtSession;
    void                       *_callbackBoxRef;
    NSLock                     *_lock;
    uint64_t                    _decodedFrameCount;
    uint64_t                    _errorCount;
    uint64_t                    _recoveryCount;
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

    if (_mode == K93H264DecoderModeDisplayLayer) {
        _displayLayer = [[AVSampleBufferDisplayLayer alloc] init];
        _displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
    }

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleDidBecomeActive:)
                                                 name:UIApplicationDidBecomeActiveNotification
                                               object:nil];
    return self;
}

/* Thread-safe property accessors */
- (uint64_t)decodedFrameCount {
    [_lock lock];
    uint64_t v = _decodedFrameCount;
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
    uint64_t v = _recoveryCount;
    [_lock unlock];
    return v;
}

- (void (^)(CVPixelBufferRef, uint64_t))onDecodedPixelBuffer {
    [_lock lock];
    void (^cb)(CVPixelBufferRef, uint64_t) = _onDecodedPixelBuffer;
    [_lock unlock];
    return cb;
}

- (void)setOnDecodedPixelBuffer:(void (^)(CVPixelBufferRef, uint64_t))onDecodedPixelBuffer {
    void (^copied)(CVPixelBufferRef, uint64_t) = [onDecodedPixelBuffer copy];
    [_lock lock];
    _onDecodedPixelBuffer = copied;
    [_lock unlock];
}

- (void (^)(OSStatus, NSString *))onError {
    [_lock lock];
    void (^cb)(OSStatus, NSString *) = _onError;
    [_lock unlock];
    return cb;
}

- (void)setOnError:(void (^)(OSStatus, NSString *))onError {
    void (^copied)(OSStatus, NSString *) = [onError copy];
    [_lock lock];
    _onError = copied;
    [_lock unlock];
}

- (void)handleDidBecomeActive:(NSNotification *)note {
    (void)note;
    /* iOS 8 invalidates VideoToolbox hardware sessions & DisplayLayer state across backgrounding */
    [_lock lock];
    if (!_invalidated) {
        if (_mode == K93H264DecoderModePixelBuffer && _vtSession != NULL) {
            _needsSessionRebuild = YES;
        } else if (_mode == K93H264DecoderModeDisplayLayer) {
            _displayLayerNeedsKeyframe = YES;
        }
    }
    [_lock unlock];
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
    _vtSession = NULL;
    _callbackBoxRef = NULL;
}

/* Always called OUTSIDE _lock to guarantee zero deadlock with async VT callbacks. */
- (void)destroyDetachedSession:(VTDecompressionSessionRef)sess callbackBox:(void *)boxRef {
    if (sess != NULL) {
        VTDecompressionSessionWaitForAsynchronousFrames(sess);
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

    NSDictionary *destAttrs = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey :
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (__bridge NSString *)kCVPixelBufferOpenGLESCompatibilityKey : @YES
    };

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
                                                   (__bridge CFDictionaryRef)destAttrs,
                                                   &cbRecord,
                                                   &newSess);
    if (status != noErr || newSess == NULL) {
        K93H264DecoderCallbackBox *drop = (__bridge_transfer K93H264DecoderCallbackBox *)boxRef;
        drop.decoder = nil;
        NSString *msg = [NSString stringWithFormat:@"VTDecompressionSessionCreate failed (%ld)",
                         (long)status];
        [self notifyErrorStatus:status reason:msg];
        if (error) {
            *error = [self errorWithStatus:status reason:msg];
        }
        return NO;
    }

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
        _needsSessionRebuild = NO;
    }
    [_lock unlock];

    if (discarded) {
        [self destroyDetachedSession:newSess callbackBox:boxRef];
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
        }
        return NO;
    }

    [self destroyDetachedSession:oldSess callbackBox:oldBox];
    return YES;
}

- (BOOL)configureWithSPS:(NSData *)sps pps:(NSData *)pps error:(NSError **)error {
    if (!sps || sps.length == 0 || !pps || pps.length == 0) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"SPS and PPS must be non-empty"];
        }
        return NO;
    }

    [_lock lock];
    if (_invalidated) {
        [_lock unlock];
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
        }
        return NO;
    }
    if (_formatDesc != NULL &&
        [_spsData isEqualToData:sps] &&
        [_ppsData isEqualToData:pps] &&
        !_needsSessionRebuild &&
        (_mode == K93H264DecoderModeDisplayLayer || _vtSession != NULL)) {
        [_lock unlock];
        return YES;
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
        NSString *msg = [NSString stringWithFormat:@"CMVideoFormatDescriptionCreateFromH264ParameterSets failed (%ld)",
                         (long)status];
        [self notifyErrorStatus:status reason:msg];
        if (error) {
            *error = [self errorWithStatus:status reason:msg];
        }
        return NO;
    }

    VTDecompressionSessionRef oldSess = NULL;
    void *oldBox = NULL;
    CMVideoFormatDescriptionRef oldDesc = NULL;
    BOOL needPixelBufferSession = NO;

    [_lock lock];
    if (_invalidated) {
        [_lock unlock];
        CFRelease(newDesc);
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Decoder invalidated"];
        }
        return NO;
    }
    [self detachVTSessionLocked:&oldSess callbackBox:&oldBox];
    oldDesc = _formatDesc;
    _formatDesc = newDesc;
    _spsData = [sps copy];
    _ppsData = [pps copy];
    _pendingSPS = _spsData;
    _pendingPPS = _ppsData;
    if (_mode == K93H264DecoderModePixelBuffer) {
        CFRetain(newDesc);
        needPixelBufferSession = YES;
    }
    [_lock unlock];

    [self destroyDetachedSession:oldSess callbackBox:oldBox];
    if (oldDesc != NULL) {
        CFRelease(oldDesc);
    }

    if (needPixelBufferSession) {
        BOOL ok = [self rebuildVTSessionWithFormatDesc:newDesc error:error];
        CFRelease(newDesc);
        return ok;
    }

    return YES;
}

- (BOOL)submitVCLAVCC:(const uint8_t *)vclBytes
               length:(size_t)vclLen
                ptsUs:(uint64_t)ptsUs
           isKeyframe:(BOOL)isKeyframe
                error:(NSError **)error {
    if (!vclBytes || vclLen == 0u) {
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
                                                         0,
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
            _recoveryCount++;
            _displayLayerNeedsKeyframe = YES;
        }
        if (_displayLayerNeedsKeyframe && !isKeyframe) {
            dropNonIDR = YES;
        } else {
            if (_displayLayer.status == AVQueuedSampleBufferRenderingStatusFailed) {
                failedAfterFlush = YES;
                dlErr = (OSStatus)(_displayLayer.error ? _displayLayer.error.code : kVTInvalidSessionErr);
            } else {
                _displayLayerNeedsKeyframe = NO;
                [_displayLayer enqueueSampleBuffer:sampleBuf];
                _decodedFrameCount++;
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
    BOOL needRebuild = NO;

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
    if (_needsSessionRebuild || _vtSession == NULL) {
        needRebuild = YES;
    } else {
        sess = _vtSession;
        CFRetain(sess);
    }
    [_lock unlock];

    if (needRebuild) {
        if (![self rebuildVTSessionWithFormatDesc:fmtDesc error:error]) {
            CFRelease(sampleBuf);
            CFRelease(fmtDesc);
            return NO;
        }
        [_lock lock];
        _recoveryCount++;
        if (!_invalidated && _vtSession != NULL) {
            sess = _vtSession;
            CFRetain(sess);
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

    VTDecodeFrameFlags flags = kVTDecodeFrame_EnableAsynchronousDecompression;
    VTDecodeInfoFlags infoOut = 0;
    status = VTDecompressionSessionDecodeFrame(sess,
                                               sampleBuf,
                                               flags,
                                               NULL,
                                               &infoOut);
    CFRelease(sess);
    sess = NULL;

    /* Automatic recovery on -12909 (bad data), -12903 (invalid session), or -12911 (malfunction) */
    if (status == kVTInvalidSessionErr ||
        status == kVTVideoDecoderBadDataErr ||
        status == kVTVideoDecoderMalfunctionErr) {
        NSString *msg = [NSString stringWithFormat:@"VTDecompressionSessionDecodeFrame error (%ld); recovering",
                         (long)status];
        [self notifyErrorStatus:status reason:msg];
        [_lock lock];
        _recoveryCount++;
        [_lock unlock];

        if ([self rebuildVTSessionWithFormatDesc:fmtDesc error:NULL]) {
            if (isKeyframe) {
                [_lock lock];
                if (!_invalidated && _vtSession != NULL) {
                    sess = _vtSession;
                    CFRetain(sess);
                }
                [_lock unlock];
                if (sess != NULL) {
                    status = VTDecompressionSessionDecodeFrame(sess,
                                                               sampleBuf,
                                                               flags,
                                                               NULL,
                                                               &infoOut);
                    CFRelease(sess);
                }
            }
        }
    }

    CFRelease(sampleBuf);
    CFRelease(fmtDesc);

    if (status != noErr) {
        NSString *msg = [NSString stringWithFormat:@"VTDecompressionSessionDecodeFrame failed (%ld)",
                         (long)status];
        [self notifyErrorStatus:status reason:msg];
        if (error) {
            *error = [self errorWithStatus:status reason:msg];
        }
        return NO;
    }

    return YES;
}

- (BOOL)applyFoundSPS:(NSData *)foundSPS pps:(NSData *)foundPPS error:(NSError **)error {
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
    if (foundSPS) _pendingSPS = [foundSPS copy];
    if (foundPPS) _pendingPPS = [foundPPS copy];
    if ((foundSPS || foundPPS) && _pendingSPS.length > 0 && _pendingPPS.length > 0) {
        useSPS = _pendingSPS;
        usePPS = _pendingPPS;
        shouldConfigure = YES;
    }
    [_lock unlock];

    if (shouldConfigure) {
        return [self configureWithSPS:useSPS pps:usePPS error:error];
    }
    return YES;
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

    const uint8_t *buf = (const uint8_t *)annexBData.bytes;
    size_t len = (size_t)annexBData.length;

    NSData *foundSPS = nil;
    NSData *foundPPS = nil;
    BOOL hasIDR = NO;
    BOOL hasVCL = NO;
    BOOL hasSEI = NO;
    NSMutableData *vclAVCC = [NSMutableData dataWithCapacity:len + 16u];

    K93H264AnnexBIter it;
    K93H264NALUnit nal;
    k93_h264_annexb_iter_init(&it, buf, len);
    while (k93_h264_annexb_next(&it, &nal)) {
        if (nal.nal_type == K93_H264_NAL_SPS) {
            foundSPS = [NSData dataWithBytes:nal.data length:nal.size];
        } else if (nal.nal_type == K93_H264_NAL_PPS) {
            foundPPS = [NSData dataWithBytes:nal.data length:nal.size];
        } else if (nal.nal_type == K93_H264_NAL_IDR ||
                   nal.nal_type == K93_H264_NAL_NON_IDR ||
                   nal.nal_type == K93_H264_NAL_SEI) {
            if (nal.nal_type == K93_H264_NAL_IDR) {
                hasIDR = YES;
                hasVCL = YES;
            } else if (nal.nal_type == K93_H264_NAL_NON_IDR) {
                hasVCL = YES;
            } else {
                hasSEI = YES;
            }
            uint8_t beLen[4];
            beLen[0] = (uint8_t)((nal.size >> 24) & 0xFFu);
            beLen[1] = (uint8_t)((nal.size >> 16) & 0xFFu);
            beLen[2] = (uint8_t)((nal.size >> 8)  & 0xFFu);
            beLen[3] = (uint8_t)(nal.size         & 0xFFu);
            [vclAVCC appendBytes:beLen length:4u];
            [vclAVCC appendBytes:nal.data length:nal.size];
        }
    }

    if (![self applyFoundSPS:foundSPS pps:foundPPS error:error]) {
        return NO;
    }

    if (!hasVCL) {
        if (foundSPS != nil || foundPPS != nil || hasSEI) {
            return YES;
        }
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"No H.264 NAL units found in Annex-B buffer"];
        }
        return NO;
    }

    return [self submitVCLAVCC:(const uint8_t *)vclAVCC.bytes
                        length:(size_t)vclAVCC.length
                         ptsUs:ptsUs
                    isKeyframe:hasIDR
                         error:error];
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

    const uint8_t *buf = (const uint8_t *)avccData.bytes;
    size_t len = (size_t)avccData.length;

    NSData *foundSPS = nil;
    NSData *foundPPS = nil;
    BOOL detectedIDR = isKeyframe;
    BOOL hasVCL = NO;
    BOOL hasSEI = NO;
    NSMutableData *vclAVCC = [NSMutableData dataWithCapacity:len];

    K93H264AVCCIter it;
    K93H264NALUnit nal;
    k93_h264_avcc_iter_init(&it, buf, len);
    while (k93_h264_avcc_next(&it, &nal)) {
        if (nal.nal_type == K93_H264_NAL_SPS) {
            foundSPS = [NSData dataWithBytes:nal.data length:nal.size];
        } else if (nal.nal_type == K93_H264_NAL_PPS) {
            foundPPS = [NSData dataWithBytes:nal.data length:nal.size];
        } else if (nal.nal_type == K93_H264_NAL_IDR ||
                   nal.nal_type == K93_H264_NAL_NON_IDR ||
                   nal.nal_type == K93_H264_NAL_SEI) {
            if (nal.nal_type == K93_H264_NAL_IDR) {
                detectedIDR = YES;
                hasVCL = YES;
            } else if (nal.nal_type == K93_H264_NAL_NON_IDR) {
                hasVCL = YES;
            } else {
                hasSEI = YES;
            }
            uint8_t beLen[4];
            beLen[0] = (uint8_t)((nal.size >> 24) & 0xFFu);
            beLen[1] = (uint8_t)((nal.size >> 16) & 0xFFu);
            beLen[2] = (uint8_t)((nal.size >> 8)  & 0xFFu);
            beLen[3] = (uint8_t)(nal.size         & 0xFFu);
            [vclAVCC appendBytes:beLen length:4u];
            [vclAVCC appendBytes:nal.data length:nal.size];
        }
    }

    if (![self applyFoundSPS:foundSPS pps:foundPPS error:error]) {
        return NO;
    }

    if (!hasVCL) {
        if (foundSPS != nil || foundPPS != nil || hasSEI) {
            return YES;
        }
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"No H.264 NAL units found in AVCC buffer"];
        }
        return NO;
    }

    return [self submitVCLAVCC:(const uint8_t *)vclAVCC.bytes
                        length:(size_t)vclAVCC.length
                         ptsUs:ptsUs
                    isKeyframe:detectedIDR
                         error:error];
}

- (void)handleDecodedBuffer:(CVImageBufferRef)imageBuffer
                     status:(OSStatus)status
                        pts:(CMTime)pts {
    if (status != noErr) {
        if (status == kVTVideoDecoderBadDataErr ||
            status == kVTInvalidSessionErr ||
            status == kVTVideoDecoderMalfunctionErr) {
            [_lock lock];
            _needsSessionRebuild = YES;
            [_lock unlock];
        }
        [self notifyErrorStatus:status
                         reason:[NSString stringWithFormat:@"Async decode callback error (%ld)",
                                 (long)status]];
        return;
    }
    if (!imageBuffer) {
        return;
    }

    void (^cb)(CVPixelBufferRef, uint64_t) = nil;
    [_lock lock];
    if (!_invalidated) {
        _decodedFrameCount++;
        cb = _onDecodedPixelBuffer;
    }
    [_lock unlock];

    if (!cb) {
        return;
    }

    uint64_t ptsUs = 0u;
    if (CMTIME_IS_NUMERIC(pts) && pts.timescale > 0) {
        double secs = CMTimeGetSeconds(pts);
        if (secs > 0.0) {
            ptsUs = (uint64_t)(secs * 1000000.0);
        }
    }

    cb((CVPixelBufferRef)imageBuffer, ptsUs);
}

- (void)flush {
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
        VTDecompressionSessionWaitForAsynchronousFrames(sess);
        CFRelease(sess);
    }
}

- (void)invalidate {
    [[NSNotificationCenter defaultCenter] removeObserver:self];

    VTDecompressionSessionRef oldSess = NULL;
    void *oldBox = NULL;
    CMVideoFormatDescriptionRef oldDesc = NULL;

    [_lock lock];
    if (!_invalidated) {
        _invalidated = YES;
        [self detachVTSessionLocked:&oldSess callbackBox:&oldBox];
        oldDesc = _formatDesc;
        _formatDesc = NULL;
        [_displayLayer flushAndRemoveImage];
        _onDecodedPixelBuffer = nil;
        _onError = nil;
    }
    [_lock unlock];

    [self destroyDetachedSession:oldSess callbackBox:oldBox];
    if (oldDesc != NULL) {
        CFRelease(oldDesc);
    }
}

- (void)dealloc {
    [self invalidate];
}

@end

static void k93DecompressionOutputCallback(void *decompressionOutputRefCon,
                                           void *sourceFrameRefCon,
                                           OSStatus status,
                                           VTDecodeInfoFlags infoFlags,
                                           CVImageBufferRef imageBuffer,
                                           CMTime presentationTimeStamp,
                                           CMTime presentationDuration) {
    (void)sourceFrameRefCon;
    (void)infoFlags;
    (void)presentationDuration;
    K93H264DecoderCallbackBox *box = (__bridge K93H264DecoderCallbackBox *)decompressionOutputRefCon;
    K93H264Decoder *decoder = box ? box.decoder : nil;
    if (decoder) {
        [decoder handleDecodedBuffer:imageBuffer status:status pts:presentationTimeStamp];
    }
}
