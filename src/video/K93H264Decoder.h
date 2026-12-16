/*
 * K93H264Decoder.h
 * K93ApplianceKit - Dual-mode Apple A5 hardware H.264 decoder:
 *   1. Zero-copy AVSampleBufferDisplayLayer mode (DisplayImmediately)
 *   2. VTDecompressionSession NV12 CVPixelBufferRef callback mode
 * Automatic CMVideoFormatDescription rebuild on SPS/PPS changes and
 * session recovery on -12909 (kVTVideoDecoderBadDataErr) / kVTInvalidSessionErr.
 */

#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

typedef NS_ENUM(NSInteger, K93H264DecoderMode) {
    K93H264DecoderModeDisplayLayer = 0,
    K93H264DecoderModePixelBuffer  = 1
};

@interface K93H264Decoder : NSObject

@property (nonatomic, readonly) K93H264DecoderMode mode;
@property (nonatomic, readonly, strong) AVSampleBufferDisplayLayer *displayLayer;
@property (nonatomic, readonly, getter=isConfigured) BOOL configured;
@property (nonatomic, readonly) uint64_t decodedFrameCount;
@property (nonatomic, readonly) uint64_t errorCount;
@property (nonatomic, readonly) uint64_t recoveryCount;

/*
 * Invoked in PixelBuffer mode when VideoToolbox emits a decoded NV12 frame.
 * pixelBuffer is valid for the duration of the callback; retain with
 * CVPixelBufferRetain/CVPixelBufferRelease if used asynchronously.
 */
@property (nonatomic, copy) void (^onDecodedPixelBuffer)(CVPixelBufferRef pixelBuffer, uint64_t ptsUs);

/* Optional error/recovery diagnostic callback. */
@property (nonatomic, copy) void (^onError)(OSStatus status, NSString *reason);

- (instancetype)initWithMode:(K93H264DecoderMode)mode;

/*
 * Explicitly configure or reconfigure CMVideoFormatDescription from raw
 * SPS and PPS NAL units (without Annex-B start codes or AVCC length prefixes).
 */
- (BOOL)configureWithSPS:(NSData *)sps pps:(NSData *)pps error:(NSError **)error;

/*
 * Decode an Annex-B access unit (0x000001 / 0x00000001 delimited).
 * Automatically extracts SPS/PPS, converts VCL NALUs to 4-byte big-endian AVCC,
 * builds CMSampleBufferRef, and submits to DisplayLayer or VTDecompressionSession.
 */
- (BOOL)decodeAnnexBFrame:(NSData *)annexBData
                    ptsUs:(uint64_t)ptsUs
                    error:(NSError **)error;

/*
 * Decode a 4-byte big-endian length-prefixed AVCC access unit.
 * Automatically detects embedded SPS/PPS NALUs and rebuilds format description.
 */
- (BOOL)decodeAVCCFrame:(NSData *)avccData
                  ptsUs:(uint64_t)ptsUs
             isKeyframe:(BOOL)isKeyframe
                  error:(NSError **)error;

/* Flushes pending asynchronous frames and waits for completion. */
- (void)flush;

/* Invalidates VideoToolbox session, format description, and display layer. */
- (void)invalidate;

@end
