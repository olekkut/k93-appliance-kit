/*
 * K93AudioEngine.m
 * K93ApplianceKit - CoreAudio AudioQueue low-latency 44.1/48 kHz stereo PCM
 * playback + 16 kHz mono PCM microphone capture backed by K93ByteRing.
 *
 * RT-safety guarantee: CoreAudio output/input callbacks interact exclusively with
 * a pure-C heap struct (K93AudioRTState) — zero ObjC messaging, zero ARC retain/release,
 * and zero malloc on RT audio threads. Optional capture callbacks are dispatched off
 * the RT thread via a lock-free dispatch_source_merge_data wakeup.
 */

#import "audio/K93AudioEngine.h"
#import <AVFoundation/AVFoundation.h>
#include "core/K93RingBuffer.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define K93_AUDIO_QUEUE_BUFFERS 3
#define K93_AUDIO_DEFAULT_RING  65536u

static NSString * const kK93AudioErrorDomain = @"K93AudioEngineErrorDomain";

typedef struct K93AudioRTState {
    K93ByteRing      playback_ring;
    K93ByteRing      capture_ring;
    K93ByteRing      capture_cb_ring;
    pthread_mutex_t  playback_mutex;
    pthread_mutex_t  capture_mutex;
    pthread_mutex_t  cb_ring_mutex;
    volatile int32_t playing;
    volatile int32_t capturing;
    volatile int32_t has_capture_cb;
    uint64_t         playback_underruns;
    uint64_t         capture_overruns;
    /* Unretained raw pointer while capture queue is running; valid until AudioQueueDispose completes */
    void            *capture_cb_source_raw;
} K93AudioRTState;

static void k93AudioOutputCallback(void *inUserData,
                                   AudioQueueRef inAQ,
                                   AudioQueueBufferRef inBuffer);

static void k93AudioInputCallback(void *inUserData,
                                  AudioQueueRef inAQ,
                                  AudioQueueBufferRef inBuffer,
                                  const AudioTimeStamp *inStartTime,
                                  UInt32 inNumPackets,
                                  const AudioStreamPacketDescription *inPacketDesc);

@interface K93AudioEngine ()
@property (nonatomic, assign, readwrite) double playbackSampleRate;
@property (nonatomic, assign, readwrite) UInt32 playbackChannels;
@property (nonatomic, assign, readwrite) double captureSampleRate;
@property (nonatomic, assign, readwrite) UInt32 captureChannels;
@property (nonatomic, strong) dispatch_queue_t captureCallbackQueue;
@property (nonatomic, strong) dispatch_source_t captureCallbackSource;
@property (nonatomic, assign) BOOL wasPlayingBeforeInterruption;
@property (nonatomic, assign) BOOL wasCapturingBeforeInterruption;
@end

@implementation K93AudioEngine {
    K93AudioRTState    *_rt;
    pthread_mutex_t     _cbLock;
    void (^_onCaptureSamples)(const int16_t *samples, size_t frameCount);

    AudioQueueRef       _outQueue;
    AudioQueueBufferRef _outBuffers[K93_AUDIO_QUEUE_BUFFERS];
    UInt32              _outBufferBytes;

    AudioQueueRef       _inQueue;
    AudioQueueBufferRef _inBuffers[K93_AUDIO_QUEUE_BUFFERS];
    UInt32              _inBufferBytes;
}

@synthesize onCaptureSamples = _onCaptureSamples;

- (instancetype)init {
    return [self initWithPlaybackSampleRate:48000.0
                          captureSampleRate:16000.0
                          ringCapacityBytes:K93_AUDIO_DEFAULT_RING];
}

