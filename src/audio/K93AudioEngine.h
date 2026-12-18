/*
 * K93AudioEngine.h
 * K93ApplianceKit v2.0.0 - Dual-backend CoreAudio engine:
 *   1. Classic AudioQueue mode (44.1/48 kHz stereo PCM playback + 16 kHz mono capture)
 *   2. Low-latency AudioUnit RemoteIO mode (< 15 ms target latency, 256-frame / ~5.8 ms
 *      I/O buffer duration) backed by a lock-free SPSC ring buffer (zero locks,
 *      zero ObjC messaging, and zero allocations on real-time audio threads).
 */

#ifndef K93_AUDIO_ENGINE_H
#define K93_AUDIO_ENGINE_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Pure-C99 Lock-Free SPSC Ring Buffer & Real-Time Audio Render Helpers
 * ========================================================================= */

#define K93_AUDIO_UNIT_TARGET_IO_FRAMES         256u
#define K93_AUDIO_UNIT_DEFAULT_IO_DURATION_SEC  (256.0 / 44100.0)
#define K93_AUDIO_QUEUE_DEFAULT_IO_DURATION_SEC 0.020
#define K93_AUDIO_MAX_RENDER_FRAMES             4096u
#define K93_AUDIO_LF_RING_MIN_CAP               4096u
#define K93_AUDIO_LF_RING_MAX_CAP               (16u * 1024u * 1024u)

typedef enum K93AudioBackendModeC {
    K93_AUDIO_BACKEND_AUDIOQUEUE = 0,
    K93_AUDIO_BACKEND_AUDIOUNIT  = 1
} K93AudioBackendModeC;

/*
 * Wait-free Single-Producer Single-Consumer (SPSC) circular byte ring buffer.
 * Capacity is strictly a power of two so read_pos / write_pos advance with
 * modulo-2^32 unsigned wraparound and zero locks on the real-time audio thread.
 */
typedef struct K93AudioLockFreeRing {
    uint8_t          *buf;
    uint32_t          cap;
    uint32_t          mask;
    int               owns_buf;
    volatile uint32_t write_pos;
    uint8_t           _cacheline_pad[60];
    volatile uint32_t read_pos;
} K93AudioLockFreeRing;

static inline uint32_t k93_audio_lf_round_pow2(size_t n) {
    if (n < K93_AUDIO_LF_RING_MIN_CAP) {
        return (uint32_t)K93_AUDIO_LF_RING_MIN_CAP;
    }
    if (n >= K93_AUDIO_LF_RING_MAX_CAP) {
        return (uint32_t)K93_AUDIO_LF_RING_MAX_CAP;
    }
    uint32_t p = 1u;
    while ((size_t)p < n && p < (uint32_t)K93_AUDIO_LF_RING_MAX_CAP) {
        p <<= 1;
    }
    return p;
}

static inline int k93_audio_lf_ring_init(K93AudioLockFreeRing *r, size_t min_capacity) {
    if (!r) {
        return -1;
    }
    memset(r, 0, sizeof(*r));
    uint32_t cap = k93_audio_lf_round_pow2(min_capacity);
    uint8_t *mem = (uint8_t *)malloc((size_t)cap);
    if (!mem) {
        return -1;
    }
    r->buf = mem;
    r->cap = cap;
    r->mask = cap - 1u;
    r->write_pos = 0u;
    r->read_pos = 0u;
    r->owns_buf = 1;
    return 0;
}

/* Caller-backed init; `pow2_capacity` MUST be a non-zero power of two <= K93_AUDIO_LF_RING_MAX_CAP. */
static inline int k93_audio_lf_ring_init_static(K93AudioLockFreeRing *r,
                                                uint8_t *backing_buf,
                                                size_t pow2_capacity) {
    if (!r || !backing_buf || pow2_capacity == 0u ||
        pow2_capacity > (size_t)K93_AUDIO_LF_RING_MAX_CAP ||
        (pow2_capacity & (pow2_capacity - 1u)) != 0u) {
        return -1;
    }
    memset(r, 0, sizeof(*r));
    r->buf = backing_buf;
    r->cap = (uint32_t)pow2_capacity;
    r->mask = (uint32_t)(pow2_capacity - 1u);
    r->owns_buf = 0;
    return 0;
}

