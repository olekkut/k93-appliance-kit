#ifndef K93_RING_BUFFER_H
#define K93_RING_BUFFER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * K93ByteRing: Zero-allocation (or heap-backed) circular byte ring buffer.
 * Uses explicit count tracking and overflow-safe 32-bit size_t arithmetic.
 * ========================================================================= */

typedef struct K93ByteRing {
    uint8_t *buf;
    size_t   cap;
    size_t   head;
    size_t   tail;
    size_t   count;
    int      owns_buf;
} K93ByteRing;

/* Initialize heap-backed byte ring of `capacity` bytes. Returns 0 on success, -1 on error. */
int    k93_byte_ring_init(K93ByteRing *r, size_t capacity);

/* Initialize caller-backed byte ring without heap allocation. Returns 0 on success, -1 on error. */
int    k93_byte_ring_init_static(K93ByteRing *r, uint8_t *backing_buf, size_t capacity);

/* Release resources (frees backing buffer only if heap-allocated by init). */
void   k93_byte_ring_free(K93ByteRing *r);

/* Empty the ring without freeing its backing storage. */
void   k93_byte_ring_reset(K93ByteRing *r);

/* Query current occupancy, remaining free space, and total capacity. */
size_t k93_byte_ring_available(const K93ByteRing *r);
size_t k93_byte_ring_space(const K93ByteRing *r);
size_t k93_byte_ring_capacity(const K93ByteRing *r);

/* Write up to `len` bytes into ring. Returns exact number of bytes written. */
size_t k93_byte_ring_write(K93ByteRing *r, const void *src, size_t len);

/* Read and consume up to `len` bytes from ring. Returns exact number of bytes read. */
size_t k93_byte_ring_read(K93ByteRing *r, void *dst, size_t len);

/* Copy up to `len` bytes without consuming them. Returns exact number of bytes copied. */
size_t k93_byte_ring_peek(const K93ByteRing *r, void *dst, size_t len);

/* Copy up to `len` bytes starting `offset` bytes from head without consuming. */
size_t k93_byte_ring_peek_at(const K93ByteRing *r, size_t offset, void *dst, size_t len);

/* Discard up to `len` bytes from head. Returns exact number of bytes discarded. */
size_t k93_byte_ring_consume(K93ByteRing *r, size_t len);

/* =========================================================================
 * K93FrameRing: Bounded circular variable-size packet/frame ring buffer
 * with oldest-frame eviction and multi-reader K93FrameCursor fan-out.
 * ========================================================================= */

#define K93_FRAME_FLAG_NONE     (0u)
#define K93_FRAME_FLAG_KEYFRAME (1u << 0)
#define K93_FRAME_FLAG_SPS_PPS  (1u << 1)
#define K93_FRAME_FLAG_AUDIO    (1u << 2)
#define K93_FRAME_FLAG_CONFIG   (1u << 3)

typedef struct K93FrameMeta {
    uint64_t seq;
    uint64_t pts_us;
    uint32_t flags;
    uint32_t size;
} K93FrameMeta;

typedef struct K93FrameSlot {
    uint64_t seq;
    uint64_t pts_us;
    uint32_t flags;
    uint32_t size;
    size_t   offset;
} K93FrameSlot;

typedef struct K93FrameRing {
    uint8_t      *data_buf;
    size_t        data_cap;
    size_t        data_head;
    size_t        data_tail;
    size_t        data_used;
    K93FrameSlot *slots;
    size_t        slot_cap;
    size_t        slot_head;
    size_t        slot_count;
    uint64_t      next_seq;
    uint64_t      evicted_count;
} K93FrameRing;

typedef struct K93FrameCursor {
    uint64_t next_seq;
    uint64_t skipped_count;
} K93FrameCursor;

/* Initialize frame ring with `data_capacity` payload bytes and `max_frames` slot entries. */
int      k93_frame_ring_init(K93FrameRing *fr, size_t data_capacity, size_t max_frames);

/* Free all internal buffers of the frame ring. */
void     k93_frame_ring_free(K93FrameRing *fr);

/* Discard all stored frames while preserving sequence continuity (next_seq continues). */
void     k93_frame_ring_reset(K93FrameRing *fr);

/*
 * Push a frame into the ring, evicting oldest frame(s) if needed to make room.
 * Returns 0 on success (writing assigned sequence >= 1 to out_seq if non-NULL),
 * or -1 if arguments are invalid or `len > data_capacity`.
 */
int      k93_frame_ring_push(K93FrameRing *fr,
                             const void *data,
                             size_t len,
                             uint64_t pts_us,
                             uint32_t flags,
                             uint64_t *out_seq);

size_t   k93_frame_ring_count(const K93FrameRing *fr);
size_t   k93_frame_ring_used_bytes(const K93FrameRing *fr);
uint64_t k93_frame_ring_oldest_seq(const K93FrameRing *fr);
uint64_t k93_frame_ring_latest_seq(const K93FrameRing *fr);

/* Initialize a multi-reader cursor. If start_at_latest_keyframe != 0, seeks to most recent
 * K93_FRAME_FLAG_KEYFRAME currently retained (or live edge if none). Otherwise starts at oldest. */
void     k93_frame_cursor_init(K93FrameCursor *cur,
                               const K93FrameRing *fr,
                               int start_at_latest_keyframe);

void     k93_frame_cursor_seek_oldest(K93FrameCursor *cur, const K93FrameRing *fr);
void     k93_frame_cursor_seek_live(K93FrameCursor *cur, const K93FrameRing *fr);

/* Seek cursor to latest keyframe in ring. Returns 1 if found, 0 if no keyframe is retained. */
int      k93_frame_cursor_seek_latest_keyframe(K93FrameCursor *cur, const K93FrameRing *fr);

/* Peek metadata for the next frame the cursor would read. Returns 1 if available, 0 if none, -2 on error. */
int      k93_frame_cursor_peek_meta(const K93FrameCursor *cur,
                                    const K93FrameRing *fr,
                                    K93FrameMeta *out_meta);

/*
 * Read next frame for this cursor into `dst` (up to `dst_cap`).
 * Return codes:
 *   1 : frame read and cursor advanced (out_meta populated if non-NULL)
 *   0 : no new frame available yet
 *  -1 : dst_cap too small (out_meta->size set to required size; cursor NOT advanced)
 *  -2 : invalid arguments
 * If frames were evicted before cursor read them, cursor advances to oldest available
 * frame and increments cur->skipped_count by the gap.
 */
int      k93_frame_cursor_read(K93FrameCursor *cur,
                               const K93FrameRing *fr,
                               void *dst,
                               size_t dst_cap,
                               K93FrameMeta *out_meta);

#ifdef __cplusplus
}
#endif

#endif /* K93_RING_BUFFER_H */
