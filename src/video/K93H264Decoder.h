/*
 * K93H264Decoder.h
 * K93ApplianceKit v2.0.0 - Dual-mode Apple A5 hardware H.264 decoder:
 *   1. Zero-copy AVSampleBufferDisplayLayer mode (DisplayImmediately)
 *   2. VTDecompressionSession NV12 CVPixelBufferRef callback mode
 *
 * v2.0.0 memory-hardening & zero-leak architecture:
 *   - Reusable bounded C99 AVCC staging buffer (256 KB soft cap; transient
 *     alloc+free for oversized outlier keyframes) with zero per-frame
 *     NSMutableData or SPS/PPS NSData churn in steady state.
 *   - Explicit IOSurface-backed NV12 destination attributes, synchronous
 *     default decode (prevents unbounded CVPixelBufferPool growth), and
 *     CVPixelBufferPoolFlush(kCVPixelBufferPoolFlushExcessBuffers) on
 *     flush, trimMemory, memory pressure, and session teardown.
 *   - Pure-C99 staging, NAL scan, and state-tracking helpers exported above
 *     #ifdef __OBJC__ for standalone dual-compiler host unit tests.
 */

#ifndef K93_H264_DECODER_H
#define K93_H264_DECODER_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "video/K93H264Parser.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Pure-C99 H.264 Staging Buffer, Access-Unit Scanner & State Helpers
 * ========================================================================= */

#define K93_H264_STAGING_KEEP_MAX_BYTES (256u * 1024u)
#define K93_H264_ASYNC_MAX_INFLIGHT     2
#define K93_H264_MAX_PARAM_SET_BYTES    256u

typedef struct K93H264AVCCStaging {
    uint8_t *buf;
    size_t   cap;
    size_t   keep_max;
} K93H264AVCCStaging;

typedef struct K93H264AccessUnitScan {
    const uint8_t *sps;
    size_t         sps_len;
    const uint8_t *pps;
    size_t         pps_len;
    size_t         vcl_avcc_bytes;
    int            has_idr;
    int            has_vcl;
    int            has_sei;
    int            is_direct_avcc;
} K93H264AccessUnitScan;

typedef struct K93H264DecodeStateTracker {
    uint8_t  sps[K93_H264_MAX_PARAM_SET_BYTES];
    size_t   sps_len;
    uint8_t  pps[K93_H264_MAX_PARAM_SET_BYTES];
    size_t   pps_len;
    int      configured;
    int      needs_session_rebuild;
    int      needs_keyframe;
    uint64_t decoded_frames;
    uint64_t dropped_frames;
    uint64_t recoveries;
} K93H264DecodeStateTracker;

static inline void k93_h264_staging_init(K93H264AVCCStaging *st, size_t keep_max) {
    if (!st) {
        return;
    }
    st->buf = NULL;
    st->cap = 0u;
    st->keep_max = (keep_max > 0u) ? keep_max : K93_H264_STAGING_KEEP_MAX_BYTES;
}

static inline void k93_h264_staging_free(K93H264AVCCStaging *st) {
    if (!st) {
        return;
    }
    free(st->buf);
    st->buf = NULL;
    st->cap = 0u;
}

static inline void k93_h264_staging_trim(K93H264AVCCStaging *st) {
    k93_h264_staging_free(st);
}

/*
 * Acquires a writable buffer of at least `needed` bytes.
 * - For `needed <= st->keep_max`, reuses/grows `st->buf` (zero steady-state malloc).
 * - For oversized outlier frames (`needed > st->keep_max`), returns a transient
 *   heap buffer (`*out_is_transient = 1`) freed immediately upon release so RSS
 *   never permanently balloons.
 */
static inline uint8_t *k93_h264_staging_acquire(K93H264AVCCStaging *st,
                                                size_t needed,
                                                int *out_is_transient) {
    if (out_is_transient) {
        *out_is_transient = 0;
    }
    if (!st || needed == 0u) {
        return NULL;
    }
    if (needed <= st->cap && st->buf != NULL) {
        return st->buf;
    }
    size_t keep_limit = (st->keep_max > 0u) ? st->keep_max : K93_H264_STAGING_KEEP_MAX_BYTES;
    if (needed > keep_limit) {
        uint8_t *tmp = (uint8_t *)malloc(needed);
        if (tmp && out_is_transient) {
            *out_is_transient = 1;
        }
        return tmp;
    }
    size_t new_cap = (st->cap == 0u) ? ((keep_limit < 4096u) ? keep_limit : 4096u) : st->cap;
    while (new_cap < needed) {
        if (new_cap >= keep_limit / 2u) {
            new_cap = keep_limit;
            break;
        }
        new_cap *= 2u;
    }
    if (new_cap < needed) {
        new_cap = needed;
    }
    uint8_t *grown = (uint8_t *)realloc(st->buf, new_cap);
    if (!grown) {
        return NULL;
    }
    st->buf = grown;
    st->cap = new_cap;
    return st->buf;
}