static inline void k93_audio_lf_ring_free(K93AudioLockFreeRing *r) {
    if (!r) {
        return;
    }
    if (r->owns_buf && r->buf) {
        free(r->buf);
    }
    memset(r, 0, sizeof(*r));
}

/* Must only be called when neither producer nor consumer is concurrently active. */
static inline void k93_audio_lf_ring_reset(K93AudioLockFreeRing *r) {
    if (!r) {
        return;
    }
    r->write_pos = 0u;
    r->read_pos = 0u;
    __sync_synchronize();
}

static inline size_t k93_audio_lf_ring_capacity(const K93AudioLockFreeRing *r) {
    return r ? (size_t)r->cap : 0u;
}

static inline size_t k93_audio_lf_ring_available(const K93AudioLockFreeRing *r) {
    if (!r || r->cap == 0u) {
        return 0u;
    }
    uint32_t rd = r->read_pos;
    __sync_synchronize();
    uint32_t w = r->write_pos;
    __sync_synchronize();
    int32_t diff = (int32_t)(w - rd);
    if (diff <= 0) {
        return 0u;
    }
    uint32_t avail = (uint32_t)diff;
    return (avail <= r->cap) ? (size_t)avail : (size_t)r->cap;
}

static inline size_t k93_audio_lf_ring_space(const K93AudioLockFreeRing *r) {
    if (!r || r->cap == 0u) {
        return 0u;
    }
    size_t avail = k93_audio_lf_ring_available(r);
    return (avail <= (size_t)r->cap) ? ((size_t)r->cap - avail) : 0u;
}

/* Lock-free producer write. Returns exact number of bytes written. */
static inline size_t k93_audio_lf_ring_write(K93AudioLockFreeRing *r,
                                             const void *src,
                                             size_t len) {
    if (!r || !r->buf || !src || len == 0u || r->cap == 0u) {
        return 0u;
    }
    uint32_t w = r->write_pos;
    uint32_t rd = r->read_pos;
    __sync_synchronize();

    uint32_t avail = (uint32_t)(w - rd);
    if (avail >= r->cap) {
        return 0u;
    }
    uint32_t space = r->cap - avail;
    uint32_t to_write = (len < (size_t)space) ? (uint32_t)len : space;
    if (to_write == 0u) {
        return 0u;
    }

    uint32_t idx = w & r->mask;
    uint32_t first = r->cap - idx;
    if (first > to_write) {
        first = to_write;
    }
    memcpy(r->buf + idx, src, (size_t)first);
    if (to_write > first) {
        memcpy(r->buf, (const uint8_t *)src + first, (size_t)(to_write - first));
    }

    __sync_synchronize();
    r->write_pos = w + to_write;
    return (size_t)to_write;
}

/* Lock-free consumer read (RT audio thread safe: zero locks, zero alloc). */
static inline size_t k93_audio_lf_ring_read(K93AudioLockFreeRing *r,
                                            void *dst,
                                            size_t len) {
    if (!r || !r->buf || !dst || len == 0u || r->cap == 0u) {
        return 0u;
    }
    uint32_t rd = r->read_pos;
    uint32_t w = r->write_pos;
    __sync_synchronize();

    uint32_t avail = (uint32_t)(w - rd);
    if (avail == 0u) {
        return 0u;
    }
    if (avail > r->cap) {
        avail = r->cap;
    }
    uint32_t to_read = (len < (size_t)avail) ? (uint32_t)len : avail;

    uint32_t idx = rd & r->mask;
    uint32_t first = r->cap - idx;
    if (first > to_read) {
        first = to_read;
    }
    memcpy(dst, r->buf + idx, (size_t)first);
    if (to_read > first) {
        memcpy((uint8_t *)dst + first, r->buf, (size_t)(to_read - first));
    }

    __sync_synchronize();
    r->read_pos = rd + to_read;
    return (size_t)to_read;
}

