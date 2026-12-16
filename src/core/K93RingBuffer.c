#include "core/K93RingBuffer.h"

#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Overflow-safe modular index advancement for 32-bit size_t
 * ========================================================================= */

static size_t k93_ring_advance(size_t pos, size_t delta, size_t cap) {
    /* Precondition: pos < cap, delta <= cap, cap > 0 */
    size_t rem = cap - pos;
    if (delta < rem) {
        return pos + delta;
    }
    return delta - rem;
}

static void k93_ring_copy_in(uint8_t *buf, size_t cap, size_t pos, const void *src, size_t len) {
    if (len == 0) {
        return;
    }
    size_t first = cap - pos;
    if (first > len) {
        first = len;
    }
    memcpy(buf + pos, src, first);
    if (len > first) {
        memcpy(buf, (const uint8_t *)src + first, len - first);
    }
}

static void k93_ring_copy_out(const uint8_t *buf, size_t cap, size_t pos, void *dst, size_t len) {
    if (len == 0) {
        return;
    }
    size_t first = cap - pos;
    if (first > len) {
        first = len;
    }
    memcpy(dst, buf + pos, first);
    if (len > first) {
        memcpy((uint8_t *)dst + first, buf, len - first);
    }
}

/* =========================================================================
 * K93ByteRing
 * ========================================================================= */

int k93_byte_ring_init(K93ByteRing *r, size_t capacity) {
    if (!r || capacity == 0) {
        return -1;
    }
    memset(r, 0, sizeof(*r));
    uint8_t *mem = (uint8_t *)malloc(capacity);
    if (!mem) {
        return -1;
    }
    r->buf = mem;
    r->cap = capacity;
    r->owns_buf = 1;
    return 0;
}

int k93_byte_ring_init_static(K93ByteRing *r, uint8_t *backing_buf, size_t capacity) {
    if (!r || !backing_buf || capacity == 0) {
        return -1;
    }
    memset(r, 0, sizeof(*r));
    r->buf = backing_buf;
    r->cap = capacity;
    r->owns_buf = 0;
    return 0;
}

void k93_byte_ring_free(K93ByteRing *r) {
    if (!r) {
        return;
    }
    if (r->owns_buf && r->buf) {
        free(r->buf);
    }
    memset(r, 0, sizeof(*r));
}

void k93_byte_ring_reset(K93ByteRing *r) {
    if (!r) {
        return;
    }
    r->head = 0;
    r->tail = 0;
    r->count = 0;
}

size_t k93_byte_ring_available(const K93ByteRing *r) {
    return r ? r->count : 0;
}

size_t k93_byte_ring_space(const K93ByteRing *r) {
    if (!r || r->cap < r->count) {
        return 0;
    }
    return r->cap - r->count;
}

size_t k93_byte_ring_capacity(const K93ByteRing *r) {
    return r ? r->cap : 0;
}

size_t k93_byte_ring_write(K93ByteRing *r, const void *src, size_t len) {
    if (!r || !r->buf || !src || len == 0 || r->cap == 0) {
        return 0;
    }
    size_t avail_space = k93_byte_ring_space(r);
    size_t to_write = (len < avail_space) ? len : avail_space;
    if (to_write == 0) {
        return 0;
    }
    k93_ring_copy_in(r->buf, r->cap, r->tail, src, to_write);
    r->tail = k93_ring_advance(r->tail, to_write, r->cap);
    r->count += to_write;
    return to_write;
}

size_t k93_byte_ring_peek_at(const K93ByteRing *r, size_t offset, void *dst, size_t len) {
    if (!r || !r->buf || !dst || len == 0 || r->cap == 0) {
        return 0;
    }
    if (offset >= r->count) {
        return 0;
    }
    size_t avail = r->count - offset;
    size_t to_read = (len < avail) ? len : avail;
    size_t start = k93_ring_advance(r->head, offset, r->cap);
    k93_ring_copy_out(r->buf, r->cap, start, dst, to_read);
    return to_read;
}

size_t k93_byte_ring_peek(const K93ByteRing *r, void *dst, size_t len) {
    return k93_byte_ring_peek_at(r, 0, dst, len);
}

size_t k93_byte_ring_consume(K93ByteRing *r, size_t len) {
    if (!r || !r->buf || len == 0 || r->cap == 0) {
        return 0;
    }
    size_t to_drop = (len < r->count) ? len : r->count;
    if (to_drop == 0) {
        return 0;
    }
    r->head = k93_ring_advance(r->head, to_drop, r->cap);
    r->count -= to_drop;
    return to_drop;
}

size_t k93_byte_ring_read(K93ByteRing *r, void *dst, size_t len) {
    size_t n = k93_byte_ring_peek(r, dst, len);
    if (n > 0) {
        (void)k93_byte_ring_consume(r, n);
    }
    return n;
}