- (instancetype)initWithPlaybackSampleRate:(double)playbackRate
                         captureSampleRate:(double)captureRate
                         ringCapacityBytes:(size_t)ringCapacityBytes {
    self = [super init];
    if (!self) {
        return nil;
    }

    if (!isfinite(playbackRate) || (playbackRate != 44100.0 && playbackRate != 48000.0)) {
        playbackRate = 48000.0;
    }
    if (!isfinite(captureRate) || captureRate <= 0.0) {
        captureRate = 16000.0;
    } else if (captureRate < 8000.0) {
        captureRate = 8000.0;
    } else if (captureRate > 48000.0) {
        captureRate = 48000.0;
    }
    if (ringCapacityBytes < 4096u) {
        ringCapacityBytes = K93_AUDIO_DEFAULT_RING;
    }

    _playbackSampleRate = playbackRate;
    _playbackChannels = 2u;
    _captureSampleRate = captureRate;
    _captureChannels = 1u;

    _rt = (K93AudioRTState *)calloc(1u, sizeof(K93AudioRTState));
    if (!_rt) {
        return nil;
    }

    pthread_mutex_init(&_cbLock, NULL);
    pthread_mutex_init(&_rt->playback_mutex, NULL);
    pthread_mutex_init(&_rt->capture_mutex, NULL);
    pthread_mutex_init(&_rt->cb_ring_mutex, NULL);

    if (k93_byte_ring_init(&_rt->playback_ring, ringCapacityBytes) != 0 ||
        k93_byte_ring_init(&_rt->capture_ring, ringCapacityBytes) != 0 ||
        k93_byte_ring_init(&_rt->capture_cb_ring, ringCapacityBytes) != 0) {
        k93_byte_ring_free(&_rt->playback_ring);
        k93_byte_ring_free(&_rt->capture_ring);
        k93_byte_ring_free(&_rt->capture_cb_ring);
        pthread_mutex_destroy(&_rt->playback_mutex);
        pthread_mutex_destroy(&_rt->capture_mutex);
        pthread_mutex_destroy(&_rt->cb_ring_mutex);
        pthread_mutex_destroy(&_cbLock);
        free(_rt);
        _rt = NULL;
        return nil;
    }

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleAudioInterruption:)
                                                 name:AVAudioSessionInterruptionNotification
                                               object:[AVAudioSession sharedInstance]];
    return self;
}

- (struct K93ByteRing *)playbackRing {
    return _rt ? &_rt->playback_ring : NULL;
}

- (struct K93ByteRing *)captureRing {
    return _rt ? &_rt->capture_ring : NULL;
}

- (BOOL)isPlaying {
    return _rt && (__sync_add_and_fetch(&_rt->playing, 0) != 0);
}

- (BOOL)isCapturing {
    return _rt && (__sync_add_and_fetch(&_rt->capturing, 0) != 0);
}

- (uint64_t)playbackUnderrunCount {
    if (!_rt) return 0u;
    pthread_mutex_lock(&_rt->playback_mutex);
    uint64_t v = _rt->playback_underruns;
    pthread_mutex_unlock(&_rt->playback_mutex);
    return v;
}

- (uint64_t)captureOverrunCount {
    if (!_rt) return 0u;
    pthread_mutex_lock(&_rt->capture_mutex);
    uint64_t v = _rt->capture_overruns;
    pthread_mutex_unlock(&_rt->capture_mutex);
    return v;
}

- (void (^)(const int16_t *, size_t))onCaptureSamples {
    pthread_mutex_lock(&_cbLock);
    void (^cb)(const int16_t *, size_t) = _onCaptureSamples;
    pthread_mutex_unlock(&_cbLock);
    return cb;
}

- (void)setOnCaptureSamples:(void (^)(const int16_t *, size_t))onCaptureSamples {
    void (^copied)(const int16_t *, size_t) = [onCaptureSamples copy];
    pthread_mutex_lock(&_cbLock);
    _onCaptureSamples = copied;
    if (_rt) {
        __sync_lock_test_and_set(&_rt->has_capture_cb, copied ? 1 : 0);
    }
    pthread_mutex_unlock(&_cbLock);
}

- (NSError *)errorWithStatus:(OSStatus)status reason:(NSString *)reason {
    return [NSError errorWithDomain:kK93AudioErrorDomain
                               code:(NSInteger)status
                           userInfo:@{ NSLocalizedDescriptionKey: reason ?: @"CoreAudio error" }];
}

- (BOOL)configureAudioSessionForCapture:(BOOL)wantCapture error:(NSError **)error {
    AVAudioSession *session = [AVAudioSession sharedInstance];
    NSString *category = wantCapture ? AVAudioSessionCategoryPlayAndRecord
                                     : AVAudioSessionCategoryPlayback;
    AVAudioSessionCategoryOptions opts = AVAudioSessionCategoryOptionMixWithOthers;
    if (wantCapture) {
        opts |= AVAudioSessionCategoryOptionDefaultToSpeaker;
    }
    NSError *sessErr = nil;
    if (![session setCategory:category withOptions:opts error:&sessErr]) {
        if (error) *error = sessErr;
        return NO;
    }
    (void)[session setPreferredIOBufferDuration:0.020 error:nil];
    if (![session setActive:YES error:&sessErr]) {
        if (error) *error = sessErr;
        return NO;
    }
    return YES;
}