/*
 * Computes preferred AVAudioSession I/O buffer duration in seconds for a
 * requested frame slice (e.g. 256 frames @ 44.1 kHz = 0.005805 s ~= 5.8 ms;
 * 256 frames @ 48 kHz = 0.005333 s ~= 5.33 ms), clamped to [2 ms, 50 ms].
 */
static inline double k93_audio_recommended_io_duration(double sample_rate,
                                                       uint32_t target_frames) {
    if (!isfinite(sample_rate) || sample_rate < 8000.0 || sample_rate > 192000.0) {
        sample_rate = 48000.0;
    }
    if (target_frames == 0u) {
        target_frames = K93_AUDIO_UNIT_TARGET_IO_FRAMES;
    }
    double dur = (double)target_frames / sample_rate;
    if (dur < 0.002) {
        dur = 0.002;
    } else if (dur > 0.050) {
        dur = 0.050;
    }
    return dur;
}

/*
 * Estimates nominal output latency in milliseconds for a backend mode:
 *   - AudioUnit RemoteIO: ~1.5x I/O buffer duration (typically 8-12 ms < 15 ms)
 *   - AudioQueue (3 buffers): ~3x 20 ms buffers + I/O slice (~60-80 ms)
 */
static inline double k93_audio_estimate_latency_ms(int backend_mode,
                                                   double sample_rate,
                                                   double io_buffer_duration_sec) {
    double dur = (isfinite(io_buffer_duration_sec) && io_buffer_duration_sec > 0.0)
                     ? io_buffer_duration_sec
                     : ((backend_mode == K93_AUDIO_BACKEND_AUDIOUNIT)
                            ? k93_audio_recommended_io_duration(sample_rate, K93_AUDIO_UNIT_TARGET_IO_FRAMES)
                            : K93_AUDIO_QUEUE_DEFAULT_IO_DURATION_SEC);
    if (backend_mode == K93_AUDIO_BACKEND_AUDIOUNIT) {
        return dur * 1000.0 * 1.5;
    }
    return (3.0 * 20.0) + (dur * 1000.0);
}

/*
 * Real-time-safe PCM playback render step (zero locks, zero alloc, zero ObjC).
 * Reads up to `needed_bytes` from `ring`, zero-fills any shortfall, and
 * atomically increments `*underrun_counter` when playing with insufficient data.
 * Returns number of real PCM bytes read from the ring (0 == pure silence).
 */
static inline size_t k93_audio_render_pcm_s16(K93AudioLockFreeRing *ring,
                                              void *out_pcm,
                                              size_t needed_bytes,
                                              int32_t is_playing,
                                              volatile uint32_t *underrun_counter) {
    if (!out_pcm || needed_bytes == 0u) {
        return 0u;
    }
    if (!ring || is_playing == 0) {
        memset(out_pcm, 0, needed_bytes);
        return 0u;
    }
    size_t got = k93_audio_lf_ring_read(ring, out_pcm, needed_bytes);
    if (got < needed_bytes) {
        memset((uint8_t *)out_pcm + got, 0, needed_bytes - got);
        if (underrun_counter) {
            __sync_fetch_and_add(underrun_counter, 1u);
        }
    }
    return got;
}

/*
 * Real-time-safe PCM capture push step (zero locks, zero alloc, zero ObjC).
 * Writes captured PCM into `main_ring` (incrementing `*overrun_counter` on
 * drop) and optionally into `cb_ring`. Returns 1 if bytes were queued into
 * `cb_ring` (caller should wake async consumer), else 0.
 */
