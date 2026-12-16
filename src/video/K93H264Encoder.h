/*
 * K93H264Encoder.h
 * K93ApplianceKit - Single shared Apple A5 hardware VTCompressionSession H.264
 * encoder (Baseline 3.1 / Main Auto, RealTime, zero B-frames) pushing AVCC NALUs
 * with SPS/PPS extraction into K93FrameRing, with optional AVCaptureSession feed.
 */

#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

struct K93FrameRing;
struct K93FrameCursor;
struct K93FrameMeta;

typedef NS_ENUM(NSInteger, K93H264Profile) {
    K93H264ProfileBaseline31 = 0,
    K93H264ProfileMainAuto   = 1
};

typedef NS_ENUM(NSInteger, K93CameraPosition) {
    K93CameraPositionNone  = 0,
    K93CameraPositionBack  = 1,
    K93CameraPositionFront = 2
};

typedef struct K93H264EncoderConfig {
    int32_t width;                   /* Default 1280 (or 640 for VGA) */
    int32_t height;                  /* Default 720 (or 480 for VGA) */
    int32_t fps;                     /* Default 30 */
    int32_t bitrateBps;              /* Default 2000000 (2.0 Mbps) */
    int32_t keyFrameIntervalSeconds; /* Default 2 */
    K93H264Profile profile;          /* Default K93H264ProfileBaseline31 */
} K93H264EncoderConfig;

static inline K93H264EncoderConfig K93H264EncoderConfigDefault(void) {
    K93H264EncoderConfig cfg;
    cfg.width = 1280;
    cfg.height = 720;
    cfg.fps = 30;
    cfg.bitrateBps = 2000000;
    cfg.keyFrameIntervalSeconds = 2;
    cfg.profile = K93H264ProfileBaseline31;
    return cfg;
}

@interface K93H264Encoder : NSObject

@property (nonatomic, readonly) K93H264EncoderConfig config;
@property (nonatomic, readonly) struct K93FrameRing *frameRing;
@property (nonatomic, readonly, getter=isRunning) BOOL running;
@property (nonatomic, readonly, getter=isCameraRunning) BOOL cameraRunning;
@property (nonatomic, readonly) uint64_t encodedFrameCount;
@property (nonatomic, readonly, copy) NSData *latestSPS;
@property (nonatomic, readonly, copy) NSData *latestPPS;

/*
 * Invoked on each encoded H.264 access unit.
 * avccData contains 4-byte big-endian length-prefixed NALUs (plus SPS/PPS
 * prefixed on keyframes when available). sps/pps are raw NAL units without prefix.
 */
@property (nonatomic, copy) void (^onEncodedFrame)(NSData *avccData,
                                                   uint64_t ptsUs,
                                                   BOOL isKeyframe,
                                                   NSData *sps,
                                                   NSData *pps);

/* Optional camera preview layer when AVCaptureSession is active. */
@property (nonatomic, readonly, strong) AVCaptureVideoPreviewLayer *cameraPreviewLayer;

/*
 * frameRing may be NULL; if non-NULL, caller retains ownership and must keep
 * frameRing alive until -stopSession completes.
 */
- (instancetype)initWithConfig:(K93H264EncoderConfig)config
                     frameRing:(struct K93FrameRing *)frameRing;

- (BOOL)startSessionError:(NSError **)error;
- (void)stopSession;

/* Encodes an NV12/BGRA CVPixelBufferRef synchronously/asynchronously via VTCompressionSession. */
- (BOOL)encodePixelBuffer:(CVPixelBufferRef)pixelBuffer
                    ptsUs:(uint64_t)ptsUs
            forceKeyframe:(BOOL)forceKeyframe
                    error:(NSError **)error;

/* Forces all pending frames to finish encoding and emit via callback/frameRing. */
- (BOOL)flushFramesError:(NSError **)error;

/* Requests an immediate IDR keyframe on the next submitted frame. */
- (void)requestKeyframe;

/* Thread-safe locked cursor helpers for reading the attached K93FrameRing concurrently. */
- (void)initFrameCursor:(struct K93FrameCursor *)cursor
  startAtLatestKeyframe:(BOOL)startAtLatestKeyframe;
- (int)readFrameWithCursor:(struct K93FrameCursor *)cursor
                      into:(void *)dst
                  capacity:(size_t)dstCap
                      meta:(struct K93FrameMeta *)outMeta;

/* Optional live rear/front camera AVCaptureSession feed into the encoder. */
- (BOOL)startCameraCapturePosition:(K93CameraPosition)position error:(NSError **)error;
- (void)stopCameraCapture;

@end