- (void)handleAudioInterruption:(NSNotification *)note {
    NSDictionary *info = note.userInfo;
    NSNumber *typeNum = info[AVAudioSessionInterruptionTypeKey];
    if (!typeNum) return;

    AVAudioSessionInterruptionType type = (AVAudioSessionInterruptionType)[typeNum unsignedIntegerValue];
    if (type == AVAudioSessionInterruptionTypeBegan) {
        _wasPlayingBeforeInterruption = self.playing;
        _wasCapturingBeforeInterruption = self.capturing;
        if (_outQueue != NULL) {
            AudioQueuePause(_outQueue);
        }
        if (_inQueue != NULL) {
            AudioQueuePause(_inQueue);
        }
    } else if (type == AVAudioSessionInterruptionTypeEnded) {
        NSNumber *optNum = info[AVAudioSessionInterruptionOptionKey];
        AVAudioSessionInterruptionOptions opts = optNum ? (AVAudioSessionInterruptionOptions)[optNum unsignedIntegerValue] : 0;
        if (opts & AVAudioSessionInterruptionOptionShouldResume) {
            (void)[self configureAudioSessionForCapture:_wasCapturingBeforeInterruption error:nil];
            if (_wasPlayingBeforeInterruption && _outQueue != NULL) {
                AudioQueueStart(_outQueue, NULL);
            }
            if (_wasCapturingBeforeInterruption && _inQueue != NULL) {
                AudioQueueStart(_inQueue, NULL);
            }
        }
        _wasPlayingBeforeInterruption = NO;
        _wasCapturingBeforeInterruption = NO;
    }
}

/* =========================================================================
 * Playback AudioQueue (44.1 / 48 kHz Stereo 16-bit PCM)
 * ========================================================================= */

static OSStatus k93FillAndEnqueueOutputBufferRT(K93AudioRTState *rt,
                                                AudioQueueBufferRef buf,
                                                AudioQueueRef aq) {
    if (!rt || !buf || !aq || __sync_add_and_fetch(&rt->playing, 0) == 0) {
        return noErr;
    }

    size_t needed = (size_t)buf->mAudioDataBytesCapacity;
    size_t got = 0u;

    /* Non-blocking trylock on CoreAudio RT callback thread avoids priority inversion */
    if (pthread_mutex_trylock(&rt->playback_mutex) == 0) {
        got = k93_byte_ring_read(&rt->playback_ring, buf->mAudioData, needed);
        if (got == 0u && needed > 0u) {
            rt->playback_underruns++;
        }
        pthread_mutex_unlock(&rt->playback_mutex);
    }

    if (got < needed) {
        memset((uint8_t *)buf->mAudioData + got, 0, needed - got);
    }

    buf->mAudioDataByteSize = (UInt32)needed;
    return AudioQueueEnqueueBuffer(aq, buf, 0, NULL);
}

- (BOOL)startPlaybackError:(NSError **)error {
    if (!_rt) {
        if (error) *error = [self errorWithStatus:-1 reason:@"Audio engine not initialized"];
        return NO;
    }
    if (self.playing && _outQueue != NULL) {
        return YES;
    }

    if (![self configureAudioSessionForCapture:self.capturing error:error]) {
        return NO;
    }

    AudioStreamBasicDescription asbd;
    memset(&asbd, 0, sizeof(asbd));
    asbd.mSampleRate = _playbackSampleRate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    asbd.mFramesPerPacket = 1u;
    asbd.mChannelsPerFrame = _playbackChannels;
    asbd.mBitsPerChannel = 16u;
    asbd.mBytesPerFrame = _playbackChannels * 2u;
    asbd.mBytesPerPacket = asbd.mBytesPerFrame;

    OSStatus status = AudioQueueNewOutput(&asbd,
                                          k93AudioOutputCallback,
                                          _rt,
                                          NULL,
                                          NULL,
                                          0,
                                          &_outQueue);
    if (status != noErr || _outQueue == NULL) {
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioQueueNewOutput failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    /* ~20 ms buffer for low-latency playback (clamped >= 64 frames) */
    UInt32 framesPerBuf = (UInt32)(_playbackSampleRate * 0.020);
    if (framesPerBuf < 64u) framesPerBuf = 64u;
    _outBufferBytes = framesPerBuf * asbd.mBytesPerFrame;

    __sync_lock_test_and_set(&_rt->playing, 1);
    for (int i = 0; i < K93_AUDIO_QUEUE_BUFFERS; ++i) {
        status = AudioQueueAllocateBuffer(_outQueue, _outBufferBytes, &_outBuffers[i]);
        if (status != noErr) {
            [self stopPlayback];
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueAllocateBuffer (output) failed"];
            }
            return NO;
        }
        status = k93FillAndEnqueueOutputBufferRT(_rt, _outBuffers[i], _outQueue);
        if (status != noErr) {
            [self stopPlayback];
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueEnqueueBuffer (output) failed"];
            }
            return NO;
        }
    }

    status = AudioQueueStart(_outQueue, NULL);
    if (status != noErr) {
        [self stopPlayback];
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioQueueStart (output) failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    return YES;
}

