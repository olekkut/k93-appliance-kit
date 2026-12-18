/*
 * K93AudioEngine.m
 * K93ApplianceKit v2.0.0 - Dual-backend CoreAudio engine:
 *   1. AudioQueue mode (44.1/48 kHz stereo PCM playback + 16 kHz mono capture)
 *   2. Low-latency AudioUnit RemoteIO mode (kAudioUnitSubType_RemoteIO, < 15 ms
 *      latency, 256-frame / ~5.8 ms I/O buffer duration)
 *
 * RT-safety guarantee:
 *   - CoreAudio AudioUnit RemoteIO render & input callbacks touch ONLY a pure-C
 *     heap struct (K93AudioRTState) and wait-free SPSC K93AudioLockFreeRing
 *     buffers: ZERO ObjC messaging, ZERO ARC retain/release, ZERO mutex locks,
 *     and ZERO malloc/free on real-time audio threads.
 *   - Optional capture callbacks are dispatched off the RT thread via a
 *     lock-free dispatch_source_merge_data wakeup inside an @autoreleasepool.
 */

#import "audio/K93AudioEngine.h"
#import <AVFoundation/AVFoundation.h>
#import <AudioUnit/AudioUnit.h>
#include "core/K93RingBuffer.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define K93_AUDIO_QUEUE_BUFFERS 3
#define K93_AUDIO_DEFAULT_RING  65536u

static NSString * const kK93AudioErrorDomain = @"K93AudioEngineErrorDomain";
static const void * const kK93AudioCapQueueSpecificKey = &kK93AudioCapQueueSpecificKey;

