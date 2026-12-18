/*
 * K93H264Encoder.m
 * K93ApplianceKit - Single shared Apple A5 hardware VTCompressionSession H.264
 * encoder (Baseline 3.1 / Main Auto, RealTime, zero B-frames) pushing AVCC NALUs
 * with SPS/PPS extraction into K93FrameRing, with optional AVCaptureSession feed.
 */

#import "video/K93H264Encoder.h"
#import <UIKit/UIKit.h>
#include "core/K93RingBuffer.h"
#include <pthread.h>
#include <stdint.h>
#include <string.h>

static NSString * const kK93H264EncoderErrorDomain = @"K93H264EncoderErrorDomain";
static void * const kK93EncoderCaptureQueueKey = (void *)&kK93EncoderCaptureQueueKey;

/*
 * Retained weak-bridge box passed as VTCompressionSession outputCallbackRefCon.
 * Released only AFTER VTCompressionSessionInvalidate + CFRelease complete, preventing
 * ARC dealloc-resurrection UAF if an async VT callback fires during -dealloc.
 */
@interface K93H264EncoderCallbackBox : NSObject
@property (atomic, weak) K93H264Encoder *encoder;
@end

@implementation K93H264EncoderCallbackBox
@end

@interface K93H264Encoder () <AVCaptureVideoDataOutputSampleBufferDelegate>
@property (nonatomic, assign, readwrite) K93H264EncoderConfig config;
@property (nonatomic, strong, readwrite) AVCaptureVideoPreviewLayer *cameraPreviewLayer;
@property (nonatomic, strong) AVCaptureSession *captureSession;
@property (nonatomic, strong) AVCaptureVideoDataOutput *captureOutput;
@property (nonatomic, strong) dispatch_queue_t captureQueue;
@end

static void k93CompressionOutputCallback(void *outputCallbackRefCon,
                                         void *sourceFrameRefCon,
                                         OSStatus status,
                                         VTEncodeInfoFlags infoFlags,
                                         CMSampleBufferRef sampleBuffer);

@implementation K93H264Encoder {
    struct K93FrameRing     *_frameRing;
    VTCompressionSessionRef  _vtSession;
    void                    *_callbackBoxRef;
    pthread_mutex_t          _mutex;
    BOOL                     _running;
    BOOL                     _cameraRunning;
    BOOL                     _forceNextKeyframe;
    BOOL                     _needsSessionRebuild;
    uint64_t                 _encodedFrameCount;
    NSData                  *_latestSPS;
    NSData                  *_latestPPS;
    void (^_onEncodedFrame)(NSData *avccData, uint64_t ptsUs, BOOL isKeyframe, NSData *sps, NSData *pps);
}

@synthesize onEncodedFrame = _onEncodedFrame;

- (instancetype)initWithConfig:(K93H264EncoderConfig)config
                     frameRing:(struct K93FrameRing *)frameRing {
    self = [super init];
    if (!self) {
        return nil;
    }

    if (config.width <= 0) config.width = 1280;
    if (config.width < 64) config.width = 64;
    if (config.width > 1920) config.width = 1920;

    if (config.height <= 0) config.height = 720;
    if (config.height < 64) config.height = 64;
    if (config.height > 1080) config.height = 1080;

    if (config.fps <= 0) config.fps = 30;
    if (config.fps > 60) config.fps = 60;

    if (config.bitrateBps <= 0) config.bitrateBps = 2000000;
    if (config.bitrateBps < 64000) config.bitrateBps = 64000;
    if (config.bitrateBps > 20000000) config.bitrateBps = 20000000;

    if (config.keyFrameIntervalSeconds <= 0) config.keyFrameIntervalSeconds = 2;
    if (config.keyFrameIntervalSeconds > 30) config.keyFrameIntervalSeconds = 30;

    _config = config;
    _frameRing = frameRing;
    pthread_mutex_init(&_mutex, NULL);

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self
           selector:@selector(handleDidEnterBackground:)
               name:UIApplicationDidEnterBackgroundNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(handleDidBecomeActive:)
               name:UIApplicationDidBecomeActiveNotification
             object:nil];
    return self;
}