static inline int k93_audio_capture_push_pcm_s16(K93AudioLockFreeRing *main_ring,
                                                 K93AudioLockFreeRing *cb_ring,
                                                 const void *in_pcm,
                                                 size_t byte_count,
                                                 volatile uint32_t *overrun_counter) {
    if (!in_pcm || byte_count == 0u) {
        return 0;
    }
    if (main_ring) {
        size_t written = k93_audio_lf_ring_write(main_ring, in_pcm, byte_count);
        if (written < byte_count && overrun_counter) {
            __sync_fetch_and_add(overrun_counter, 1u);
        }
    }
    if (cb_ring) {
        size_t cb_written = k93_audio_lf_ring_write(cb_ring, in_pcm, byte_count);
        return (cb_written > 0u) ? 1 : 0;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

/* =========================================================================
 * Objective-C Dual-Backend CoreAudio Engine Interface
 * ========================================================================= */
#ifdef __OBJC__

#import <Foundation/Foundation.h>
#import <AudioToolbox/AudioToolbox.h>

struct K93ByteRing;

typedef NS_ENUM(NSInteger, K93AudioBackendMode) {
    K93AudioBackendModeAudioQueue = 0, /* Classic AudioQueue (~60-100 ms latency) */
    K93AudioBackendModeAudioUnit  = 1  /* Low-latency RemoteIO AudioUnit (< 15 ms, 256-frame I/O) */
};

@interface K93AudioEngine : NSObject

@property (nonatomic, readonly) K93AudioBackendMode backendMode;
@property (nonatomic, readonly) double playbackSampleRate; /* 44100.0 or 48000.0 */
@property (nonatomic, readonly) UInt32 playbackChannels;   /* 2 (stereo int16) */
@property (nonatomic, readonly) double captureSampleRate;  /* 16000.0 */
@property (nonatomic, readonly) UInt32 captureChannels;    /* 1 (mono int16) */
@property (nonatomic, readonly) double preferredIOBufferDuration;
@property (nonatomic, readonly) double estimatedLatencyMs;
@property (nonatomic, readonly, getter=isPlaying) BOOL playing;
@property (nonatomic, readonly, getter=isCapturing) BOOL capturing;
@property (nonatomic, readonly) struct K93ByteRing *playbackRing;
@property (nonatomic, readonly) struct K93ByteRing *captureRing;
@property (nonatomic, readonly) size_t playbackBufferedBytes;
@property (nonatomic, readonly) size_t captureBufferedBytes;
@property (nonatomic, readonly) uint64_t playbackUnderrunCount;
@property (nonatomic, readonly) uint64_t captureOverrunCount;

/* Optional real-time capture callback invoked off the RT thread when mic samples arrive. */
@property (nonatomic, copy) void (^onCaptureSamples)(const int16_t *samples, size_t frameCount);

/*
 * Default: 48000 Hz stereo playback, 16000 Hz mono capture, 65536-byte rings,
 * K93AudioBackendModeAudioQueue for 100% backwards compatibility.
 */
- (instancetype)initWithPlaybackSampleRate:(double)playbackRate
                         captureSampleRate:(double)captureRate
                         ringCapacityBytes:(size_t)ringCapacityBytes;

/*
 * Designated initializer with explicit backend mode selection
 * (K93AudioBackendModeAudioQueue or low-latency K93AudioBackendModeAudioUnit).
 */
- (instancetype)initWithPlaybackSampleRate:(double)playbackRate
                         captureSampleRate:(double)captureRate
                         ringCapacityBytes:(size_t)ringCapacityBytes
                               backendMode:(K93AudioBackendMode)backendMode;

/*
 * Switches backend mode while stopped (returns NO if playback or capture is active).
 */
- (BOOL)switchBackendMode:(K93AudioBackendMode)backendMode;

- (BOOL)startPlaybackError:(NSError **)error;
- (void)stopPlayback;

/* Writes interleaved stereo int16 PCM bytes into the active playback ring buffer. */
- (size_t)writePlaybackPCM:(const void *)pcmBytes byteLength:(size_t)byteLength;

- (BOOL)startCaptureError:(NSError **)error;
- (void)stopCapture;

/* Reads captured mono int16 PCM bytes from the active capture ring buffer. */
- (size_t)readCapturePCM:(void *)outBuffer maxBytes:(size_t)maxBytes;

/* Stops both playback and capture backends cleanly. */
- (void)stopAll;

@end

#endif /* __OBJC__ */

#endif /* K93_AUDIO_ENGINE_H */