typedef struct K93AudioRTState {
    /* Classic AudioQueue rings & locks */
    K93ByteRing          playback_ring;
    K93ByteRing          capture_ring;
    K93ByteRing          capture_cb_ring;
    pthread_mutex_t      playback_mutex;
    pthread_mutex_t      capture_mutex;
    pthread_mutex_t      cb_ring_mutex;

    /* Low-latency AudioUnit RemoteIO wait-free SPSC rings (ZERO locks on RT threads!) */
    K93AudioLockFreeRing lf_playback_ring;
    K93AudioLockFreeRing lf_capture_ring;
    K93AudioLockFreeRing lf_capture_cb_ring;

    /* Non-RT serialization among app threads only (NEVER touched by RT audio threads!) */
    pthread_mutex_t      lf_play_writer_mutex;
    pthread_mutex_t      lf_cap_reader_mutex;
    pthread_mutex_t      lf_cb_reader_mutex;

    /* RemoteIO RT handles & preallocated capture scratch buffer */
    AudioComponentInstance remote_io_unit;
    uint8_t               *au_capture_scratch;
    size_t                 au_capture_scratch_cap;
    UInt32                 playback_bytes_per_frame;
    UInt32                 capture_bytes_per_frame;
    UInt32                 capture_channels;

    volatile int32_t     playing;
    volatile int32_t     capturing;
    volatile int32_t     has_capture_cb;
    volatile int32_t     backend_mode;
    volatile uint32_t    aq_playback_underruns;
    volatile uint32_t    aq_capture_overruns;
    volatile uint32_t    au_playback_underruns;
    volatile uint32_t    au_capture_overruns;

    /* Unretained raw pointer while capture backend is active; valid until Stop/Dispose completes */
    void                *capture_cb_source_raw;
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

static OSStatus k93AudioUnitPlaybackRenderCallback(void *inRefCon,
                                                   AudioUnitRenderActionFlags *ioActionFlags,
                                                   const AudioTimeStamp *inTimeStamp,
                                                   UInt32 inBusNumber,
                                                   UInt32 inNumberFrames,
                                                   AudioBufferList *ioData);

static OSStatus k93AudioUnitInputCallback(void *inRefCon,
                                          AudioUnitRenderActionFlags *ioActionFlags,
                                          const AudioTimeStamp *inTimeStamp,
                                          UInt32 inBusNumber,
                                          UInt32 inNumberFrames,
                                          AudioBufferList *ioData);

@interface K93AudioEngine ()
@property (nonatomic, assign, readwrite) K93AudioBackendMode backendMode;
@property (nonatomic, assign, readwrite) double playbackSampleRate;
@property (nonatomic, assign, readwrite) UInt32 playbackChannels;
@property (nonatomic, assign, readwrite) double captureSampleRate;
@property (nonatomic, assign, readwrite) UInt32 captureChannels;
@property (nonatomic, assign, readwrite) double preferredIOBufferDuration;
@property (nonatomic, strong) dispatch_queue_t captureCallbackQueue;
@property (nonatomic, strong) dispatch_source_t captureCallbackSource;
@property (nonatomic, assign) BOOL wasPlayingBeforeInterruption;
@property (nonatomic, assign) BOOL wasCapturingBeforeInterruption;
@end

@implementation K93AudioEngine {
    K93AudioRTState       *_rt;
    pthread_mutex_t        _cbLock;
    pthread_mutex_t        _lifecycleLock;
    BOOL                   _locksInitialized;
    void (^_onCaptureSamples)(const int16_t *samples, size_t frameCount);

    AudioQueueRef          _outQueue;
    AudioQueueBufferRef    _outBuffers[K93_AUDIO_QUEUE_BUFFERS];
    UInt32                 _outBufferBytes;

    AudioQueueRef          _inQueue;
    AudioQueueBufferRef    _inBuffers[K93_AUDIO_QUEUE_BUFFERS];
    UInt32                 _inBufferBytes;

    AudioComponentInstance _remoteIOUnit;
    BOOL                   _remoteIOHasPlay;
    BOOL                   _remoteIOHasCapture;
}

@synthesize onCaptureSamples = _onCaptureSamples;

- (instancetype)init {
    return [self initWithPlaybackSampleRate:48000.0
                          captureSampleRate:16000.0
                          ringCapacityBytes:K93_AUDIO_DEFAULT_RING
                                backendMode:K93AudioBackendModeAudioQueue];
}

- (instancetype)initWithPlaybackSampleRate:(double)playbackRate
                         captureSampleRate:(double)captureRate
                         ringCapacityBytes:(size_t)ringCapacityBytes {
    return [self initWithPlaybackSampleRate:playbackRate
                          captureSampleRate:captureRate
                          ringCapacityBytes:ringCapacityBytes
                                backendMode:K93AudioBackendModeAudioQueue];
}

- (instancetype)initWithPlaybackSampleRate:(double)playbackRate
                         captureSampleRate:(double)captureRate
                         ringCapacityBytes:(size_t)ringCapacityBytes
                               backendMode:(K93AudioBackendMode)backendMode {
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

    _backendMode = (backendMode == K93AudioBackendModeAudioUnit)
                       ? K93AudioBackendModeAudioUnit
                       : K93AudioBackendModeAudioQueue;
    _playbackSampleRate = playbackRate;
    _playbackChannels = 2u;
    _captureSampleRate = captureRate;
    _captureChannels = 1u;
    _preferredIOBufferDuration = (_backendMode == K93AudioBackendModeAudioUnit)
        ? k93_audio_recommended_io_duration(_playbackSampleRate, K93_AUDIO_UNIT_TARGET_IO_FRAMES)
        : K93_AUDIO_QUEUE_DEFAULT_IO_DURATION_SEC;

    pthread_mutex_init(&_cbLock, NULL);
    pthread_mutex_init(&_lifecycleLock, NULL);
    _locksInitialized = YES;

    _rt = (K93AudioRTState *)calloc(1u, sizeof(K93AudioRTState));
    if (!_rt) {
        return nil;
    }
    _rt->playback_bytes_per_frame = _playbackChannels * 2u;
    _rt->capture_bytes_per_frame = _captureChannels * 2u;
    _rt->capture_channels = _captureChannels;
    _rt->backend_mode = (int32_t)_backendMode;

    pthread_mutex_init(&_rt->playback_mutex, NULL);
    pthread_mutex_init(&_rt->capture_mutex, NULL);
    pthread_mutex_init(&_rt->cb_ring_mutex, NULL);
    pthread_mutex_init(&_rt->lf_play_writer_mutex, NULL);
    pthread_mutex_init(&_rt->lf_cap_reader_mutex, NULL);
    pthread_mutex_init(&_rt->lf_cb_reader_mutex, NULL);

    BOOL ringsOk =
        (k93_byte_ring_init(&_rt->playback_ring, ringCapacityBytes) == 0) &&
        (k93_byte_ring_init(&_rt->capture_ring, ringCapacityBytes) == 0) &&
        (k93_byte_ring_init(&_rt->capture_cb_ring, ringCapacityBytes) == 0) &&
        (k93_audio_lf_ring_init(&_rt->lf_playback_ring, ringCapacityBytes) == 0) &&
        (k93_audio_lf_ring_init(&_rt->lf_capture_ring, ringCapacityBytes) == 0) &&
        (k93_audio_lf_ring_init(&_rt->lf_capture_cb_ring, ringCapacityBytes) == 0);

    if (!ringsOk) {
        k93_byte_ring_free(&_rt->playback_ring);
        k93_byte_ring_free(&_rt->capture_ring);
        k93_byte_ring_free(&_rt->capture_cb_ring);
        k93_audio_lf_ring_free(&_rt->lf_playback_ring);
        k93_audio_lf_ring_free(&_rt->lf_capture_ring);
        k93_audio_lf_ring_free(&_rt->lf_capture_cb_ring);
        pthread_mutex_destroy(&_rt->playback_mutex);
        pthread_mutex_destroy(&_rt->capture_mutex);
        pthread_mutex_destroy(&_rt->cb_ring_mutex);
        pthread_mutex_destroy(&_rt->lf_play_writer_mutex);
        pthread_mutex_destroy(&_rt->lf_cap_reader_mutex);
        pthread_mutex_destroy(&_rt->lf_cb_reader_mutex);
        free(_rt);
        _rt = NULL;
        return nil;
    }

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    AVAudioSession *session = [AVAudioSession sharedInstance];
    [nc addObserver:self
           selector:@selector(handleAudioInterruption:)
               name:AVAudioSessionInterruptionNotification
             object:session];
    [nc addObserver:self
           selector:@selector(handleAudioRouteChange:)
               name:AVAudioSessionRouteChangeNotification
             object:session];
    [nc addObserver:self
           selector:@selector(handleMediaServicesReset:)
               name:AVAudioSessionMediaServicesWereResetNotification
             object:session];
    return self;
}

- (BOOL)switchBackendMode:(K93AudioBackendMode)backendMode {
    pthread_mutex_lock(&_lifecycleLock);
    if (self.playing || self.capturing ||
        _outQueue != NULL || _inQueue != NULL || _remoteIOUnit != NULL) {
        pthread_mutex_unlock(&_lifecycleLock);
        return NO;
    }
    _backendMode = (backendMode == K93AudioBackendModeAudioUnit)
                       ? K93AudioBackendModeAudioUnit
                       : K93AudioBackendModeAudioQueue;
    if (_rt) {
        __sync_lock_test_and_set(&_rt->backend_mode, (int32_t)_backendMode);
    }
    _preferredIOBufferDuration = (_backendMode == K93AudioBackendModeAudioUnit)
        ? k93_audio_recommended_io_duration(_playbackSampleRate, K93_AUDIO_UNIT_TARGET_IO_FRAMES)
        : K93_AUDIO_QUEUE_DEFAULT_IO_DURATION_SEC;
    if (_rt) {
        pthread_mutex_lock(&_rt->playback_mutex);
        k93_byte_ring_reset(&_rt->playback_ring);
        pthread_mutex_unlock(&_rt->playback_mutex);
        pthread_mutex_lock(&_rt->capture_mutex);
        k93_byte_ring_reset(&_rt->capture_ring);
        pthread_mutex_unlock(&_rt->capture_mutex);
        pthread_mutex_lock(&_rt->cb_ring_mutex);
        k93_byte_ring_reset(&_rt->capture_cb_ring);
        pthread_mutex_unlock(&_rt->cb_ring_mutex);

        pthread_mutex_lock(&_rt->lf_play_writer_mutex);
        k93_audio_lf_ring_reset(&_rt->lf_playback_ring);
        pthread_mutex_unlock(&_rt->lf_play_writer_mutex);
        pthread_mutex_lock(&_rt->lf_cap_reader_mutex);
        k93_audio_lf_ring_reset(&_rt->lf_capture_ring);
        pthread_mutex_unlock(&_rt->lf_cap_reader_mutex);
        pthread_mutex_lock(&_rt->lf_cb_reader_mutex);
        k93_audio_lf_ring_reset(&_rt->lf_capture_cb_ring);
        pthread_mutex_unlock(&_rt->lf_cb_reader_mutex);
    }
    pthread_mutex_unlock(&_lifecycleLock);
    return YES;
}

- (double)estimatedLatencyMs {
    if (_backendMode == K93AudioBackendModeAudioUnit && (self.playing || self.capturing)) {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        double ioDur = session.IOBufferDuration;
        double outLat = session.outputLatency;
        if (isfinite(ioDur) && ioDur > 0.0 && isfinite(outLat) && outLat >= 0.0) {
            return (ioDur + outLat) * 1000.0;
        }
    }
    return k93_audio_estimate_latency_ms((int)_backendMode,
                                         _playbackSampleRate,
                                         _preferredIOBufferDuration);
}

- (struct K93ByteRing *)playbackRing {
    return _rt ? &_rt->playback_ring : NULL;
}

- (struct K93ByteRing *)captureRing {
    return _rt ? &_rt->capture_ring : NULL;
}

- (size_t)playbackBufferedBytes {
    if (!_rt) return 0u;
    if (__sync_add_and_fetch(&_rt->backend_mode, 0) == (int32_t)K93AudioBackendModeAudioUnit) {
        return k93_audio_lf_ring_available(&_rt->lf_playback_ring);
    }
    pthread_mutex_lock(&_rt->playback_mutex);
    size_t n = k93_byte_ring_available(&_rt->playback_ring);
    pthread_mutex_unlock(&_rt->playback_mutex);
    return n;
}

- (size_t)captureBufferedBytes {
    if (!_rt) return 0u;
    if (__sync_add_and_fetch(&_rt->backend_mode, 0) == (int32_t)K93AudioBackendModeAudioUnit) {
        return k93_audio_lf_ring_available(&_rt->lf_capture_ring);
    }
    pthread_mutex_lock(&_rt->capture_mutex);
    size_t n = k93_byte_ring_available(&_rt->capture_ring);
    pthread_mutex_unlock(&_rt->capture_mutex);
    return n;
}

- (BOOL)isPlaying {
    return _rt && (__sync_add_and_fetch(&_rt->playing, 0) != 0);
}

- (BOOL)isCapturing {
    return _rt && (__sync_add_and_fetch(&_rt->capturing, 0) != 0);
}

- (uint64_t)playbackUnderrunCount {
    if (!_rt) return 0u;
    uint32_t aq = __sync_add_and_fetch(&_rt->aq_playback_underruns, 0u);
    uint32_t au = __sync_add_and_fetch(&_rt->au_playback_underruns, 0u);
    return (uint64_t)aq + (uint64_t)au;
}

- (uint64_t)captureOverrunCount {
    if (!_rt) return 0u;
    uint32_t aq = __sync_add_and_fetch(&_rt->aq_capture_overruns, 0u);
    uint32_t au = __sync_add_and_fetch(&_rt->au_capture_overruns, 0u);
    return (uint64_t)aq + (uint64_t)au;
}

- (void (^)(const int16_t *, size_t))onCaptureSamples {
    pthread_mutex_lock(&_cbLock);
    void (^cb)(const int16_t *, size_t) = _onCaptureSamples;
    pthread_mutex_unlock(&_cbLock);
    return cb;
}

- (void)setOnCaptureSamples:(void (^)(const int16_t *, size_t))onCaptureSamples {
    void (^copied)(const int16_t *, size_t) = [onCaptureSamples copy];
    void (^oldCb)(const int16_t *, size_t) = nil;
    pthread_mutex_lock(&_cbLock);
    oldCb = _onCaptureSamples;
    _onCaptureSamples = copied;
    if (_rt) {
        __sync_lock_test_and_set(&_rt->has_capture_cb, copied ? 1 : 0);
    }
    pthread_mutex_unlock(&_cbLock);
    /* Release oldCb outside _cbLock to prevent re-entrant deadlock if captured object deallocates. */
    (void)oldCb;
}

- (NSError *)errorWithStatus:(OSStatus)status reason:(NSString *)reason {
    return [NSError errorWithDomain:kK93AudioErrorDomain
                               code:(NSInteger)status
                           userInfo:@{ NSLocalizedDescriptionKey: reason ?: @"CoreAudio error" }];
}

- (BOOL)configureAudioSessionForPlay:(BOOL)wantPlay capture:(BOOL)wantCapture error:(NSError **)error {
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
    if (_backendMode == K93AudioBackendModeAudioUnit) {
        double targetRate = (wantCapture && !wantPlay) ? _captureSampleRate : _playbackSampleRate;
        (void)[session setPreferredSampleRate:targetRate error:nil];
    }
    (void)[session setPreferredIOBufferDuration:_preferredIOBufferDuration error:nil];
    if (![session setActive:YES error:&sessErr]) {
        if (error) *error = sessErr;
        return NO;
    }
    return YES;
}

- (void)ensureCaptureCallbackDispatcherLocked {
    if (!_captureCallbackQueue) {
        _captureCallbackQueue = dispatch_queue_create("org.olekkut.k93.audio.capturecb", DISPATCH_QUEUE_SERIAL);
        dispatch_queue_set_specific(_captureCallbackQueue,
                                    kK93AudioCapQueueSpecificKey,
                                    (__bridge void *)self,
                                    NULL);
    }
    if (!_captureCallbackSource) {
        _captureCallbackSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_OR, 0, 0, _captureCallbackQueue);
        __weak typeof(self) weakSelf = self;
        dispatch_source_set_event_handler(_captureCallbackSource, ^{
            @autoreleasepool {
                [weakSelf drainCaptureCallbackRing];
            }
        });
        dispatch_resume(_captureCallbackSource);
    }
    if (_rt) {
        _rt->capture_cb_source_raw = (__bridge void *)_captureCallbackSource;
    }
}