- (void)handleDidEnterBackground:(NSNotification *)note {
    (void)note;
    pthread_mutex_lock(&_mutex);
    if (_running && _vtSession != NULL) {
        _needsSessionRebuild = YES;
        _forceNextKeyframe = YES;
    }
    pthread_mutex_unlock(&_mutex);
}

- (void)handleDidBecomeActive:(NSNotification *)note {
    (void)note;
    pthread_mutex_lock(&_mutex);
    if (_running) {
        _needsSessionRebuild = YES;
        _forceNextKeyframe = YES;
    }
    pthread_mutex_unlock(&_mutex);
}

- (struct K93FrameRing *)frameRing {
    return _frameRing;
}

- (BOOL)isRunning {
    pthread_mutex_lock(&_mutex);
    BOOL v = _running;
    pthread_mutex_unlock(&_mutex);
    return v;
}

- (BOOL)isCameraRunning {
    pthread_mutex_lock(&_mutex);
    BOOL v = _cameraRunning;
    pthread_mutex_unlock(&_mutex);
    return v;
}

- (uint64_t)encodedFrameCount {
    pthread_mutex_lock(&_mutex);
    uint64_t v = _encodedFrameCount;
    pthread_mutex_unlock(&_mutex);
    return v;
}

- (NSData *)latestSPS {
    pthread_mutex_lock(&_mutex);
    NSData *d = [_latestSPS copy];
    pthread_mutex_unlock(&_mutex);
    return d;
}

- (NSData *)latestPPS {
    pthread_mutex_lock(&_mutex);
    NSData *d = [_latestPPS copy];
    pthread_mutex_unlock(&_mutex);
    return d;
}

- (void (^)(NSData *, uint64_t, BOOL, NSData *, NSData *))onEncodedFrame {
    pthread_mutex_lock(&_mutex);
    void (^cb)(NSData *, uint64_t, BOOL, NSData *, NSData *) = _onEncodedFrame;
    pthread_mutex_unlock(&_mutex);
    return cb;
}

- (void)setOnEncodedFrame:(void (^)(NSData *, uint64_t, BOOL, NSData *, NSData *))onEncodedFrame {
    void (^copied)(NSData *, uint64_t, BOOL, NSData *, NSData *) = [onEncodedFrame copy];
    pthread_mutex_lock(&_mutex);
    _onEncodedFrame = copied;
    pthread_mutex_unlock(&_mutex);
}

- (void)initFrameCursor:(struct K93FrameCursor *)cursor
  startAtLatestKeyframe:(BOOL)startAtLatestKeyframe {
    if (!cursor || !_frameRing) return;
    pthread_mutex_lock(&_mutex);
    k93_frame_cursor_init(cursor, _frameRing, startAtLatestKeyframe ? 1 : 0);
    pthread_mutex_unlock(&_mutex);
}

- (int)readFrameWithCursor:(struct K93FrameCursor *)cursor
                      into:(void *)dst
                  capacity:(size_t)dstCap
                      meta:(struct K93FrameMeta *)outMeta {
    if (!cursor || !_frameRing) return -2;
    pthread_mutex_lock(&_mutex);
    int rc = k93_frame_cursor_read(cursor, _frameRing, dst, dstCap, outMeta);
    pthread_mutex_unlock(&_mutex);
    return rc;
}

- (NSError *)errorWithStatus:(OSStatus)status reason:(NSString *)reason {
    return [NSError errorWithDomain:kK93H264EncoderErrorDomain
                               code:(NSInteger)status
                           userInfo:@{ NSLocalizedDescriptionKey: reason ?: @"H.264 encode error" }];
}