/* =========================================================================
 * K93FrameRing & K93FrameCursor
 * ========================================================================= */

static const K93FrameSlot *k93_frame_slot_at(const K93FrameRing *fr, size_t logical_idx) {
    size_t physical = k93_ring_advance(fr->slot_head, logical_idx, fr->slot_cap);
    return &fr->slots[physical];
}

static void k93_frame_ring_evict_oldest(K93FrameRing *fr) {
    if (fr->slot_count == 0) {
        return;
    }
    const K93FrameSlot *oldest = &fr->slots[fr->slot_head];
    size_t sz = (size_t)oldest->size;
    if (sz > 0) {
        fr->data_head = k93_ring_advance(fr->data_head, sz, fr->data_cap);
        fr->data_used = (fr->data_used >= sz) ? (fr->data_used - sz) : 0;
    }
    fr->slot_head = k93_ring_advance(fr->slot_head, 1u, fr->slot_cap);
    fr->slot_count--;
    fr->evicted_count++;
}

int k93_frame_ring_init(K93FrameRing *fr, size_t data_capacity, size_t max_frames) {
    if (!fr || data_capacity == 0 || max_frames == 0) {
        return -1;
    }
    if (max_frames > (SIZE_MAX / sizeof(K93FrameSlot))) {
        return -1;
    }
    memset(fr, 0, sizeof(*fr));

    uint8_t *dbuf = (uint8_t *)malloc(data_capacity);
    if (!dbuf) {
        return -1;
    }
    K93FrameSlot *slots = (K93FrameSlot *)calloc(max_frames, sizeof(K93FrameSlot));
    if (!slots) {
        free(dbuf);
        return -1;
    }

    fr->data_buf = dbuf;
    fr->data_cap = data_capacity;
    fr->slots = slots;
    fr->slot_cap = max_frames;
    fr->next_seq = 1u;
    return 0;
}

void k93_frame_ring_free(K93FrameRing *fr) {
    if (!fr) {
        return;
    }
    free(fr->data_buf);
    free(fr->slots);
    memset(fr, 0, sizeof(*fr));
}

void k93_frame_ring_reset(K93FrameRing *fr) {
    if (!fr) {
        return;
    }
    fr->data_head = 0;
    fr->data_tail = 0;
    fr->data_used = 0;
    fr->slot_head = 0;
    fr->slot_count = 0;
    if (fr->next_seq == 0) {
        fr->next_seq = 1u;
    }
}

int k93_frame_ring_push(K93FrameRing *fr,
                        const void *data,
                        size_t len,
                        uint64_t pts_us,
                        uint32_t flags,
                        uint64_t *out_seq) {
    if (!fr || !fr->data_buf || !fr->slots || fr->data_cap == 0 || fr->slot_cap == 0) {
        return -1;
    }
    if (len > 0 && !data) {
        return -1;
    }
    if (len > fr->data_cap || len > (size_t)UINT32_MAX) {
        return -1;
    }

    while (fr->slot_count >= fr->slot_cap || (fr->data_cap - fr->data_used) < len) {
        if (fr->slot_count == 0) {
            /* Should be unreachable since len <= data_cap and slot_cap >= 1. */
            return -1;
        }
        k93_frame_ring_evict_oldest(fr);
    }

    size_t write_offset = fr->data_tail;
    if (len > 0) {
        k93_ring_copy_in(fr->data_buf, fr->data_cap, write_offset, data, len);
        fr->data_tail = k93_ring_advance(fr->data_tail, len, fr->data_cap);
        fr->data_used += len;
    }

    size_t slot_idx = k93_ring_advance(fr->slot_head, fr->slot_count, fr->slot_cap);
    K93FrameSlot *slot = &fr->slots[slot_idx];
    uint64_t seq = fr->next_seq;
    fr->next_seq++;
    if (fr->next_seq == 0) {
        fr->next_seq = 1u;
    }

    slot->seq = seq;
    slot->pts_us = pts_us;
    slot->flags = flags;
    slot->size = (uint32_t)len;
    slot->offset = write_offset;
    fr->slot_count++;

    if (out_seq) {
        *out_seq = seq;
    }
    return 0;
}

size_t k93_frame_ring_count(const K93FrameRing *fr) {
    return fr ? fr->slot_count : 0;
}

size_t k93_frame_ring_used_bytes(const K93FrameRing *fr) {
    return fr ? fr->data_used : 0;
}

uint64_t k93_frame_ring_oldest_seq(const K93FrameRing *fr) {
    if (!fr || !fr->slots || fr->slot_count == 0) {
        return 0;
    }
    return fr->slots[fr->slot_head].seq;
}