/* Detaches capture callback source/queue under _lifecycleLock; caller MUST call
 * drainDetachedCaptureCallbackQueue: AFTER releasing _lifecycleLock to avoid deadlocks. */
- (dispatch_queue_t)detachCaptureCallbackDispatcherLocked {
    if (_rt) {
        _rt->capture_cb_source_raw = NULL;
    }
    if (_captureCallbackSource) {
        dispatch_source_cancel(_captureCallbackSource);
        _captureCallbackSource = nil;
    }
    dispatch_queue_t q = _captureCallbackQueue;
    _captureCallbackQueue = nil;
    return q;
}

- (void)drainDetachedCaptureCallbackQueue:(dispatch_queue_t)queue {
    if (!queue) return;
    if (dispatch_get_specific(kK93AudioCapQueueSpecificKey) != (__bridge void *)self) {
        dispatch_sync(queue, ^{});
    }
}

/* =========================================================================
 * Low-Latency AudioUnit RemoteIO Backend (< 15 ms, 256-frame I/O)
 * ========================================================================= */

- (void)teardownRemoteIOUnitLocked {
    if (_remoteIOUnit != NULL) {
        AudioOutputUnitStop(_remoteIOUnit);
        AudioUnitUninitialize(_remoteIOUnit);
        AudioComponentInstanceDispose(_remoteIOUnit);
        _remoteIOUnit = NULL;
    }
    if (_rt) {
        _rt->remote_io_unit = NULL;
    }
    _remoteIOHasPlay = NO;
    _remoteIOHasCapture = NO;
}