/* Always invoked OUTSIDE _mutex so complete/invalidate callbacks never deadlock. */
- (void)destroyDetachedSession:(VTCompressionSessionRef)sess callbackBox:(void *)boxRef {
    if (sess != NULL) {
        VTCompressionSessionCompleteFrames(sess, kCMTimeInvalid);
        VTCompressionSessionInvalidate(sess);
        CFRelease(sess);
    }
    if (boxRef != NULL) {
        K93H264EncoderCallbackBox *box = (__bridge_transfer K93H264EncoderCallbackBox *)boxRef;
        box.encoder = nil;
    }
}

- (BOOL)createAndInstallVTSessionError:(NSError **)error {
    K93H264EncoderCallbackBox *box = [[K93H264EncoderCallbackBox alloc] init];
    box.encoder = self;
    void *boxRef = (__bridge_retained void *)box;

    VTCompressionSessionRef newSess = NULL;
    OSStatus status = VTCompressionSessionCreate(kCFAllocatorDefault,
                                                 _config.width,
                                                 _config.height,
                                                 kCMVideoCodecType_H264,
                                                 NULL,
                                                 NULL,
                                                 NULL,
                                                 k93CompressionOutputCallback,
                                                 boxRef,
                                                 &newSess);
    if (status != noErr || newSess == NULL) {
        K93H264EncoderCallbackBox *drop = (__bridge_transfer K93H264EncoderCallbackBox *)boxRef;
        drop.encoder = nil;
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"VTCompressionSessionCreate failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    CFStringRef profileRef = (_config.profile == K93H264ProfileMainAuto)
        ? kVTProfileLevel_H264_Main_AutoLevel
        : kVTProfileLevel_H264_Baseline_3_1;

    VTSessionSetProperty(newSess, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(newSess, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    VTSessionSetProperty(newSess, kVTCompressionPropertyKey_ProfileLevel, profileRef);

    int32_t bitrate = _config.bitrateBps;
    CFNumberRef brNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bitrate);
    if (brNum) {
        VTSessionSetProperty(newSess, kVTCompressionPropertyKey_AverageBitRate, brNum);
        CFRelease(brNum);
    }

    int32_t fps = _config.fps;
    CFNumberRef fpsNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fps);
    if (fpsNum) {
        VTSessionSetProperty(newSess, kVTCompressionPropertyKey_ExpectedFrameRate, fpsNum);
        CFRelease(fpsNum);
    }

    int32_t maxKeyFrames = _config.fps * _config.keyFrameIntervalSeconds;
    CFNumberRef gopNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &maxKeyFrames);
    if (gopNum) {
        VTSessionSetProperty(newSess, kVTCompressionPropertyKey_MaxKeyFrameInterval, gopNum);
        CFRelease(gopNum);
    }

    int32_t keyDur = _config.keyFrameIntervalSeconds;
    CFNumberRef durNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &keyDur);
    if (durNum) {
        VTSessionSetProperty(newSess, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, durNum);
        CFRelease(durNum);
    }

    status = VTCompressionSessionPrepareToEncodeFrames(newSess);
    if (status != noErr) {
        VTCompressionSessionInvalidate(newSess);
        CFRelease(newSess);
        K93H264EncoderCallbackBox *drop = (__bridge_transfer K93H264EncoderCallbackBox *)boxRef;
        drop.encoder = nil;
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"VTCompressionSessionPrepareToEncodeFrames failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    VTCompressionSessionRef oldSess = NULL;
    void *oldBox = NULL;
    pthread_mutex_lock(&_mutex);
    oldSess = _vtSession;
    oldBox = _callbackBoxRef;
    _vtSession = newSess;
    _callbackBoxRef = boxRef;
    _running = YES;
    _needsSessionRebuild = NO;
    _forceNextKeyframe = YES;
    pthread_mutex_unlock(&_mutex);

    [self destroyDetachedSession:oldSess callbackBox:oldBox];
    return YES;
}

- (BOOL)startSessionError:(NSError **)error {
    pthread_mutex_lock(&_mutex);
    BOOL alreadyRunning = (_running && _vtSession != NULL && !_needsSessionRebuild);
    pthread_mutex_unlock(&_mutex);
    if (alreadyRunning) {
        return YES;
    }
    return [self createAndInstallVTSessionError:error];
}