- (void)stopPlayback {
    if (_rt) {
        __sync_lock_test_and_set(&_rt->playing, 0);
    }
    if (_outQueue != NULL) {
        AudioQueueStop(_outQueue, true);
        AudioQueueDispose(_outQueue, true);
        _outQueue = NULL;
    }
    memset(_outBuffers, 0, sizeof(_outBuffers));
}

- (size_t)writePlaybackPCM:(const void *)pcmBytes byteLength:(size_t)byteLength {
    if (!_rt || !pcmBytes || byteLength == 0u) {
        return 0u;
    }
    pthread_mutex_lock(&_rt->playback_mutex);
    size_t written = k93_byte_ring_write(&_rt->playback_ring, pcmBytes, byteLength);
    pthread_mutex_unlock(&_rt->playback_mutex);
    return written;
}

/* =========================================================================
 * Capture AudioQueue (16 kHz Mono 16-bit PCM)
 * ========================================================================= */

- (void)drainCaptureCallbackRing {
    if (!_rt) return;
    int16_t chunk[2048];
    for (;;) {
        size_t got = 0u;
        pthread_mutex_lock(&_rt->cb_ring_mutex);
        got = k93_byte_ring_read(&_rt->capture_cb_ring, chunk, sizeof(chunk));
        pthread_mutex_unlock(&_rt->cb_ring_mutex);
        if (got < sizeof(int16_t)) {
            break;
        }
        void (^cb)(const int16_t *, size_t) = self.onCaptureSamples;
        if (cb) {
            cb(chunk, got / sizeof(int16_t));
        }
    }
}

- (BOOL)startCaptureError:(NSError **)error {
    if (!_rt) {
        if (error) *error = [self errorWithStatus:-1 reason:@"Audio engine not initialized"];
        return NO;
    }
    if (self.capturing && _inQueue != NULL) {
        return YES;
    }

    if (![self configureAudioSessionForCapture:YES error:error]) {
        return NO;
    }

    if (!_captureCallbackQueue) {
        _captureCallbackQueue = dispatch_queue_create("org.olekkut.k93.audio.capturecb", DISPATCH_QUEUE_SERIAL);
    }
    if (!_captureCallbackSource) {
        _captureCallbackSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_OR, 0, 0, _captureCallbackQueue);
        __weak typeof(self) weakSelf = self;
        dispatch_source_set_event_handler(_captureCallbackSource, ^{
            [weakSelf drainCaptureCallbackRing];
        });
        dispatch_resume(_captureCallbackSource);
    }
    _rt->capture_cb_source_raw = (__bridge void *)_captureCallbackSource;

    AudioStreamBasicDescription asbd;
    memset(&asbd, 0, sizeof(asbd));
    asbd.mSampleRate = _captureSampleRate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    asbd.mFramesPerPacket = 1u;
    asbd.mChannelsPerFrame = _captureChannels;
    asbd.mBitsPerChannel = 16u;
    asbd.mBytesPerFrame = _captureChannels * 2u;
    asbd.mBytesPerPacket = asbd.mBytesPerFrame;

    OSStatus status = AudioQueueNewInput(&asbd,
                                         k93AudioInputCallback,
                                         _rt,
                                         NULL,
                                         NULL,
                                         0,
                                         &_inQueue);
    if (status != noErr || _inQueue == NULL) {
        [self stopCapture];
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioQueueNewInput failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    UInt32 framesPerBuf = (UInt32)(_captureSampleRate * 0.020);
    if (framesPerBuf < 64u) framesPerBuf = 64u;
    _inBufferBytes = framesPerBuf * asbd.mBytesPerFrame;

    __sync_lock_test_and_set(&_rt->capturing, 1);
    for (int i = 0; i < K93_AUDIO_QUEUE_BUFFERS; ++i) {
        status = AudioQueueAllocateBuffer(_inQueue, _inBufferBytes, &_inBuffers[i]);
        if (status != noErr) {
            [self stopCapture];
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueAllocateBuffer (input) failed"];
            }
            return NO;
        }
        status = AudioQueueEnqueueBuffer(_inQueue, _inBuffers[i], 0, NULL);
        if (status != noErr) {
            [self stopCapture];
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueEnqueueBuffer (input) failed"];
            }
            return NO;
        }
    }

    status = AudioQueueStart(_inQueue, NULL);
    if (status != noErr) {
        [self stopCapture];
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioQueueStart (input) failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    return YES;
}