- (BOOL)configureAndStartRemoteIOLockedPlay:(BOOL)wantPlay
                                    capture:(BOOL)wantCap
                            detachedQueueOut:(dispatch_queue_t *)outDetachedQueue
                                      error:(NSError **)error {
    if (outDetachedQueue) *outDetachedQueue = nil;
    if (!_rt) {
        if (error) *error = [self errorWithStatus:-1 reason:@"Audio engine not initialized"];
        return NO;
    }

    if (!wantPlay && !wantCap) {
        __sync_lock_test_and_set(&_rt->playing, 0);
        __sync_lock_test_and_set(&_rt->capturing, 0);
        [self teardownRemoteIOUnitLocked];
        dispatch_queue_t dq = [self detachCaptureCallbackDispatcherLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
        return YES;
    }

    /* Validate AudioComponent and session BEFORE tearing down an already running unit */
    AudioComponentDescription desc;
    memset(&desc, 0, sizeof(desc));
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_RemoteIO;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(NULL, &desc);
    if (comp == NULL) {
        if (error) *error = [self errorWithStatus:-1 reason:@"RemoteIO AudioComponent not found"];
        return NO;
    }

    if (wantCap) {
        size_t needScratch = (size_t)K93_AUDIO_MAX_RENDER_FRAMES * (size_t)_rt->capture_bytes_per_frame;
        if (_rt->au_capture_scratch == NULL || _rt->au_capture_scratch_cap < needScratch) {
            uint8_t *buf = (uint8_t *)realloc(_rt->au_capture_scratch, needScratch);
            if (!buf) {
                if (error) *error = [self errorWithStatus:-108 reason:@"Out of memory allocating RemoteIO capture scratch"];
                return NO;
            }
            _rt->au_capture_scratch = buf;
            _rt->au_capture_scratch_cap = needScratch;
        }
    }

    AudioComponentInstance unit = NULL;
    OSStatus status = AudioComponentInstanceNew(comp, &unit);
    if (status != noErr || unit == NULL) {
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioComponentInstanceNew failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    /* Stop and dispose any prior RemoteIO unit before activating the new unit */
    if (!wantPlay) {
        __sync_lock_test_and_set(&_rt->playing, 0);
    }
    if (!wantCap) {
        __sync_lock_test_and_set(&_rt->capturing, 0);
    }
    [self teardownRemoteIOUnitLocked];

    if (![self configureAudioSessionForPlay:wantPlay capture:wantCap error:error]) {
        AudioComponentInstanceDispose(unit);
        __sync_lock_test_and_set(&_rt->playing, 0);
        __sync_lock_test_and_set(&_rt->capturing, 0);
        dispatch_queue_t dq = [self detachCaptureCallbackDispatcherLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
        return NO;
    }

    if (wantCap) {
        [self ensureCaptureCallbackDispatcherLocked];
    } else {
        dispatch_queue_t dq = [self detachCaptureCallbackDispatcherLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
    }

    UInt32 outFlag = wantPlay ? 1u : 0u;
    UInt32 inFlag = wantCap ? 1u : 0u;
    status = AudioUnitSetProperty(unit,
                                  kAudioOutputUnitProperty_EnableIO,
                                  kAudioUnitScope_Output,
                                  0,
                                  &outFlag,
                                  sizeof(outFlag));
    if (status == noErr) {
        status = AudioUnitSetProperty(unit,
                                      kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Input,
                                      1,
                                      &inFlag,
                                      sizeof(inFlag));
    }

    UInt32 maxFrames = K93_AUDIO_MAX_RENDER_FRAMES;
    if (status == noErr) {
        (void)AudioUnitSetProperty(unit,
                                   kAudioUnitProperty_MaximumFramesPerSlice,
                                   kAudioUnitScope_Global,
                                   0,
                                   &maxFrames,
                                   sizeof(maxFrames));
    }

    if (status == noErr && wantPlay) {
        AudioStreamBasicDescription playASBD;
        memset(&playASBD, 0, sizeof(playASBD));
        playASBD.mSampleRate = _playbackSampleRate;
        playASBD.mFormatID = kAudioFormatLinearPCM;
        playASBD.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        playASBD.mFramesPerPacket = 1u;
        playASBD.mChannelsPerFrame = _playbackChannels;
        playASBD.mBitsPerChannel = 16u;
        playASBD.mBytesPerFrame = _playbackChannels * 2u;
        playASBD.mBytesPerPacket = playASBD.mBytesPerFrame;

        status = AudioUnitSetProperty(unit,
                                      kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Input,
                                      0,
                                      &playASBD,
                                      sizeof(playASBD));
        if (status == noErr) {
            AURenderCallbackStruct renderCB;
            renderCB.inputProc = k93AudioUnitPlaybackRenderCallback;
            renderCB.inputProcRefCon = _rt;
            status = AudioUnitSetProperty(unit,
                                          kAudioUnitProperty_SetRenderCallback,
                                          kAudioUnitScope_Input,
                                          0,
                                          &renderCB,
                                          sizeof(renderCB));
        }
    }

    if (status == noErr && wantCap) {
        /* On iOS 8 RemoteIO, bus 1 input callbacks deliver hardware-rate frames; match the
         * active hardware sample rate when full-duplex playback forces a different rate so
         * AudioUnitRender never fails with -10863/-50. */
        double hwRate = [AVAudioSession sharedInstance].sampleRate;
        double effectiveCapRate = _captureSampleRate;
        if (wantPlay && isfinite(hwRate) && hwRate >= 8000.0 && hwRate <= 96000.0 &&
            fabs(hwRate - _captureSampleRate) > 1.0) {
            effectiveCapRate = hwRate;
            _captureSampleRate = hwRate;
        }
        AudioStreamBasicDescription capASBD;
        memset(&capASBD, 0, sizeof(capASBD));
        capASBD.mSampleRate = effectiveCapRate;
        capASBD.mFormatID = kAudioFormatLinearPCM;
        capASBD.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        capASBD.mFramesPerPacket = 1u;
        capASBD.mChannelsPerFrame = _captureChannels;
        capASBD.mBitsPerChannel = 16u;
        capASBD.mBytesPerFrame = _captureChannels * 2u;
        capASBD.mBytesPerPacket = capASBD.mBytesPerFrame;

        status = AudioUnitSetProperty(unit,
                                      kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Output,
                                      1,
                                      &capASBD,
                                      sizeof(capASBD));
        if (status == noErr) {
            AURenderCallbackStruct inputCB;
            inputCB.inputProc = k93AudioUnitInputCallback;
            inputCB.inputProcRefCon = _rt;
            status = AudioUnitSetProperty(unit,
                                          kAudioOutputUnitProperty_SetInputCallback,
                                          kAudioUnitScope_Global,
                                          0,
                                          &inputCB,
                                          sizeof(inputCB));
        }
    }

    if (status != noErr) {
        AudioComponentInstanceDispose(unit);
        __sync_lock_test_and_set(&_rt->playing, 0);
        __sync_lock_test_and_set(&_rt->capturing, 0);
        dispatch_queue_t dq = [self detachCaptureCallbackDispatcherLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"RemoteIO AudioUnitSetProperty failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    _rt->remote_io_unit = unit;
    __sync_lock_test_and_set(&_rt->playing, wantPlay ? 1 : 0);
    __sync_lock_test_and_set(&_rt->capturing, wantCap ? 1 : 0);

    status = AudioUnitInitialize(unit);
    if (status != noErr) {
        _rt->remote_io_unit = NULL;
        __sync_lock_test_and_set(&_rt->playing, 0);
        __sync_lock_test_and_set(&_rt->capturing, 0);
        AudioComponentInstanceDispose(unit);
        dispatch_queue_t dq = [self detachCaptureCallbackDispatcherLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioUnitInitialize failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    status = AudioOutputUnitStart(unit);
    if (status != noErr) {
        _rt->remote_io_unit = NULL;
        __sync_lock_test_and_set(&_rt->playing, 0);
        __sync_lock_test_and_set(&_rt->capturing, 0);
        AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        dispatch_queue_t dq = [self detachCaptureCallbackDispatcherLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioOutputUnitStart failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }

    _remoteIOUnit = unit;
    _remoteIOHasPlay = wantPlay;
    _remoteIOHasCapture = wantCap;
    return YES;
}

/* =========================================================================
 * AVAudioSession Interruption, Route-Change & Media-Reset Handlers
 * ========================================================================= */

- (void)handleAudioInterruption:(NSNotification *)note {
    @autoreleasepool {
        NSDictionary *info = note.userInfo;
        NSNumber *typeNum = info[AVAudioSessionInterruptionTypeKey];
        if (!typeNum) return;

        AVAudioSessionInterruptionType type = (AVAudioSessionInterruptionType)[typeNum unsignedIntegerValue];
        dispatch_queue_t detachedQ = nil;
        pthread_mutex_lock(&_lifecycleLock);
        if (type == AVAudioSessionInterruptionTypeBegan) {
            _wasPlayingBeforeInterruption = self.playing;
            _wasCapturingBeforeInterruption = self.capturing;
            if (_rt) {
                __sync_lock_test_and_set(&_rt->playing, 0);
                __sync_lock_test_and_set(&_rt->capturing, 0);
            }
            if (_backendMode == K93AudioBackendModeAudioUnit) {
                if (_remoteIOUnit != NULL) {
                    AudioOutputUnitStop(_remoteIOUnit);
                }
            } else {
                if (_outQueue != NULL) {
                    AudioQueuePause(_outQueue);
                }
                if (_inQueue != NULL) {
                    AudioQueuePause(_inQueue);
                }
            }
        } else if (type == AVAudioSessionInterruptionTypeEnded) {
            NSNumber *optNum = info[AVAudioSessionInterruptionOptionKey];
            AVAudioSessionInterruptionOptions opts = optNum ? (AVAudioSessionInterruptionOptions)[optNum unsignedIntegerValue] : 0;
            BOOL shouldResume = ((opts & AVAudioSessionInterruptionOptionShouldResume) != 0);
            if (shouldResume && (_wasPlayingBeforeInterruption || _wasCapturingBeforeInterruption)) {
                if (_backendMode == K93AudioBackendModeAudioUnit) {
                    (void)[self configureAudioSessionForPlay:_wasPlayingBeforeInterruption
                                                     capture:_wasCapturingBeforeInterruption
                                                       error:nil];
                    BOOL started = NO;
                    if (_remoteIOUnit != NULL &&
                        _remoteIOHasPlay == _wasPlayingBeforeInterruption &&
                        _remoteIOHasCapture == _wasCapturingBeforeInterruption) {
                        if (_rt) {
                            __sync_lock_test_and_set(&_rt->playing, _wasPlayingBeforeInterruption ? 1 : 0);
                            __sync_lock_test_and_set(&_rt->capturing, _wasCapturingBeforeInterruption ? 1 : 0);
                        }
                        if (AudioOutputUnitStart(_remoteIOUnit) == noErr) {
                            started = YES;
                        } else if (_rt) {
                            __sync_lock_test_and_set(&_rt->playing, 0);
                            __sync_lock_test_and_set(&_rt->capturing, 0);
                        }
                    }
                    if (!started) {
                        (void)[self configureAndStartRemoteIOLockedPlay:_wasPlayingBeforeInterruption
                                                                capture:_wasCapturingBeforeInterruption
                                                       detachedQueueOut:&detachedQ
                                                                  error:nil];
                    }
                } else {
                    (void)[self configureAudioSessionForPlay:_wasPlayingBeforeInterruption
                                                     capture:_wasCapturingBeforeInterruption
                                                       error:nil];
                    if (_wasPlayingBeforeInterruption && _outQueue != NULL) {
                        if (_rt) __sync_lock_test_and_set(&_rt->playing, 1);
                        if (AudioQueueStart(_outQueue, NULL) != noErr && _rt) {
                            __sync_lock_test_and_set(&_rt->playing, 0);
                        }
                    }
                    if (_wasCapturingBeforeInterruption && _inQueue != NULL) {
                        if (_rt) __sync_lock_test_and_set(&_rt->capturing, 1);
                        if (AudioQueueStart(_inQueue, NULL) != noErr && _rt) {
                            __sync_lock_test_and_set(&_rt->capturing, 0);
                        }
                    }
                }
            } else {
                /* Non-resuming interruption: tear down paused hardware cleanly so future start* calls succeed. */
                if (_backendMode == K93AudioBackendModeAudioUnit) {
                    [self teardownRemoteIOUnitLocked];
                } else {
                    if (_outQueue != NULL) {
                        AudioQueueStop(_outQueue, true);
                        AudioQueueDispose(_outQueue, true);
                        _outQueue = NULL;
                    }
                    if (_inQueue != NULL) {
                        AudioQueueStop(_inQueue, true);
                        AudioQueueDispose(_inQueue, true);
                        _inQueue = NULL;
                    }
                    memset(_outBuffers, 0, sizeof(_outBuffers));
                    memset(_inBuffers, 0, sizeof(_inBuffers));
                }
                detachedQ = [self detachCaptureCallbackDispatcherLocked];
            }
            _wasPlayingBeforeInterruption = NO;
            _wasCapturingBeforeInterruption = NO;
        }
        pthread_mutex_unlock(&_lifecycleLock);
        [self drainDetachedCaptureCallbackQueue:detachedQ];
    }
}

- (void)handleAudioRouteChange:(NSNotification *)note {
    @autoreleasepool {
        NSDictionary *info = note.userInfo;
        NSNumber *reasonNum = info[AVAudioSessionRouteChangeReasonKey];
        if (!reasonNum) return;

        AVAudioSessionRouteChangeReason reason = (AVAudioSessionRouteChangeReason)[reasonNum unsignedIntegerValue];
        if (reason != AVAudioSessionRouteChangeReasonOldDeviceUnavailable &&
            reason != AVAudioSessionRouteChangeReasonNewDeviceAvailable &&
            reason != AVAudioSessionRouteChangeReasonCategoryChange &&
            reason != AVAudioSessionRouteChangeReasonOverride) {
            return;
        }

        pthread_mutex_lock(&_lifecycleLock);
        if (_backendMode == K93AudioBackendModeAudioUnit && _remoteIOUnit != NULL) {
            AVAudioSession *session = [AVAudioSession sharedInstance];
            (void)[session setPreferredIOBufferDuration:_preferredIOBufferDuration error:nil];
        }
        pthread_mutex_unlock(&_lifecycleLock);
    }
}

- (void)handleMediaServicesReset:(NSNotification *)note {
    (void)note;
    @autoreleasepool {
        dispatch_queue_t detachedQ = nil;
        pthread_mutex_lock(&_lifecycleLock);
        BOOL wantPlay = self.playing;
        BOOL wantCap = self.capturing;
        if (_backendMode == K93AudioBackendModeAudioUnit) {
            [self teardownRemoteIOUnitLocked];
            if (wantPlay || wantCap) {
                (void)[self configureAndStartRemoteIOLockedPlay:wantPlay
                                                        capture:wantCap
                                               detachedQueueOut:&detachedQ
                                                          error:nil];
            } else {
                detachedQ = [self detachCaptureCallbackDispatcherLocked];
            }
        } else {
            if (_rt) {
                __sync_lock_test_and_set(&_rt->playing, 0);
                __sync_lock_test_and_set(&_rt->capturing, 0);
            }
            if (_outQueue != NULL) {
                AudioQueueDispose(_outQueue, true);
                _outQueue = NULL;
            }
            if (_inQueue != NULL) {
                AudioQueueDispose(_inQueue, true);
                _inQueue = NULL;
            }
            memset(_outBuffers, 0, sizeof(_outBuffers));
            memset(_inBuffers, 0, sizeof(_inBuffers));
            if (wantPlay) {
                (void)[self startAudioQueuePlaybackLockedError:nil];
            }
            if (wantCap) {
                (void)[self startAudioQueueCaptureLockedDetachedQueueOut:&detachedQ error:nil];
            } else {
                detachedQ = [self detachCaptureCallbackDispatcherLocked];
            }
        }
        pthread_mutex_unlock(&_lifecycleLock);
        [self drainDetachedCaptureCallbackQueue:detachedQ];
    }
}

/* =========================================================================
 * Playback (AudioQueue or Low-Latency AudioUnit RemoteIO)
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
        pthread_mutex_unlock(&rt->playback_mutex);
    }

    if (got < needed) {
        memset((uint8_t *)buf->mAudioData + got, 0, needed - got);
        if (needed > 0u) {
            __sync_fetch_and_add(&rt->aq_playback_underruns, 1u);
        }
    }

    buf->mAudioDataByteSize = (UInt32)needed;
    return AudioQueueEnqueueBuffer(aq, buf, 0, NULL);
}

- (void)cleanupAudioQueuePlaybackLocked {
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

- (BOOL)startAudioQueuePlaybackLockedError:(NSError **)error {
    if (self.playing && _outQueue != NULL) {
        return YES;
    }
    if (_outQueue != NULL) {
        [self cleanupAudioQueuePlaybackLocked];
    }
    if (![self configureAudioSessionForPlay:YES capture:self.capturing error:error]) {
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

    /* ~20 ms buffer for AudioQueue playback (clamped >= 64 frames) */
    UInt32 framesPerBuf = (UInt32)(_playbackSampleRate * 0.020);
    if (framesPerBuf < 64u) framesPerBuf = 64u;
    _outBufferBytes = framesPerBuf * asbd.mBytesPerFrame;

    __sync_lock_test_and_set(&_rt->playing, 1);
    for (int i = 0; i < K93_AUDIO_QUEUE_BUFFERS; ++i) {
        status = AudioQueueAllocateBuffer(_outQueue, _outBufferBytes, &_outBuffers[i]);
        if (status != noErr) {
            [self cleanupAudioQueuePlaybackLocked];
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueAllocateBuffer (output) failed"];
            }
            return NO;
        }
        status = k93FillAndEnqueueOutputBufferRT(_rt, _outBuffers[i], _outQueue);
        if (status != noErr) {
            [self cleanupAudioQueuePlaybackLocked];
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueEnqueueBuffer (output) failed"];
            }
            return NO;
        }
    }

    status = AudioQueueStart(_outQueue, NULL);
    if (status != noErr) {
        [self cleanupAudioQueuePlaybackLocked];
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioQueueStart (output) failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }
    return YES;
}

- (BOOL)startPlaybackError:(NSError **)error {
    if (!_rt) {
        if (error) *error = [self errorWithStatus:-1 reason:@"Audio engine not initialized"];
        return NO;
    }

    dispatch_queue_t detachedQ = nil;
    pthread_mutex_lock(&_lifecycleLock);
    BOOL ok = NO;
    if (_backendMode == K93AudioBackendModeAudioUnit) {
        if (self.playing && _remoteIOUnit != NULL && _remoteIOHasPlay) {
            ok = YES;
        } else {
            ok = [self configureAndStartRemoteIOLockedPlay:YES
                                                   capture:self.capturing
                                          detachedQueueOut:&detachedQ
                                                     error:error];
        }
    } else {
        ok = [self startAudioQueuePlaybackLockedError:error];
    }
    pthread_mutex_unlock(&_lifecycleLock);
    [self drainDetachedCaptureCallbackQueue:detachedQ];
    return ok;
}

- (void)stopPlayback {
    dispatch_queue_t detachedQ = nil;
    pthread_mutex_lock(&_lifecycleLock);
    _wasPlayingBeforeInterruption = NO;
    if (_rt) {
        __sync_lock_test_and_set(&_rt->playing, 0);
    }
    if (_backendMode == K93AudioBackendModeAudioUnit) {
        if (_remoteIOUnit != NULL) {
            if (self.capturing) {
                (void)[self configureAndStartRemoteIOLockedPlay:NO
                                                        capture:YES
                                               detachedQueueOut:&detachedQ
                                                          error:nil];
            } else {
                [self teardownRemoteIOUnitLocked];
                detachedQ = [self detachCaptureCallbackDispatcherLocked];
            }
        }
    }
    [self cleanupAudioQueuePlaybackLocked];
    pthread_mutex_unlock(&_lifecycleLock);
    [self drainDetachedCaptureCallbackQueue:detachedQ];
}

- (size_t)writePlaybackPCM:(const void *)pcmBytes byteLength:(size_t)byteLength {
    if (!_rt || !pcmBytes || byteLength == 0u) {
        return 0u;
    }
    size_t bpf = (size_t)_rt->playback_bytes_per_frame;
    if (bpf > 1u) {
        byteLength -= (byteLength % bpf);
        if (byteLength == 0u) return 0u;
    }
    if (__sync_add_and_fetch(&_rt->backend_mode, 0) == (int32_t)K93AudioBackendModeAudioUnit) {
        /* Producer-only lock guards concurrent app writers; RT render callback never locks. */
        pthread_mutex_lock(&_rt->lf_play_writer_mutex);
        size_t written = k93_audio_lf_ring_write(&_rt->lf_playback_ring, pcmBytes, byteLength);
        pthread_mutex_unlock(&_rt->lf_play_writer_mutex);
        return written;
    }
    pthread_mutex_lock(&_rt->playback_mutex);
    size_t written = k93_byte_ring_write(&_rt->playback_ring, pcmBytes, byteLength);
    pthread_mutex_unlock(&_rt->playback_mutex);
    return written;
}

/* =========================================================================
 * Capture (AudioQueue or Low-Latency AudioUnit RemoteIO)
 * ========================================================================= */

- (void)drainCaptureCallbackRing {
    if (!_rt) return;
    int16_t chunk[2048];
    for (;;) {
        if (__sync_add_and_fetch(&_rt->capturing, 0) == 0) {
            break;
        }
        size_t got = 0u;
        int32_t mode = __sync_add_and_fetch(&_rt->backend_mode, 0);
        if (mode == (int32_t)K93AudioBackendModeAudioUnit) {
            pthread_mutex_lock(&_rt->lf_cb_reader_mutex);
            got = k93_audio_lf_ring_read(&_rt->lf_capture_cb_ring, chunk, sizeof(chunk));
            pthread_mutex_unlock(&_rt->lf_cb_reader_mutex);
        } else {
            pthread_mutex_lock(&_rt->cb_ring_mutex);
            got = k93_byte_ring_read(&_rt->capture_cb_ring, chunk, sizeof(chunk));
            pthread_mutex_unlock(&_rt->cb_ring_mutex);
        }
        if (got < sizeof(int16_t)) {
            break;
        }
        @autoreleasepool {
            void (^cb)(const int16_t *, size_t) = self.onCaptureSamples;
            if (cb) {
                cb(chunk, got / sizeof(int16_t));
            }
        }
    }
}

- (dispatch_queue_t)cleanupAudioQueueCaptureLocked {
    if (_rt) {
        __sync_lock_test_and_set(&_rt->capturing, 0);
    }
    if (_inQueue != NULL) {
        AudioQueueStop(_inQueue, true);
        AudioQueueDispose(_inQueue, true);
        _inQueue = NULL;
    }
    memset(_inBuffers, 0, sizeof(_inBuffers));
    return [self detachCaptureCallbackDispatcherLocked];
}

- (BOOL)startAudioQueueCaptureLockedDetachedQueueOut:(dispatch_queue_t *)outDetachedQueue
                                               error:(NSError **)error {
    if (outDetachedQueue) *outDetachedQueue = nil;
    if (self.capturing && _inQueue != NULL) {
        return YES;
    }
    if (_inQueue != NULL) {
        dispatch_queue_t dq = [self cleanupAudioQueueCaptureLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
    }

    if (![self configureAudioSessionForPlay:self.playing capture:YES error:error]) {
        return NO;
    }

    [self ensureCaptureCallbackDispatcherLocked];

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
        dispatch_queue_t dq = [self cleanupAudioQueueCaptureLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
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
            dispatch_queue_t dq = [self cleanupAudioQueueCaptureLocked];
            if (outDetachedQueue) *outDetachedQueue = dq;
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueAllocateBuffer (input) failed"];
            }
            return NO;
        }
        status = AudioQueueEnqueueBuffer(_inQueue, _inBuffers[i], 0, NULL);
        if (status != noErr) {
            dispatch_queue_t dq = [self cleanupAudioQueueCaptureLocked];
            if (outDetachedQueue) *outDetachedQueue = dq;
            if (error) {
                *error = [self errorWithStatus:status reason:@"AudioQueueEnqueueBuffer (input) failed"];
            }
            return NO;
        }
    }

    status = AudioQueueStart(_inQueue, NULL);
    if (status != noErr) {
        dispatch_queue_t dq = [self cleanupAudioQueueCaptureLocked];
        if (outDetachedQueue) *outDetachedQueue = dq;
        if (error) {
            *error = [self errorWithStatus:status
                                    reason:[NSString stringWithFormat:@"AudioQueueStart (input) failed (%ld)",
                                            (long)status]];
        }
        return NO;
    }
    return YES;
}

- (BOOL)startCaptureError:(NSError **)error {
    if (!_rt) {
        if (error) *error = [self errorWithStatus:-1 reason:@"Audio engine not initialized"];
        return NO;
    }

    dispatch_queue_t detachedQ = nil;
    pthread_mutex_lock(&_lifecycleLock);
    BOOL ok = NO;
    if (_backendMode == K93AudioBackendModeAudioUnit) {
        if (self.capturing && _remoteIOUnit != NULL && _remoteIOHasCapture) {
            ok = YES;
        } else {
            ok = [self configureAndStartRemoteIOLockedPlay:self.playing
                                                   capture:YES
                                          detachedQueueOut:&detachedQ
                                                     error:error];
        }
    } else {
        ok = [self startAudioQueueCaptureLockedDetachedQueueOut:&detachedQ error:error];
    }
    pthread_mutex_unlock(&_lifecycleLock);
    [self drainDetachedCaptureCallbackQueue:detachedQ];
    return ok;
}

- (void)stopCapture {
    dispatch_queue_t detachedQ = nil;
    pthread_mutex_lock(&_lifecycleLock);
    _wasCapturingBeforeInterruption = NO;
    if (_rt) {
        __sync_lock_test_and_set(&_rt->capturing, 0);
    }
    if (_backendMode == K93AudioBackendModeAudioUnit) {
        if (_remoteIOUnit != NULL) {
            if (self.playing) {
                (void)[self configureAndStartRemoteIOLockedPlay:YES
                                                        capture:NO
                                               detachedQueueOut:&detachedQ
                                                          error:nil];
            } else {
                [self teardownRemoteIOUnitLocked];
                detachedQ = [self detachCaptureCallbackDispatcherLocked];
            }
        } else {
            detachedQ = [self detachCaptureCallbackDispatcherLocked];
        }
    }
    dispatch_queue_t aqDetachedQ = [self cleanupAudioQueueCaptureLocked];
    if (!detachedQ) detachedQ = aqDetachedQ;
    pthread_mutex_unlock(&_lifecycleLock);
    [self drainDetachedCaptureCallbackQueue:detachedQ];
}

- (size_t)readCapturePCM:(void *)outBuffer maxBytes:(size_t)maxBytes {
    if (!_rt || !outBuffer || maxBytes == 0u) {
        return 0u;
    }
    size_t bpf = (size_t)_rt->capture_bytes_per_frame;
    if (bpf > 1u) {
        maxBytes -= (maxBytes % bpf);
        if (maxBytes == 0u) return 0u;
    }
    if (__sync_add_and_fetch(&_rt->backend_mode, 0) == (int32_t)K93AudioBackendModeAudioUnit) {
        /* Consumer-only lock guards concurrent app readers; RT input callback never locks. */
        pthread_mutex_lock(&_rt->lf_cap_reader_mutex);
        size_t n = k93_audio_lf_ring_read(&_rt->lf_capture_ring, outBuffer, maxBytes);
        pthread_mutex_unlock(&_rt->lf_cap_reader_mutex);
        return n;
    }
    pthread_mutex_lock(&_rt->capture_mutex);
    size_t n = k93_byte_ring_read(&_rt->capture_ring, outBuffer, maxBytes);
    pthread_mutex_unlock(&_rt->capture_mutex);
    return n;
}

- (void)stopAll {
    if (!_locksInitialized) return;
    dispatch_queue_t detachedQ = nil;
    pthread_mutex_lock(&_lifecycleLock);
    if (_rt) {
        __sync_lock_test_and_set(&_rt->playing, 0);
        __sync_lock_test_and_set(&_rt->capturing, 0);
    }
    [self teardownRemoteIOUnitLocked];
    [self cleanupAudioQueuePlaybackLocked];
    detachedQ = [self cleanupAudioQueueCaptureLocked];
    _wasPlayingBeforeInterruption = NO;
    _wasCapturingBeforeInterruption = NO;
    pthread_mutex_unlock(&_lifecycleLock);
    [self drainDetachedCaptureCallbackQueue:detachedQ];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    if (_locksInitialized) {
        [self stopAll];
    }
    if (_rt) {
        free(_rt->au_capture_scratch);
        _rt->au_capture_scratch = NULL;
        _rt->au_capture_scratch_cap = 0u;

        k93_byte_ring_free(&_rt->playback_ring);
        k93_byte_ring_free(&_rt->capture_ring);
        k93_byte_ring_free(&_rt->capture_cb_ring);
        k93_audio_lf_ring_free(&_rt->lf_playback_ring);
        k93_audio_lf_ring_free(&_rt->lf_capture_ring);
        k93_audio_lf_ring_free(&_rt->lf_capture_cb_ring);

        pthread_mutex_destroy(&_rt->playback_mutex);
        pthread_mutex_destroy(&_rt->capture_mutex);
        pthread_mutex_destroy(&_rt->cb_ring_mutex);
        pthread_mutex_destroy(&_rt->lf_play_writer_mutex);
        pthread_mutex_destroy(&_rt->lf_cap_reader_mutex);
        pthread_mutex_destroy(&_rt->lf_cb_reader_mutex);
        free(_rt);
        _rt = NULL;
    }
    if (_locksInitialized) {
        pthread_mutex_destroy(&_lifecycleLock);
        pthread_mutex_destroy(&_cbLock);
        _locksInitialized = NO;
    }
}

@end

/* =========================================================================
 * CoreAudio Real-Time C Callbacks (ZERO ObjC, ZERO ARC, ZERO malloc)
 * ========================================================================= */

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
                __sync_fetch_and_add(&rt->aq_capture_overruns, 1u);
            }
            pthread_mutex_unlock(&rt->capture_mutex);
        } else {
            __sync_fetch_and_add(&rt->aq_capture_overruns, 1u);
        }

        if (__sync_add_and_fetch(&rt->has_capture_cb, 0) != 0 && rt->capture_cb_source_raw != NULL) {
            if (pthread_mutex_trylock(&rt->cb_ring_mutex) == 0) {
                (void)k93_byte_ring_write(&rt->capture_cb_ring, inBuffer->mAudioData, (size_t)bytes);
                pthread_mutex_unlock(&rt->cb_ring_mutex);
                __unsafe_unretained dispatch_source_t src =
                    (__bridge __unsafe_unretained dispatch_source_t)rt->capture_cb_source_raw;
                dispatch_source_merge_data(src, 1u);
            }
        }
    }

    if (__sync_add_and_fetch(&rt->capturing, 0) != 0) {
        (void)AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, NULL);
    }
}