- (void)stopSession {
    [self stopCameraCapture];

    pthread_mutex_lock(&_mutex);
    VTCompressionSessionRef sess = _vtSession;
    void *boxRef = _callbackBoxRef;
    _vtSession = NULL;
    _callbackBoxRef = NULL;
    _running = NO;
    _needsSessionRebuild = NO;
    pthread_mutex_unlock(&_mutex);

    [self destroyDetachedSession:sess callbackBox:boxRef];
}

- (void)requestKeyframe {
    pthread_mutex_lock(&_mutex);
    _forceNextKeyframe = YES;
    pthread_mutex_unlock(&_mutex);
}

- (BOOL)encodePixelBuffer:(CVPixelBufferRef)pixelBuffer
                    ptsUs:(uint64_t)ptsUs
            forceKeyframe:(BOOL)forceKeyframe
                    error:(NSError **)error {
    if (!pixelBuffer) {
        if (error) {
            *error = [self errorWithStatus:kVTParameterErr reason:@"NULL CVPixelBufferRef"];
        }
        return NO;
    }

    VTCompressionSessionRef sess = NULL;
    BOOL needRebuild = NO;
    BOOL wantKey = forceKeyframe;

    pthread_mutex_lock(&_mutex);
    if (!_running) {
        pthread_mutex_unlock(&_mutex);
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Encoder session not running"];
        }
        return NO;
    }
    if (_needsSessionRebuild || _vtSession == NULL) {
        needRebuild = YES;
    } else {
        sess = _vtSession;
        CFRetain(sess);
        wantKey = wantKey || _forceNextKeyframe;
        _forceNextKeyframe = NO;
    }
    pthread_mutex_unlock(&_mutex);

    if (needRebuild) {
        if (![self createAndInstallVTSessionError:error]) {
            return NO;
        }
        pthread_mutex_lock(&_mutex);
        if (_running && _vtSession != NULL) {
            sess = _vtSession;
            CFRetain(sess);
            wantKey = YES;
            _forceNextKeyframe = NO;
        }
        pthread_mutex_unlock(&_mutex);
    }

    if (sess == NULL) {
        if (error) {
            *error = [self errorWithStatus:kVTInvalidSessionErr reason:@"Encoder session unavailable"];
        }
        return NO;
    }

    CMTime pts = CMTimeMake((int64_t)ptsUs, 1000000);
    CMTime dur = CMTimeMake(1, _config.fps);

    CFDictionaryRef frameProps = NULL;
    if (wantKey) {
        const void *keys[1] = { kVTEncodeFrameOptionKey_ForceKeyFrame };
        const void *vals[1] = { kCFBooleanTrue };
        frameProps = CFDictionaryCreate(kCFAllocatorDefault,
                                        keys,
                                        vals,
                                        1,
                                        &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
    }

    VTEncodeInfoFlags infoFlags = 0;
    OSStatus status = VTCompressionSessionEncodeFrame(sess,
                                                      pixelBuffer,
                                                      pts,
                                                      dur,
                                                      frameProps,
                                                      NULL,
                                                      &infoFlags);
    CFRelease(sess);
    sess = NULL;

    /* Automatic recovery on kVTInvalidSessionErr (-12903) after backgrounding */
    if (status == kVTInvalidSessionErr) {
        if ([self createAndInstallVTSessionError:NULL]) {
            pthread_mutex_lock(&_mutex);
            if (_running && _vtSession != NULL) {
                sess = _vtSession;
                CFRetain(sess);
                _forceNextKeyframe = NO;
            }
            pthread_mutex_unlock(&_mutex);
            if (sess != NULL) {
                if (!frameProps) {
                    const void *keys[1] = { kVTEncodeFrameOptionKey_ForceKeyFrame };
                    const void *vals[1] = { kCFBooleanTrue };
                    frameProps = CFDictionaryCreate(kCFAllocatorDefault,
                                                    keys,
                                                    vals,
                                                    1,
                                                    &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
                }
                status = VTCompressionSessionEncodeFrame(sess,
                                                         pixelBuffer,
                                                         pts,
                                                         dur,
                                                         frameProps,
                                                         NULL,
                                                         &infoFlags);
                CFRelease(sess);
            }
        }
    }

    if (frameProps) {
        CFRelease(frameProps);
    }

    if (status != noErr) {
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"VTCompressionSessionEncodeFrame failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    return YES;
}

- (BOOL)flushFramesError:(NSError **)error {
    pthread_mutex_lock(&_mutex);
    VTCompressionSessionRef sess = _vtSession;
    if (sess != NULL) {
        CFRetain(sess);
    }
    pthread_mutex_unlock(&_mutex);

    if (sess == NULL) {
        return YES;
    }
    OSStatus status = VTCompressionSessionCompleteFrames(sess, kCMTimeInvalid);
    CFRelease(sess);
    if (status != noErr) {
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"VTCompressionSessionCompleteFrames failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }
    return YES;
}

static void k93AppendAVCCNALU(NSMutableData *dst, const uint8_t *nal, size_t len) {
    uint8_t be[4];
    be[0] = (uint8_t)((len >> 24) & 0xFFu);
    be[1] = (uint8_t)((len >> 16) & 0xFFu);
    be[2] = (uint8_t)((len >> 8)  & 0xFFu);
    be[3] = (uint8_t)(len         & 0xFFu);
    [dst appendBytes:be length:4u];
    [dst appendBytes:nal length:len];
}

- (void)handleEncodedSampleBuffer:(CMSampleBufferRef)sampleBuffer
                           status:(OSStatus)status {
    if (status != noErr || sampleBuffer == NULL || !CMSampleBufferDataIsReady(sampleBuffer)) {
        return;
    }

    BOOL isKeyframe = YES;
    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (attachments && CFArrayGetCount(attachments) > 0) {
        CFDictionaryRef dict = (CFDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
        if (dict) {
            CFBooleanRef notSync = (CFBooleanRef)CFDictionaryGetValue(dict, kCMSampleAttachmentKey_NotSync);
            if (notSync && CFBooleanGetValue(notSync)) {
                isKeyframe = NO;
            }
        }
    }

    NSData *spsData = nil;
    NSData *ppsData = nil;

    pthread_mutex_lock(&_mutex);
    BOOL needParamSets = (isKeyframe || !_latestSPS || !_latestPPS);
    if (!needParamSets) {
        spsData = [_latestSPS copy];
        ppsData = [_latestPPS copy];
    }
    pthread_mutex_unlock(&_mutex);

    if (needParamSets) {
        CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sampleBuffer);
        if (fmt) {
            const uint8_t *spsPtr = NULL;
            size_t spsLen = 0u;
            const uint8_t *ppsPtr = NULL;
            size_t ppsLen = 0u;
            OSStatus s1 = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, &spsPtr, &spsLen, NULL, NULL);
            OSStatus s2 = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 1, &ppsPtr, &ppsLen, NULL, NULL);
            if (s1 == noErr && spsPtr && spsLen > 0u) {
                spsData = [NSData dataWithBytes:spsPtr length:spsLen];
            }
            if (s2 == noErr && ppsPtr && ppsLen > 0u) {
                ppsData = [NSData dataWithBytes:ppsPtr length:ppsLen];
            }
        }
        pthread_mutex_lock(&_mutex);
        if (spsData) _latestSPS = [spsData copy];
        else spsData = [_latestSPS copy];
        if (ppsData) _latestPPS = [ppsData copy];
        else ppsData = [_latestPPS copy];
        pthread_mutex_unlock(&_mutex);
    }

    CMBlockBufferRef blockBuf = CMSampleBufferGetDataBuffer(sampleBuffer);
    if (blockBuf == NULL) {
        return;
    }

    size_t totalLen = CMBlockBufferGetDataLength(blockBuf);
    if (totalLen == 0u) {
        return;
    }

    NSMutableData *avccPacket = [NSMutableData dataWithCapacity:
        totalLen + (isKeyframe ? (spsData.length + ppsData.length + 16u) : 0u)];

    uint32_t ringFlags = K93_FRAME_FLAG_NONE;
    if (isKeyframe) {
        ringFlags |= K93_FRAME_FLAG_KEYFRAME;
        if (spsData && ppsData) {
            k93AppendAVCCNALU(avccPacket, (const uint8_t *)spsData.bytes, spsData.length);
            k93AppendAVCCNALU(avccPacket, (const uint8_t *)ppsData.bytes, ppsData.length);
            ringFlags |= K93_FRAME_FLAG_SPS_PPS;
        }
    }

    size_t contiguousLen = 0u;
    char *dataPtr = NULL;
    OSStatus dataRC = CMBlockBufferGetDataPointer(blockBuf, 0, &contiguousLen, NULL, &dataPtr);
    if (dataRC == noErr && dataPtr != NULL && contiguousLen >= totalLen) {
        [avccPacket appendBytes:dataPtr length:totalLen];
    } else {
        size_t baseOffset = avccPacket.length;
        [avccPacket increaseLengthBy:totalLen];
        OSStatus copyRC = CMBlockBufferCopyDataBytes(blockBuf,
                                                     0,
                                                     totalLen,
                                                     (uint8_t *)avccPacket.mutableBytes + baseOffset);
        if (copyRC != noErr) {
            return;
        }
    }

    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
    uint64_t ptsUs = 0u;
    if (CMTIME_IS_NUMERIC(pts) && pts.timescale > 0) {
        double secs = CMTimeGetSeconds(pts);
        if (secs > 0.0) {
            ptsUs = (uint64_t)(secs * 1000000.0);
        }
    }

    void (^cb)(NSData *, uint64_t, BOOL, NSData *, NSData *) = nil;
    pthread_mutex_lock(&_mutex);
    if (_frameRing != NULL) {
        k93_frame_ring_push(_frameRing,
                            avccPacket.bytes,
                            (size_t)avccPacket.length,
                            ptsUs,
                            ringFlags,
                            NULL);
    }
    _encodedFrameCount++;
    cb = _onEncodedFrame;
    pthread_mutex_unlock(&_mutex);

    if (cb) {
        cb(avccPacket, ptsUs, isKeyframe, spsData, ppsData);
    }
}

/* =========================================================================
 * Optional AVCaptureSession Rear/Front Camera Feed (iOS 8.4.1 compatible)
 * ========================================================================= */

- (BOOL)startCameraCapturePosition:(K93CameraPosition)position error:(NSError **)error {
    if (position == K93CameraPositionNone) {
        [self stopCameraCapture];
        return YES;
    }
    if (![self startSessionError:error]) {
        return NO;
    }
    [self stopCameraCapture];

    AVCaptureDevicePosition desiredPos = (position == K93CameraPositionFront)
        ? AVCaptureDevicePositionFront
        : AVCaptureDevicePositionBack;

    AVCaptureDevice *device = nil;
    NSArray *devices = [AVCaptureDevice devicesWithMediaType:AVMediaTypeVideo];
    for (AVCaptureDevice *d in devices) {
        if (d.position == desiredPos) {
            device = d;
            break;
        }
    }
    if (!device) {
        if (error) {
            *error = [self errorWithStatus:-1 reason:@"Requested camera device not available"];
        }
        return NO;
    }

    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:device error:error];
    if (!input) {
        return NO;
    }

    AVCaptureSession *session = [[AVCaptureSession alloc] init];
    [session beginConfiguration];

    /* Add camera input BEFORE preset negotiation so iPad 2 VGA front camera succeeds */
    if (![session canAddInput:input]) {
        [session commitConfiguration];
        if (error) {
            *error = [self errorWithStatus:-2 reason:@"Cannot add camera input to AVCaptureSession"];
        }
        return NO;
    }
    [session addInput:input];

    NSString *preset = (_config.width >= 1280 && [session canSetSessionPreset:AVCaptureSessionPreset1280x720])
        ? AVCaptureSessionPreset1280x720
        : AVCaptureSessionPreset640x480;
    if ([session canSetSessionPreset:preset]) {
        session.sessionPreset = preset;
    }

    AVCaptureVideoDataOutput *output = [[AVCaptureVideoDataOutput alloc] init];
    output.alwaysDiscardsLateVideoFrames = YES;
    output.videoSettings = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey :
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
    };

    dispatch_queue_t q = dispatch_queue_create("org.olekkut.k93.h264encoder.camera", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(q, kK93EncoderCaptureQueueKey, (void *)1, NULL);
    [output setSampleBufferDelegate:self queue:q];

    if (![session canAddOutput:output]) {
        [output setSampleBufferDelegate:nil queue:NULL];
        [session commitConfiguration];
        if (error) {
            *error = [self errorWithStatus:-3 reason:@"Cannot add video output to AVCaptureSession"];
        }
        return NO;
    }
    [session addOutput:output];
    [session commitConfiguration];

    _captureQueue = q;
    _captureOutput = output;
    _captureSession = session;
    _cameraPreviewLayer = [AVCaptureVideoPreviewLayer layerWithSession:session];
    _cameraPreviewLayer.videoGravity = AVLayerVideoGravityResizeAspectFill;

    [session startRunning];
    pthread_mutex_lock(&_mutex);
    _cameraRunning = YES;
    pthread_mutex_unlock(&_mutex);
    return YES;
}