static inline void k93_h264_staging_release(K93H264AVCCStaging *st,
                                            uint8_t *ptr,
                                            int is_transient) {
    (void)st;
    if (is_transient && ptr != NULL) {
        free(ptr);
    }
}

static inline int k93_h264_nal_is_submitted_avcc(uint8_t nal_type) {
    return (nal_type == K93_H264_NAL_IDR ||
            nal_type == K93_H264_NAL_NON_IDR ||
            nal_type == K93_H264_NAL_SEI);
}

/*
 * Scans an Annex-B access unit with zero allocations, locating the latest
 * SPS/PPS pointers and computing the exact required 4-byte-prefixed AVCC VCL
 * payload size. Returns 0 on success, -1 on invalid arguments or overflow.
 */
static inline int k93_h264_scan_annexb_au(const uint8_t *buf,
                                          size_t len,
                                          K93H264AccessUnitScan *out_scan) {
    if (!buf || len == 0u || !out_scan) {
        return -1;
    }
    memset(out_scan, 0, sizeof(*out_scan));

    K93H264AnnexBIter it;
    K93H264NALUnit nal;
    k93_h264_annexb_iter_init(&it, buf, len);
    while (k93_h264_annexb_next(&it, &nal)) {
        if (nal.nal_type == K93_H264_NAL_SPS) {
            out_scan->sps = nal.data;
            out_scan->sps_len = nal.size;
        } else if (nal.nal_type == K93_H264_NAL_PPS) {
            out_scan->pps = nal.data;
            out_scan->pps_len = nal.size;
        } else if (k93_h264_nal_is_submitted_avcc(nal.nal_type)) {
            if (nal.size > (size_t)UINT32_MAX ||
                SIZE_MAX - out_scan->vcl_avcc_bytes < 4u ||
                SIZE_MAX - (out_scan->vcl_avcc_bytes + 4u) < nal.size) {
                return -1;
            }
            if (nal.nal_type == K93_H264_NAL_IDR) {
                out_scan->has_idr = 1;
                out_scan->has_vcl = 1;
            } else if (nal.nal_type == K93_H264_NAL_NON_IDR) {
                out_scan->has_vcl = 1;
            } else {
                out_scan->has_sei = 1;
            }
            out_scan->vcl_avcc_bytes += 4u + nal.size;
        }
    }
    return 0;
}

/* Packs VCL/SEI NALUs from Annex-B into caller-provided AVCC staging buffer. */
static inline int k93_h264_pack_annexb_vcl_avcc(const uint8_t *buf,
                                                size_t len,
                                                uint8_t *dst,
                                                size_t dst_cap,
                                                size_t *out_len) {
    if (!buf || len == 0u || !dst || !out_len) {
        return -1;
    }
    size_t pos = 0u;
    K93H264AnnexBIter it;
    K93H264NALUnit nal;
    k93_h264_annexb_iter_init(&it, buf, len);
    while (k93_h264_annexb_next(&it, &nal)) {
        if (!k93_h264_nal_is_submitted_avcc(nal.nal_type)) {
            continue;
        }
        if (nal.size > (size_t)UINT32_MAX ||
            dst_cap < 4u || pos > dst_cap - 4u || nal.size > dst_cap - pos - 4u) {
            return -1;
        }
        dst[pos]      = (uint8_t)((nal.size >> 24) & 0xFFu);
        dst[pos + 1u] = (uint8_t)((nal.size >> 16) & 0xFFu);
        dst[pos + 2u] = (uint8_t)((nal.size >> 8)  & 0xFFu);
        dst[pos + 3u] = (uint8_t)(nal.size         & 0xFFu);
        memcpy(dst + pos + 4u, nal.data, nal.size);
        pos += 4u + nal.size;
    }
    *out_len = pos;
    return 0;
}

/*
 * Scans a 4-byte length-prefixed AVCC access unit. Sets `is_direct_avcc = 1`
 * when the entire buffer is already strictly contiguous submitted VCL/SEI
 * AVCC NALUs (zero copy required!).
 */