/* Lock-free RemoteIO playback render callback (ZERO locks, ZERO ObjC, ZERO malloc) */
static OSStatus k93AudioUnitPlaybackRenderCallback(void *inRefCon,
                                                   AudioUnitRenderActionFlags *ioActionFlags,
                                                   const AudioTimeStamp *inTimeStamp,
                                                   UInt32 inBusNumber,
                                                   UInt32 inNumberFrames,
                                                   AudioBufferList *ioData) {
    (void)inTimeStamp;
    (void)inBusNumber;

    K93AudioRTState *rt = (K93AudioRTState *)inRefCon;
    if (!ioData || ioData->mNumberBuffers == 0u) {
        return noErr;
    }

    int32_t playing = (rt != NULL) ? __sync_add_and_fetch(&rt->playing, 0) : 0;
    size_t bpf = (rt != NULL && rt->playback_bytes_per_frame > 0u)
                     ? (size_t)rt->playback_bytes_per_frame
                     : 4u;
    size_t expectedBytes = 0u;
    if ((size_t)inNumberFrames <= SIZE_MAX / bpf) {
        expectedBytes = (size_t)inNumberFrames * bpf;
    }

    AudioBuffer *ab = &ioData->mBuffers[0];
    if (!ab->mData || ab->mDataByteSize == 0u) {
        return noErr;
    }
    size_t outBytes = (size_t)ab->mDataByteSize;
    if (expectedBytes > 0u && expectedBytes < outBytes) {
        outBytes = expectedBytes;
    }

    size_t rendered = k93_audio_render_pcm_s16(
        rt ? &rt->lf_playback_ring : NULL,
        ab->mData,
        outBytes,
        playing,
        rt ? &rt->au_playback_underruns : NULL);
    ab->mDataByteSize = (UInt32)outBytes;

    for (UInt32 i = 1u; i < ioData->mNumberBuffers; ++i) {
        if (ioData->mBuffers[i].mData != NULL && ioData->mBuffers[i].mDataByteSize > 0u) {
            memset(ioData->mBuffers[i].mData, 0, (size_t)ioData->mBuffers[i].mDataByteSize);
        }
    }

    if (rendered == 0u && ioActionFlags != NULL) {
        *ioActionFlags |= kAudioUnitRenderAction_OutputIsSilence;
    }
    return noErr;
}