- (void)stopCameraCapture {
    AVCaptureVideoDataOutput *out = _captureOutput;
    AVCaptureSession *sess = _captureSession;
    dispatch_queue_t q = _captureQueue;

    if (out) {
        [out setSampleBufferDelegate:nil queue:NULL];
    }
    if (sess) {
        [sess stopRunning];
    }
    if (q && dispatch_get_specific(kK93EncoderCaptureQueueKey) == NULL) {
        dispatch_sync(q, ^{});
    }

    _captureOutput = nil;
    _captureSession = nil;
    _cameraPreviewLayer = nil;
    _captureQueue = nil;
    pthread_mutex_lock(&_mutex);
    _cameraRunning = NO;
    pthread_mutex_unlock(&_mutex);
}

- (void)captureOutput:(AVCaptureOutput *)captureOutput
didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
       fromConnection:(AVCaptureConnection *)connection {
    (void)captureOutput;
    (void)connection;
    @autoreleasepool {
        if (!self.running || !sampleBuffer) {
            return;
        }
        CVImageBufferRef pixelBuf = CMSampleBufferGetImageBuffer(sampleBuffer);
        if (!pixelBuf) {
            return;
        }
        CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
        uint64_t ptsUs = 0u;
        if (CMTIME_IS_NUMERIC(pts) && pts.timescale > 0) {
            double secs = CMTimeGetSeconds(pts);
            if (secs > 0.0) {
                ptsUs = (uint64_t)(secs * 1000000.0);
            }
        }
        [self encodePixelBuffer:pixelBuf ptsUs:ptsUs forceKeyframe:NO error:NULL];
    }
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self stopSession];
    pthread_mutex_destroy(&_mutex);
}

@end

static void k93CompressionOutputCallback(void *outputCallbackRefCon,
                                         void *sourceFrameRefCon,
                                         OSStatus status,
                                         VTEncodeInfoFlags infoFlags,
                                         CMSampleBufferRef sampleBuffer) {
    (void)sourceFrameRefCon;
    (void)infoFlags;
    @autoreleasepool {
        K93H264EncoderCallbackBox *box = (__bridge K93H264EncoderCallbackBox *)outputCallbackRefCon;
        K93H264Encoder *encoder = box ? box.encoder : nil;
        if (encoder) {
            [encoder handleEncodedSampleBuffer:sampleBuffer status:status];
        }
    }
}