static inline int k93_h264_scan_avcc_au(const uint8_t *buf,
                                        size_t len,
                                        K93H264AccessUnitScan *out_scan) {
    if (!buf || len < 5u || !out_scan) {
        return -1;
    }
    memset(out_scan, 0, sizeof(*out_scan));

    int all_submitted = 1;
    size_t consumed_bytes = 0u;
    K93H264AVCCIter it;
    K93H264NALUnit nal;
    k93_h264_avcc_iter_init(&it, buf, len);
    while (k93_h264_avcc_next(&it, &nal)) {
        if (SIZE_MAX - consumed_bytes < 4u || SIZE_MAX - (consumed_bytes + 4u) < nal.size) {
            return -1;
        }
        consumed_bytes += 4u + nal.size;
        if (nal.nal_type == K93_H264_NAL_SPS) {
            out_scan->sps = nal.data;
            out_scan->sps_len = nal.size;
            all_submitted = 0;
        } else if (nal.nal_type == K93_H264_NAL_PPS) {
            out_scan->pps = nal.data;
            out_scan->pps_len = nal.size;
            all_submitted = 0;
        } else if (k93_h264_nal_is_submitted_avcc(nal.nal_type)) {
            if (nal.size > (size_t)UINT32_MAX ||
                SIZE_MAX - out_scan->vcl_avcc_bytes < 4u ||
                SIZE_MAX - (out_scan->vcl_avcc_bytes + 4u) < nal.size) {
                return -1;
            }
            if (nal.nal_type == K93_H264_NAL_IDR) {
                out_scan->has_idr = 1;
                out_scan->has_vcl = 1;
            } else if (nal.nal_type == K93_H264_NAL_NON_IDR) {
                out_scan->has_vcl = 1;
            } else {
                out_scan->has_sei = 1;
            }
            out_scan->vcl_avcc_bytes += 4u + nal.size;
        } else {
            all_submitted = 0;
        }
    }

    if (consumed_bytes != len) {
        return -1;
    }

    if (all_submitted && out_scan->has_vcl && out_scan->vcl_avcc_bytes == len) {
        out_scan->is_direct_avcc = 1;
    }
    return 0;
}

/* Packs VCL/SEI NALUs from an AVCC access unit (stripping embedded SPS/PPS/AUD). */
static inline int k93_h264_pack_avcc_vcl(const uint8_t *buf,
                                         size_t len,
                                         uint8_t *dst,
                                         size_t dst_cap,
                                         size_t *out_len) {
    if (!buf || len < 5u || !dst || !out_len) {
        return -1;
    }
    size_t pos = 0u;
    size_t consumed_bytes = 0u;
    K93H264AVCCIter it;
    K93H264NALUnit nal;
    k93_h264_avcc_iter_init(&it, buf, len);
    while (k93_h264_avcc_next(&it, &nal)) {
        if (SIZE_MAX - consumed_bytes < 4u || SIZE_MAX - (consumed_bytes + 4u) < nal.size) {
            return -1;
        }
        consumed_bytes += 4u + nal.size;
        if (!k93_h264_nal_is_submitted_avcc(nal.nal_type)) {
            continue;
        }
        if (nal.size > (size_t)UINT32_MAX ||
            dst_cap < 4u || pos > dst_cap - 4u || nal.size > dst_cap - pos - 4u) {
            return -1;
        }
        dst[pos]      = (uint8_t)((nal.size >> 24) & 0xFFu);
        dst[pos + 1u] = (uint8_t)((nal.size >> 16) & 0xFFu);
        dst[pos + 2u] = (uint8_t)((nal.size >> 8)  & 0xFFu);
        dst[pos + 3u] = (uint8_t)(nal.size         & 0xFFu);
        memcpy(dst + pos + 4u, nal.data, nal.size);
        pos += 4u + nal.size;
    }
    if (consumed_bytes != len) {
        return -1;
    }
    *out_len = pos;
    return 0;
}

static inline void k93_h264_state_init(K93H264DecodeStateTracker *s) {
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));
}

static inline int k93_h264_state_param_sets_match(const K93H264DecodeStateTracker *s,
                                                  const uint8_t *sps,
                                                  size_t sps_len,
                                                  const uint8_t *pps,
                                                  size_t pps_len) {
    if (!s || !s->configured || !sps || sps_len == 0u || !pps || pps_len == 0u) {
        return 0;
    }
    if (s->sps_len != sps_len || s->pps_len != pps_len) {
        return 0;
    }
    return (memcmp(s->sps, sps, sps_len) == 0 &&
            memcmp(s->pps, pps, pps_len) == 0) ? 1 : 0;
}