- (void)stopCapture {
    if (_rt) {
        __sync_lock_test_and_set(&_rt->capturing, 0);
    }
    if (_inQueue != NULL) {
        AudioQueueStop(_inQueue, true);
        AudioQueueDispose(_inQueue, true);
        _inQueue = NULL;
    }
    memset(_inBuffers, 0, sizeof(_inBuffers));
    if (_rt) {
        _rt->capture_cb_source_raw = NULL;
    }
    if (_captureCallbackSource) {
        dispatch_source_cancel(_captureCallbackSource);
        _captureCallbackSource = nil;
    }
    if (_captureCallbackQueue) {
        dispatch_sync(_captureCallbackQueue, ^{});
        _captureCallbackQueue = nil;
    }
}

- (size_t)readCapturePCM:(void *)outBuffer maxBytes:(size_t)maxBytes {
    if (!_rt || !outBuffer || maxBytes == 0u) {
        return 0u;
    }
    pthread_mutex_lock(&_rt->capture_mutex);
    size_t n = k93_byte_ring_read(&_rt->capture_ring, outBuffer, maxBytes);
    pthread_mutex_unlock(&_rt->capture_mutex);
    return n;
}

- (void)stopAll {
    [self stopPlayback];
    [self stopCapture];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self stopAll];
    if (_rt) {
        k93_byte_ring_free(&_rt->playback_ring);
        k93_byte_ring_free(&_rt->capture_ring);
        k93_byte_ring_free(&_rt->capture_cb_ring);
        pthread_mutex_destroy(&_rt->playback_mutex);
        pthread_mutex_destroy(&_rt->capture_mutex);
        pthread_mutex_destroy(&_rt->cb_ring_mutex);
        free(_rt);
        _rt = NULL;
    }
    pthread_mutex_destroy(&_cbLock);
}

@end

static void k93AudioOutputCallback(void *inUserData,
                                   AudioQueueRef inAQ,
                                   AudioQueueBufferRef inBuffer) {
    K93AudioRTState *rt = (K93AudioRTState *)inUserData;
    (void)k93FillAndEnqueueOutputBufferRT(rt, inBuffer, inAQ);
}

static void k93AudioInputCallback(void *inUserData,
                                  AudioQueueRef inAQ,
                                  AudioQueueBufferRef inBuffer,
                                  const AudioTimeStamp *inStartTime,
                                  UInt32 inNumPackets,
                                  const AudioStreamPacketDescription *inPacketDesc) {
    (void)inStartTime;
    (void)inNumPackets;
    (void)inPacketDesc;

    K93AudioRTState *rt = (K93AudioRTState *)inUserData;
    if (!rt || !inBuffer || !inAQ || __sync_add_and_fetch(&rt->capturing, 0) == 0) {
        return;
    }

    UInt32 bytes = inBuffer->mAudioDataByteSize;
    if (bytes > 0u && inBuffer->mAudioData != NULL) {
        if (pthread_mutex_trylock(&rt->capture_mutex) == 0) {
            size_t written = k93_byte_ring_write(&rt->capture_ring, inBuffer->mAudioData, (size_t)bytes);
            if (written < (size_t)bytes) {
                rt->capture_overruns++;
            }
            pthread_mutex_unlock(&rt->capture_mutex);
        }

        if (__sync_add_and_fetch(&rt->has_capture_cb, 0) != 0 && rt->capture_cb_source_raw != NULL) {
            if (pthread_mutex_trylock(&rt->cb_ring_mutex) == 0) {
                (void)k93_byte_ring_write(&rt->capture_cb_ring, inBuffer->mAudioData, (size_t)bytes);
                pthread_mutex_unlock(&rt->cb_ring_mutex);
                dispatch_source_t src = (__bridge dispatch_source_t)rt->capture_cb_source_raw;
                dispatch_source_merge_data(src, 1u);
            }
        }
    }

    if (__sync_add_and_fetch(&rt->capturing, 0) != 0) {
        (void)AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, NULL);
    }
}