uint64_t k93_frame_ring_latest_seq(const K93FrameRing *fr) {
    if (!fr || !fr->slots || fr->slot_count == 0) {
        return 0;
    }
    return k93_frame_slot_at(fr, fr->slot_count - 1u)->seq;
}

void k93_frame_cursor_seek_oldest(K93FrameCursor *cur, const K93FrameRing *fr) {
    if (!cur) {
        return;
    }
    if (!fr || !fr->slots || fr->slot_count == 0) {
        cur->next_seq = fr ? fr->next_seq : 1u;
        return;
    }
    cur->next_seq = fr->slots[fr->slot_head].seq;
}

void k93_frame_cursor_seek_live(K93FrameCursor *cur, const K93FrameRing *fr) {
    if (!cur) {
        return;
    }
    cur->next_seq = (fr && fr->next_seq > 0) ? fr->next_seq : 1u;
}

int k93_frame_cursor_seek_latest_keyframe(K93FrameCursor *cur, const K93FrameRing *fr) {
    if (!cur || !fr || !fr->slots || fr->slot_count == 0) {
        return 0;
    }
    for (size_t i = fr->slot_count; i > 0; i--) {
        const K93FrameSlot *slot = k93_frame_slot_at(fr, i - 1u);
        if ((slot->flags & K93_FRAME_FLAG_KEYFRAME) != 0u) {
            cur->next_seq = slot->seq;
            return 1;
        }
    }
    return 0;
}

void k93_frame_cursor_init(K93FrameCursor *cur,
                           const K93FrameRing *fr,
                           int start_at_latest_keyframe) {
    if (!cur) {
        return;
    }
    cur->skipped_count = 0;
    if (start_at_latest_keyframe) {
        if (!k93_frame_cursor_seek_latest_keyframe(cur, fr)) {
            k93_frame_cursor_seek_live(cur, fr);
        }
    } else {
        k93_frame_cursor_seek_oldest(cur, fr);
    }
}

int k93_frame_cursor_peek_meta(const K93FrameCursor *cur,
                               const K93FrameRing *fr,
                               K93FrameMeta *out_meta) {
    if (!cur || !fr || !fr->slots) {
        return -2;
    }
    if (fr->slot_count == 0) {
        return 0;
    }

    uint64_t oldest = fr->slots[fr->slot_head].seq;
    uint64_t latest = k93_frame_slot_at(fr, fr->slot_count - 1u)->seq;
    uint64_t want = (cur->next_seq == 0 || cur->next_seq < oldest) ? oldest : cur->next_seq;
    if (want > latest) {
        return 0;
    }

    uint64_t delta = want - oldest;
    if (delta >= (uint64_t)fr->slot_count) {
        return 0;
    }
    const K93FrameSlot *slot = k93_frame_slot_at(fr, (size_t)delta);
    if (out_meta) {
        out_meta->seq = slot->seq;
        out_meta->pts_us = slot->pts_us;
        out_meta->flags = slot->flags;
        out_meta->size = slot->size;
    }
    return 1;
}

int k93_frame_cursor_read(K93FrameCursor *cur,
                          const K93FrameRing *fr,
                          void *dst,
                          size_t dst_cap,
                          K93FrameMeta *out_meta) {
    if (!cur || !fr || !fr->data_buf || !fr->slots) {
        return -2;
    }
    if (fr->slot_count == 0) {
        return 0;
    }

    uint64_t oldest = fr->slots[fr->slot_head].seq;
    uint64_t latest = k93_frame_slot_at(fr, fr->slot_count - 1u)->seq;

    uint64_t want = cur->next_seq;
    uint64_t gap = 0;
    if (want == 0) {
        want = oldest;
    } else if (want < oldest) {
        gap = oldest - want;
        want = oldest;
    }

    if (want > latest) {
        return 0;
    }

    uint64_t delta = want - oldest;
    if (delta >= (uint64_t)fr->slot_count) {
        return 0;
    }
    const K93FrameSlot *slot = k93_frame_slot_at(fr, (size_t)delta);

    if (out_meta) {
        out_meta->seq = slot->seq;
        out_meta->pts_us = slot->pts_us;
        out_meta->flags = slot->flags;
        out_meta->size = slot->size;
    }

    if ((size_t)slot->size > dst_cap) {
        return -1;
    }
    if (slot->size > 0 && !dst) {
        return -2;
    }

    if (slot->size > 0) {
        k93_ring_copy_out(fr->data_buf, fr->data_cap, slot->offset, dst, (size_t)slot->size);
    }

    cur->skipped_count += gap;
    cur->next_seq = slot->seq + 1u;
    return 1;
}