static inline void k93_h264_state_on_configured(K93H264DecodeStateTracker *s,
                                                const uint8_t *sps,
                                                size_t sps_len,
                                                const uint8_t *pps,
                                                size_t pps_len) {
    if (!s) {
        return;
    }
    if (sps && sps_len > 0u && sps_len <= sizeof(s->sps)) {
        memcpy(s->sps, sps, sps_len);
        s->sps_len = sps_len;
    } else {
        s->sps_len = 0u;
    }
    if (pps && pps_len > 0u && pps_len <= sizeof(s->pps)) {
        memcpy(s->pps, pps, pps_len);
        s->pps_len = pps_len;
    } else {
        s->pps_len = 0u;
    }
    s->configured = 1;
    s->needs_session_rebuild = 0;
}

static inline void k93_h264_state_mark_recovery_needed(K93H264DecodeStateTracker *s) {
    if (!s) {
        return;
    }
    s->needs_session_rebuild = 1;
    s->needs_keyframe = 1;
}

/*
 * Returns 1 if a non-IDR frame should be dropped while waiting for a recovery
 * keyframe (incrementing dropped_frames); clears needs_keyframe on IDR.
 */
static inline int k93_h264_state_should_drop_before_keyframe(K93H264DecodeStateTracker *s,
                                                             int is_keyframe) {
    if (!s) {
        return 0;
    }
    if (is_keyframe) {
        s->needs_keyframe = 0;
        return 0;
    }
    if (s->needs_keyframe) {
        s->dropped_frames++;
        return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

/* =========================================================================
 * Objective-C Hardware VideoToolbox Decoder Interface
 * ========================================================================= */
#ifdef __OBJC__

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
@property (nonatomic, readonly) uint64_t droppedFrameCount;
@property (nonatomic, readonly) uint64_t errorCount;
@property (nonatomic, readonly) uint64_t recoveryCount;
@property (nonatomic, readonly) size_t stagingBufferCapacity;

/*
 * Controls whether VTDecompressionSessionDecodeFrame runs asynchronously.
 * Defaults to NO (synchronous on caller's worker thread) so decoded
 * CVPixelBuffers return immediately to VideoToolbox's pool before the next
 * frame is submitted, preventing CVPixelBufferPool RSS growth on 512 MB iPad 2.
 * When set to YES, in-flight async frames are strictly bounded to
 * K93_H264_ASYNC_MAX_INFLIGHT (2).
 */
@property (nonatomic, assign) BOOL asynchronousDecompression;

/*
 * Invoked in PixelBuffer mode when VideoToolbox emits a decoded NV12 frame.
 * OWNERSHIP CONTRACT: `pixelBuffer` is BORROWED for the duration of this
 * callback only (VideoToolbox owns it and recycles it into its CVPixelBufferPool
 * as soon as the callback returns). Callers MUST NOT call CVPixelBufferRelease
 * without a matching CVPixelBufferRetain. If retained for asynchronous GPU
 * presentation, release the prior retained frame promptly and flush
 * CVOpenGLESTextureCache so IOSurfaces return to the pool without RSS growth.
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
 * Automatically extracts SPS/PPS, converts VCL NALUs to 4-byte big-endian AVCC
 * using a reusable bounded staging buffer, builds CMSampleBufferRef, and
 * submits to DisplayLayer or VTDecompressionSession.
 */
- (BOOL)decodeAnnexBFrame:(NSData *)annexBData
                    ptsUs:(uint64_t)ptsUs
                    error:(NSError **)error;

/* Zero-NSData-wrapper variant of -decodeAnnexBFrame:ptsUs:error:. */
- (BOOL)decodeAnnexBBytes:(const uint8_t *)bytes
                   length:(size_t)length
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

/* Zero-NSData-wrapper variant of -decodeAVCCFrame:ptsUs:isKeyframe:error:. */
- (BOOL)decodeAVCCBytes:(const uint8_t *)bytes
                 length:(size_t)length
                  ptsUs:(uint64_t)ptsUs
             isKeyframe:(BOOL)isKeyframe
                  error:(NSError **)error;

/*
 * Flushes pending asynchronous frames, waits for completion, and flushes
 * excess idle buffers from VideoToolbox's CVPixelBufferPool.
 */
- (void)flush;

/*
 * Releases excess idle buffers from VideoToolbox's CVPixelBufferPool and frees
 * the reusable staging buffer without tearing down the active decode session.
 */
- (void)trimMemory;

/* Invalidates VideoToolbox session, format description, staging buffer, and display layer. */
- (void)invalidate;

@end

#endif /* __OBJC__ */

#endif /* K93_H264_DECODER_H */
