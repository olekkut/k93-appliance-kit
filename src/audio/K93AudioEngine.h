/*
 * K93AudioEngine.h
 * K93ApplianceKit - CoreAudio AudioQueue low-latency 44.1/48 kHz stereo PCM
 * playback + 16 kHz mono PCM microphone capture backed by K93ByteRing.
 */

#import <Foundation/Foundation.h>
#import <AudioToolbox/AudioToolbox.h>

struct K93ByteRing;

@interface K93AudioEngine : NSObject

@property (nonatomic, readonly) double playbackSampleRate; /* 44100.0 or 48000.0 */
@property (nonatomic, readonly) UInt32 playbackChannels;   /* 2 (stereo int16) */
@property (nonatomic, readonly) double captureSampleRate;  /* 16000.0 */
@property (nonatomic, readonly) UInt32 captureChannels;    /* 1 (mono int16) */
@property (nonatomic, readonly, getter=isPlaying) BOOL playing;
@property (nonatomic, readonly, getter=isCapturing) BOOL capturing;
@property (nonatomic, readonly) struct K93ByteRing *playbackRing;
@property (nonatomic, readonly) struct K93ByteRing *captureRing;
@property (nonatomic, readonly) uint64_t playbackUnderrunCount;
@property (nonatomic, readonly) uint64_t captureOverrunCount;

/* Optional real-time capture callback invoked when mic samples arrive. */
@property (nonatomic, copy) void (^onCaptureSamples)(const int16_t *samples, size_t frameCount);

/*
 * Default: 48000 Hz stereo playback, 16000 Hz mono capture, 65536-byte rings.
 */
- (instancetype)initWithPlaybackSampleRate:(double)playbackRate
                         captureSampleRate:(double)captureRate
                         ringCapacityBytes:(size_t)ringCapacityBytes;

- (BOOL)startPlaybackError:(NSError **)error;
- (void)stopPlayback;

/* Writes interleaved stereo int16 PCM bytes into the playback ring buffer. */
- (size_t)writePlaybackPCM:(const void *)pcmBytes byteLength:(size_t)byteLength;

- (BOOL)startCaptureError:(NSError **)error;
- (void)stopCapture;

/* Reads captured mono int16 PCM bytes from the capture ring buffer. */
- (size_t)readCapturePCM:(void *)outBuffer maxBytes:(size_t)maxBytes;

/* Stops both playback and capture AudioQueues cleanly. */
- (void)stopAll;

@end