/* Lock-free RemoteIO input capture callback (ZERO locks, ZERO ObjC, ZERO malloc) */
static OSStatus k93AudioUnitInputCallback(void *inRefCon,
                                          AudioUnitRenderActionFlags *ioActionFlags,
                                          const AudioTimeStamp *inTimeStamp,
                                          UInt32 inBusNumber,
                                          UInt32 inNumberFrames,
                                          AudioBufferList *ioData) {
    (void)inBusNumber;
    (void)ioData;

    K93AudioRTState *rt = (K93AudioRTState *)inRefCon;
    if (!rt || !rt->remote_io_unit || !rt->au_capture_scratch ||
        __sync_add_and_fetch(&rt->capturing, 0) == 0 ||
        inNumberFrames == 0u) {
        return noErr;
    }

    size_t bpf = (size_t)rt->capture_bytes_per_frame;
    if (bpf == 0u || (size_t)inNumberFrames > rt->au_capture_scratch_cap / bpf) {
        __sync_fetch_and_add(&rt->au_capture_overruns, 1u);
        return noErr;
    }
    size_t byteCount = (size_t)inNumberFrames * bpf;

    AudioBufferList abl;
    abl.mNumberBuffers = 1u;
    abl.mBuffers[0].mNumberChannels = rt->capture_channels;
    abl.mBuffers[0].mDataByteSize = (UInt32)byteCount;
    abl.mBuffers[0].mData = rt->au_capture_scratch;

    /* Element 1 is always the RemoteIO hardware input bus */
    OSStatus st = AudioUnitRender(rt->remote_io_unit,
                                  ioActionFlags,
                                  inTimeStamp,
                                  1u,
                                  inNumberFrames,
                                  &abl);
    if (st != noErr) {
        return st;
    }

    size_t actualBytes = (size_t)abl.mBuffers[0].mDataByteSize;
    if (actualBytes > byteCount) {
        actualBytes = byteCount;
    }
    if (actualBytes > 0u) {
        int32_t hasCb = __sync_add_and_fetch(&rt->has_capture_cb, 0);
        int pushedCb = k93_audio_capture_push_pcm_s16(
            &rt->lf_capture_ring,
            (hasCb != 0) ? &rt->lf_capture_cb_ring : NULL,
            rt->au_capture_scratch,
            actualBytes,
            &rt->au_capture_overruns);
        if (pushedCb && rt->capture_cb_source_raw != NULL) {
            __unsafe_unretained dispatch_source_t src =
                (__bridge __unsafe_unretained dispatch_source_t)rt->capture_cb_source_raw;
            dispatch_source_merge_data(src, 1u);
        }
    }
    return noErr;
}
