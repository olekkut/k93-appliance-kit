/*
 * test_gpu_audio_video.c
 * K93ApplianceKit v2.0.0 - Pure-C99 Host Unit Tests for:
 *   1. Circular waterfall UV math & row-offset wrap logic (K93GLESFramebufferRenderer.h)
 *   2. Dirty-rect clipping, stride, alignment & packing validation (RGB565 / BGRA8 / RGBA8)
 *   3. H.264 Annex-B / AVCC bounded staging, NAL scan & decode state helpers (K93H264Decoder.h)
 *   4. Low-latency AudioUnit SPSC lock-free ring buffer & RT render/capture math (K93AudioEngine.h)
 *
 * Compiles cleanly under both clang and gcc with:
 *   -std=c99 -Wall -Wextra -Werror -Iinclude -Isrc
 *   src/gpu/K93GLESFramebufferMath.c src/video/K93H264Parser.c src/core/K93RingBuffer.c -lm
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/K93AudioEngine.h"
#include "core/K93RingBuffer.h"
#include "gpu/K93GLESFramebufferMath.h"
#include "gpu/K93GLESFramebufferRenderer.h"
#include "video/K93H264Decoder.h"
#include "video/K93H264Parser.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

/* =========================================================================
 * 1. Circular Waterfall UV Math & Row-Offset Wrap Logic
 * ========================================================================= */

static void test_waterfall_uv_math(void) {
    /* Offset normalization into [0.0, 1.0) */
    CHECK(fabsf(k93_gles_normalize_row_offset(0.0f) - 0.0f) < 1e-6f, "normalize 0.0 -> 0.0");
    CHECK(fabsf(k93_gles_normalize_row_offset(0.25f) - 0.25f) < 1e-6f, "normalize 0.25 -> 0.25");
    CHECK(fabsf(k93_gles_normalize_row_offset(1.0f) - 0.0f) < 1e-6f, "normalize 1.0 -> 0.0");
    CHECK(fabsf(k93_gles_normalize_row_offset(2.75f) - 0.75f) < 1e-6f, "normalize 2.75 -> 0.75");
    CHECK(fabsf(k93_gles_normalize_row_offset(-0.25f) - 0.75f) < 1e-6f, "normalize -0.25 -> 0.75");
    CHECK(fabsf(k93_gles_normalize_row_offset(-3.0f) - 0.0f) < 1e-6f, "normalize -3.0 -> 0.0");
    CHECK(k93_gles_normalize_row_offset((float)NAN) == 0.0f, "normalize NaN -> 0.0");
    CHECK(k93_gles_normalize_row_offset((float)INFINITY) == 0.0f, "normalize +Inf -> 0.0");
    CHECK(k93_gles_normalize_row_offset(-(float)INFINITY) == 0.0f, "normalize -Inf -> 0.0");

    /* Bit-exact desktop passthrough when rowOffset == 0.0f (bottom edge v=1.0 never wraps to 0!) */
    CHECK(k93_gles_waterfall_wrap_v(0.0f, 0.0f) == 0.0f, "wrap_v(0.0, 0.0) == 0.0");
    CHECK(k93_gles_waterfall_wrap_v(1.0f, 0.0f) == 1.0f, "wrap_v(1.0, 0.0) == 1.0 (no desktop seam wrap)");
    CHECK(fabsf(k93_gles_waterfall_wrap_v(0.75f, 0.5f) - 0.25f) < 1e-6f, "wrap_v(0.75, 0.5) == 0.25");
    CHECK(fabsf(k93_gles_waterfall_wrap_v(0.25f, 0.5f) - 0.75f) < 1e-6f, "wrap_v(0.25, 0.5) == 0.75");
    CHECK(fabsf(k93_gles_waterfall_wrap_v(0.5f, 0.5f) - 0.0f) < 1e-6f, "wrap_v(0.5, 0.5) == 0.0");

    /* Invalid waterfall dimensions rejected */
    K93WaterfallRingState bad;
    CHECK(k93_gles_waterfall_init(NULL, 96, K93_WATERFALL_SCROLL_DOWN) == -1, "waterfall init rejects NULL");
    CHECK(k93_gles_waterfall_init(&bad, 0, K93_WATERFALL_SCROLL_DOWN) == -1, "waterfall init rejects height 0");
    CHECK(k93_gles_waterfall_init(&bad, -10, K93_WATERFALL_SCROLL_DOWN) == -1, "waterfall init rejects negative height");
    CHECK(k93_gles_waterfall_init(&bad, 4096, K93_WATERFALL_SCROLL_DOWN) == -1, "waterfall init rejects height > 2048");

    /*
     * Zero-memmove NPOT waterfall simulation (H = 96, scroll DOWN = newest at top).
     * Upload 250 distinct row IDs into a simulated 96-row texture WITHOUT any memmove,
     * and verify after EVERY upload that shader V-sampling reads newest at screen row 0
     * and monotonically older history down to row min(step, H-1).
     */
    const int32_t npot_h = 96;
    K93WaterfallRingState wf_down;
    CHECK(k93_gles_waterfall_init(&wf_down, npot_h, K93_WATERFALL_SCROLL_DOWN) == 0,
          "waterfall scroll-down init NPOT H=96");

    int32_t tex_rows[96];
    memset(tex_rows, 0, sizeof(tex_rows));
    int down_all_exact = 1;
    int down_shader_exact = 1;
    for (int32_t step = 1; step <= 250; ++step) {
        float row_off = -1.0f;
        int32_t dst_row = k93_gles_waterfall_next_upload_row(&wf_down, &row_off);
        if (dst_row < 0 || dst_row >= npot_h || row_off < 0.0f || row_off >= 1.0f) {
            down_all_exact = 0;
            break;
        }
        tex_rows[dst_row] = step;

        int32_t check_rows = (step < npot_h) ? step : npot_h;
        for (int32_t srow = 0; srow < check_rows; ++srow) {
            int32_t expect_id = step - srow;
            int32_t mapped = k93_gles_waterfall_screen_row_to_tex_row(&wf_down, srow);
            if (mapped < 0 || mapped >= npot_h || tex_rows[mapped] != expect_id) {
                down_all_exact = 0;
            }
            /* Sample center of screen texel through fragment shader fract(v + uRowOffset) */
            float v_screen = ((float)srow + 0.5f) / (float)npot_h;
            float v_tex = k93_gles_waterfall_wrap_v(v_screen, row_off);
            int32_t sampled_row = (int32_t)floorf(v_tex * (float)npot_h);
            if (sampled_row < 0) sampled_row = 0;
            if (sampled_row >= npot_h) sampled_row = npot_h - 1;
            if (tex_rows[sampled_row] != expect_id) {
                down_shader_exact = 0;
            }
        }
    }
    CHECK(down_all_exact && wf_down.rows_uploaded == 250u,
          "NPOT H=96 scroll-down ring index exact across 250 zero-memmove uploads");
    CHECK(down_shader_exact,
          "NPOT H=96 scroll-down fragment shader fract(v + uRowOffset) texel lookup exact");

    /* Verify reset returns head_row to 0 */
    k93_gles_waterfall_reset(&wf_down);
    CHECK(wf_down.head_row == 0 && wf_down.rows_uploaded == 0u, "waterfall reset zeroes head_row and counter");

    /*
     * Zero-memmove NPOT waterfall simulation (H = 96, scroll UP = newest at bottom).
     * Upload 250 rows and verify screen row H-1 always samples newest row and
     * history marches upward row-by-row with zero memmove.
     */
    K93WaterfallRingState wf_up;
    CHECK(k93_gles_waterfall_init(&wf_up, npot_h, K93_WATERFALL_SCROLL_UP) == 0,
          "waterfall scroll-up init NPOT H=96");
    memset(tex_rows, 0, sizeof(tex_rows));
    int up_all_exact = 1;
    int up_shader_exact = 1;
    for (int32_t step = 1; step <= 250; ++step) {
        float row_off = -1.0f;
        int32_t dst_row = k93_gles_waterfall_next_upload_row(&wf_up, &row_off);
        if (dst_row < 0 || dst_row >= npot_h || row_off < 0.0f || row_off >= 1.0f) {
            up_all_exact = 0;
            break;
        }
        tex_rows[dst_row] = step;

        int32_t check_rows = (step < npot_h) ? step : npot_h;
        for (int32_t age = 0; age < check_rows; ++age) {
            int32_t srow = (npot_h - 1) - age;
            int32_t expect_id = step - age;
            int32_t mapped = k93_gles_waterfall_screen_row_to_tex_row(&wf_up, srow);
            if (mapped < 0 || mapped >= npot_h || tex_rows[mapped] != expect_id) {
                up_all_exact = 0;
            }
            float v_screen = ((float)srow + 0.5f) / (float)npot_h;
            float v_tex = k93_gles_waterfall_wrap_v(v_screen, row_off);
            int32_t sampled_row = (int32_t)floorf(v_tex * (float)npot_h);
            if (sampled_row < 0) sampled_row = 0;
            if (sampled_row >= npot_h) sampled_row = npot_h - 1;
            if (tex_rows[sampled_row] != expect_id) {
                up_shader_exact = 0;
            }
        }
    }
    CHECK(up_all_exact && wf_up.rows_uploaded == 250u,
          "NPOT H=96 scroll-up ring index exact across 250 zero-memmove uploads");
    CHECK(up_shader_exact,
          "NPOT H=96 scroll-up fragment shader fract(v + uRowOffset) texel lookup exact");

    /* Edge case: H = 1 degenerate height never divides by zero or goes OOB */
    K93WaterfallRingState wf_one;
    CHECK(k93_gles_waterfall_init(&wf_one, 1, K93_WATERFALL_SCROLL_DOWN) == 0, "waterfall init H=1");
    float off_one = -1.0f;
    CHECK(k93_gles_waterfall_next_upload_row(&wf_one, &off_one) == 0 && off_one == 0.0f,
          "waterfall H=1 upload returns row 0 and offset 0.0");
    CHECK(k93_gles_waterfall_screen_row_to_tex_row(&wf_one, -1) == -1 &&
          k93_gles_waterfall_screen_row_to_tex_row(&wf_one, 1) == -1,
          "screen_row_to_tex_row rejects OOB screen rows");
}

/* =========================================================================
 * 2. Dirty-Rect Clipping, Stride, Alignment & Packing Validation
 * ========================================================================= */

static void test_dirty_rect_validation_and_packing(void) {
    int32_t rx = 0, ry = 0, rw = 0, rh = 0;
    size_t row_bytes = 0u;
    int align = 0;

    /* Valid odd-width RGB565 dirty rect (13x7 inside 1440x900) */
    CHECK(k93_gles_validate_dirty_rect(1440, 900, K93_GLES_PIXFMT_RGB565,
                                       3.0, 5.0, 13.0, 7.0, 64u,
                                       &rx, &ry, &rw, &rh, &row_bytes, &align) == 0 &&
          rx == 3 && ry == 5 && rw == 13 && rh == 7 && row_bytes == 26u && align == 2,
          "odd-width RGB565 dirty rect validated (rowBytes=26, GL_UNPACK_ALIGNMENT=2)");

    /* Valid BGRA8 full-frame tightly packed (stride==0) */
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_BGRA8,
                                       0.0, 0.0, 1024.0, 768.0, 0u,
                                       &rx, &ry, &rw, &rh, &row_bytes, &align) == 0 &&
          rx == 0 && ry == 0 && rw == 1024 && rh == 768 && row_bytes == 4096u && align == 4,
          "full-frame BGRA8 dirty rect validated (rowBytes=4096, GL_UNPACK_ALIGNMENT=4)");

    /* Valid single-pixel corner dirty rect at (fbW-1, fbH-1) */
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_RGBA8,
                                       1023.0, 767.0, 1.0, 1.0, 4u,
                                       &rx, &ry, &rw, &rh, &row_bytes, &align) == 0 &&
          rx == 1023 && ry == 767 && rw == 1 && rh == 1 && row_bytes == 4u && align == 4,
          "bottom-right 1x1 RGBA8 corner rect accepted");

    /* Reject OOB / negative / zero / non-finite / bad stride / bad format */
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_BGRA8,
                                       1023.0, 0.0, 2.0, 1.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects rx + rw > fb_width");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_BGRA8,
                                       0.0, 767.0, 1.0, 2.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects ry + rh > fb_height");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_RGB565,
                                       -1.0, 0.0, 10.0, 10.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects negative origin");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_RGB565,
                                       0.0, 0.0, 0.0, 10.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects zero width");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_RGB565,
                                       (double)NAN, 0.0, 10.0, 10.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects NaN origin");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_RGB565,
                                       0.0, 0.0, (double)INFINITY, 10.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects Inf width");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, K93_GLES_PIXFMT_RGB565,
                                       0.0, 0.0, 13.0, 5.0, 24u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects stride < rowBytes (24 < 26)");
    CHECK(k93_gles_validate_dirty_rect(1024, 768, 99,
                                       0.0, 0.0, 10.0, 10.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects invalid pixel format");
    CHECK(k93_gles_validate_dirty_rect(4096, 768, K93_GLES_PIXFMT_BGRA8,
                                       0.0, 0.0, 10.0, 10.0, 0u,
                                       NULL, NULL, NULL, NULL, NULL, NULL) == -1,
          "dirty rect rejects fb_width > 2048");

    /* BGRA8 padded-stride packing + zero-alloc reuse across 300 iterations */
    uint8_t bgra_src[16 * 128];
    memset(bgra_src, 0xCC, sizeof(bgra_src));
    for (size_t y = 0u; y < 16u; ++y) {
        for (size_t x = 0u; x < 17u * 4u; ++x) {
            bgra_src[y * 128u + x] = (uint8_t)((y * 19u + x * 3u) & 0xFFu);
        }
    }
    uint8_t *scratch = NULL;
    size_t scratch_cap = 0u;
    const void *upload_ptr = NULL;
    CHECK(k93_gles_pack_dirty_rows(bgra_src, 17u * 4u, 16u, 128u, &scratch, &scratch_cap, &upload_ptr) == 0 &&
          upload_ptr == scratch && scratch_cap == 17u * 4u * 16u,
          "BGRA8 padded dirty-rect packing allocates exact 1088B");

    int bgra_exact = 1;
    const uint8_t *packed = (const uint8_t *)upload_ptr;
    for (size_t y = 0u; y < 16u; ++y) {
        for (size_t x = 0u; x < 17u * 4u; ++x) {
            if (packed[y * (17u * 4u) + x] != (uint8_t)((y * 19u + x * 3u) & 0xFFu)) {
                bgra_exact = 0;
            }
        }
    }
    CHECK(bgra_exact, "BGRA8 packed pixels match source byte-for-byte with zero canary bleed");

    uint8_t *pinned_ptr = scratch;
    size_t pinned_cap = scratch_cap;
    int zero_realloc = 1;
    for (int i = 0; i < 300; ++i) {
        size_t w = (size_t)(1 + (i % 17));
        size_t h = (size_t)(1 + (i % 16));
        if (k93_gles_pack_dirty_rows(bgra_src, w * 4u, h, 128u, &scratch, &scratch_cap, &upload_ptr) != 0 ||
            scratch != pinned_ptr || scratch_cap != pinned_cap) {
            zero_realloc = 0;
            break;
        }
    }
    CHECK(zero_realloc, "300 BGRA8 dirty-rect packs reuse scratch buffer with 0 reallocs");
    free(scratch);
}

/* =========================================================================
 * 3. H.264 Annex-B / AVCC Bounded Staging, Scan & Decode State Helpers
 * ========================================================================= */

static void test_h264_decoder_helpers(void) {
    /* Bounded staging buffer: steady-state reuse + transient oversized outlier */
    K93H264AVCCStaging st;
    k93_h264_staging_init(&st, 8192u);
    CHECK(st.buf == NULL && st.cap == 0u && st.keep_max == 8192u, "H264 staging init");

    int is_trans = -1;
    uint8_t *p1 = k93_h264_staging_acquire(&st, 1200u, &is_trans);
    CHECK(p1 != NULL && is_trans == 0 && st.cap == 4096u, "H264 staging first alloc 4096B");
    k93_h264_staging_release(&st, p1, is_trans);

    int stable_reuse = 1;
    for (int i = 0; i < 200; ++i) {
        size_t sz = (size_t)(256 + (i * 17) % 3500);
        uint8_t *p = k93_h264_staging_acquire(&st, sz, &is_trans);
        if (p != p1 || is_trans != 0 || st.cap != 4096u) {
            stable_reuse = 0;
            break;
        }
        k93_h264_staging_release(&st, p, is_trans);
    }
    CHECK(stable_reuse, "200 steady-state frames reuse staging buffer with 0 heap churn");

    /* Grow within keep_max (8192) */
    uint8_t *p2 = k93_h264_staging_acquire(&st, 6000u, &is_trans);
    CHECK(p2 != NULL && is_trans == 0 && st.cap == 8192u, "H264 staging grows up to keep_max=8192");
    k93_h264_staging_release(&st, p2, is_trans);

    /* Oversized outlier frame (> keep_max) uses transient buffer and never bloats st.cap */
    uint8_t *big = k93_h264_staging_acquire(&st, 24000u, &is_trans);
    CHECK(big != NULL && big != st.buf && is_trans == 1 && st.cap == 8192u,
          "H264 staging oversized outlier uses transient buffer without growing persistent cap");
    memset(big, 0xA5, 24000u);
    k93_h264_staging_release(&st, big, is_trans);
    CHECK(st.cap == 8192u, "H264 staging persistent cap unchanged after transient release");

    k93_h264_staging_trim(&st);
    CHECK(st.buf == NULL && st.cap == 0u, "H264 staging trim releases backing buffer to 0B");

    /* Annex-B scan + VCL/SEI AVCC packing (stripping AUD, SPS, PPS, Filler) */
    const uint8_t annexb_au[] = {
        0x00, 0x00, 0x00, 0x01, 0x09, 0xF0,                         /* AUD (stripped) */
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F, 0xDA,       /* SPS (5B) */
        0x00, 0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,       /* padded PPS (4B) */
        0x00, 0x00, 0x01,       0x06, 0x05, 0x01, 0xAA,             /* SEI (4B) */
        0x00, 0x00, 0x01,       0x0C, 0xFF, 0xFF,                   /* Filler (stripped) */
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x11, 0x22, 0x33  /* IDR (6B) */
    };
    K93H264AccessUnitScan scan;
    CHECK(k93_h264_scan_annexb_au(annexb_au, sizeof(annexb_au), &scan) == 0, "scan Annex-B AU");
    CHECK(scan.sps != NULL && scan.sps_len == 5u && scan.sps[0] == 0x67u, "Annex-B scan extracted SPS");
    CHECK(scan.pps != NULL && scan.pps_len == 4u && scan.pps[0] == 0x68u, "Annex-B scan extracted PPS");
    CHECK(scan.has_idr == 1 && scan.has_vcl == 1 && scan.has_sei == 1, "Annex-B scan flags IDR+VCL+SEI");
    CHECK(scan.vcl_avcc_bytes == (4u + 4u) + (4u + 6u), "Annex-B scan exact VCL+SEI AVCC size = 18B");

    uint8_t packed_avcc[64];
    size_t packed_len = 0u;
    CHECK(k93_h264_pack_annexb_vcl_avcc(annexb_au, sizeof(annexb_au),
                                        packed_avcc, sizeof(packed_avcc), &packed_len) == 0 &&
          packed_len == scan.vcl_avcc_bytes,
          "pack Annex-B VCL+SEI to AVCC exact size");
    /* Verify packed AVCC contains ONLY SEI (4B) + IDR (6B) with big-endian 4B length headers */
    CHECK(packed_avcc[0] == 0u && packed_avcc[3] == 4u && packed_avcc[4] == 0x06u &&
          packed_avcc[8] == 0u && packed_avcc[11] == 6u && packed_avcc[12] == 0x65u,
          "packed AVCC headers and NAL payloads exact (AUD/SPS/PPS/Filler stripped)");

    /* Direct zero-copy AVCC scan (pure VCL+SEI -> is_direct_avcc == 1) */
    K93H264AccessUnitScan avcc_direct;
    CHECK(k93_h264_scan_avcc_au(packed_avcc, packed_len, &avcc_direct) == 0 &&
          avcc_direct.is_direct_avcc == 1 && avcc_direct.has_idr == 1 && avcc_direct.vcl_avcc_bytes == packed_len,
          "pure VCL+SEI AVCC takes zero-copy direct path (is_direct_avcc == 1)");

    /* Mixed AVCC with embedded SPS+PPS+IDR -> is_direct_avcc == 0, strips SPS+PPS cleanly */
    uint8_t mixed_avcc[64];
    size_t mpos = 0u;
    mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 5;
    memcpy(mixed_avcc + mpos, scan.sps, 5u); mpos += 5u;
    mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 4;
    memcpy(mixed_avcc + mpos, scan.pps, 4u); mpos += 4u;
    mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 0; mixed_avcc[mpos++] = 5;
    mixed_avcc[mpos++] = 0x41u; mixed_avcc[mpos++] = 0x9Au; mixed_avcc[mpos++] = 0x01u;
    mixed_avcc[mpos++] = 0x02u; mixed_avcc[mpos++] = 0x03u;

    K93H264AccessUnitScan avcc_mixed;
    CHECK(k93_h264_scan_avcc_au(mixed_avcc, mpos, &avcc_mixed) == 0 &&
          avcc_mixed.is_direct_avcc == 0 && avcc_mixed.sps_len == 5u && avcc_mixed.pps_len == 4u &&
          avcc_mixed.has_vcl == 1 && avcc_mixed.has_idr == 0 && avcc_mixed.vcl_avcc_bytes == 9u,
          "mixed AVCC with SPS+PPS+NonIDR disables direct path and sizes VCL to 9B");

    uint8_t stripped_avcc[32];
    size_t stripped_len = 0u;
    CHECK(k93_h264_pack_avcc_vcl(mixed_avcc, mpos, stripped_avcc, sizeof(stripped_avcc), &stripped_len) == 0 &&
          stripped_len == 9u && stripped_avcc[3] == 5u && stripped_avcc[4] == 0x41u,
          "pack AVCC strips embedded SPS/PPS leaving clean 9B Non-IDR");

    /* SPS/PPS-only Annex-B frame */
    const uint8_t sps_pps_only[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80
    };
    K93H264AccessUnitScan ps_scan;
    CHECK(k93_h264_scan_annexb_au(sps_pps_only, sizeof(sps_pps_only), &ps_scan) == 0 &&
          ps_scan.sps_len == 4u && ps_scan.pps_len == 4u && ps_scan.has_vcl == 0 && ps_scan.vcl_avcc_bytes == 0u,
          "SPS/PPS-only Annex-B AU reports has_vcl==0 with valid param sets");

    /* Decode state tracker: SPS/PPS dedup + keyframe gating after recovery */
    K93H264DecodeStateTracker tr;
    k93_h264_state_init(&tr);
    CHECK(k93_h264_state_param_sets_match(&tr, scan.sps, scan.sps_len, scan.pps, scan.pps_len) == 0,
          "unconfigured tracker does not match SPS/PPS");
    k93_h264_state_on_configured(&tr, scan.sps, scan.sps_len, scan.pps, scan.pps_len);
    CHECK(k93_h264_state_param_sets_match(&tr, scan.sps, scan.sps_len, scan.pps, scan.pps_len) == 1,
          "configured tracker deduplicates identical SPS/PPS with 0 alloc");
    uint8_t alt_sps[5] = { 0x67, 0x64, 0x00, 0x1F, 0xAC };
    CHECK(k93_h264_state_param_sets_match(&tr, alt_sps, sizeof(alt_sps), scan.pps, scan.pps_len) == 0,
          "tracker detects changed SPS immediately");

    /* Normal stream accepts P-frame when not in recovery */
    CHECK(k93_h264_state_should_drop_before_keyframe(&tr, 0) == 0 && tr.dropped_frames == 0u,
          "normal state accepts non-IDR frames");
    /* Recovery drops P-frames cleanly until next IDR arrives */
    k93_h264_state_mark_recovery_needed(&tr);
    CHECK(tr.needs_session_rebuild == 1 && tr.needs_keyframe == 1,
          "mark_recovery_needed sets rebuild + keyframe gates");
    CHECK(k93_h264_state_should_drop_before_keyframe(&tr, 0) == 1 &&
          k93_h264_state_should_drop_before_keyframe(&tr, 0) == 1 &&
          tr.dropped_frames == 2u,
          "recovery drops non-IDR frames without rebuild storm");
    CHECK(k93_h264_state_should_drop_before_keyframe(&tr, 1) == 0 && tr.needs_keyframe == 0,
          "IDR clears needs_keyframe gate");
    CHECK(k93_h264_state_should_drop_before_keyframe(&tr, 0) == 0 && tr.dropped_frames == 2u,
          "post-IDR P-frames pass normally");
}

/* =========================================================================
 * 4. Low-Latency Audio Lock-Free SPSC Ring Buffer & RT Render/Capture Math
 * ========================================================================= */

static void test_audio_lockfree_and_render(void) {
    /* Power-of-two capacity rounding */
    CHECK(k93_audio_lf_round_pow2(0u) == 4096u, "round_pow2(0) == 4096");
    CHECK(k93_audio_lf_round_pow2(4096u) == 4096u, "round_pow2(4096) == 4096");
    CHECK(k93_audio_lf_round_pow2(4097u) == 8192u, "round_pow2(4097) == 8192");
    CHECK(k93_audio_lf_round_pow2(65536u) == 65536u, "round_pow2(65536) == 65536");
    CHECK(k93_audio_lf_round_pow2(K93_AUDIO_LF_RING_MAX_CAP + 100u) == K93_AUDIO_LF_RING_MAX_CAP,
          "round_pow2 clamps at max capacity");

    /* Static init rejects non-power-of-two */
    uint8_t static_bad[5000];
    K93AudioLockFreeRing sr;
    CHECK(k93_audio_lf_ring_init_static(&sr, static_bad, 5000u) == -1,
          "static LF ring rejects non-power-of-two capacity");
    CHECK(k93_audio_lf_ring_init_static(&sr, static_bad, 4096u) == 0 &&
          k93_audio_lf_ring_capacity(&sr) == 4096u &&
          k93_audio_lf_ring_space(&sr) == 4096u &&
          k93_audio_lf_ring_available(&sr) == 0u,
          "static LF ring accepts 4096B power-of-two");

    /* Heap LF ring: exact fill, overflow refusal, multi-wrap streaming FIFO fidelity */
    K93AudioLockFreeRing r;
    CHECK(k93_audio_lf_ring_init(&r, 4096u) == 0 && k93_audio_lf_ring_capacity(&r) == 4096u,
          "heap LF ring init 4096B");

    uint8_t tx[4096], rx[4096];
    for (size_t i = 0u; i < sizeof(tx); ++i) {
        tx[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
    }
    CHECK(k93_audio_lf_ring_write(&r, tx, 4096u) == 4096u &&
          k93_audio_lf_ring_available(&r) == 4096u &&
          k93_audio_lf_ring_space(&r) == 0u,
          "LF ring full write 4096B");
    CHECK(k93_audio_lf_ring_write(&r, tx, 16u) == 0u, "LF ring full rejects additional write");
    CHECK(k93_audio_lf_ring_read(&r, rx, 4096u) == 4096u &&
          memcmp(tx, rx, 4096u) == 0 &&
          k93_audio_lf_ring_available(&r) == 0u,
          "LF ring full read exact");

    /* Multi-wrap streaming in odd prime chunk sizes (50,000 bytes through 4096B ring) */
    uint32_t produced = 0u;
    uint32_t consumed = 0u;
    int fifo_ok = 1;
    uint8_t chunk_in[317], chunk_out[211];
    while (consumed < 50000u) {
        if (produced < 50000u) {
            size_t want_w = sizeof(chunk_in);
            if (50000u - produced < want_w) want_w = (size_t)(50000u - produced);
            for (size_t i = 0u; i < want_w; ++i) {
                chunk_in[i] = (uint8_t)(((produced + (uint32_t)i) * 13u + 5u) & 0xFFu);
            }
            size_t nw = k93_audio_lf_ring_write(&r, chunk_in, want_w);
            produced += (uint32_t)nw;
        }
        size_t nr = k93_audio_lf_ring_read(&r, chunk_out, sizeof(chunk_out));
        for (size_t i = 0u; i < nr; ++i) {
            uint8_t expect = (uint8_t)(((consumed + (uint32_t)i) * 13u + 5u) & 0xFFu);
            if (chunk_out[i] != expect) {
                fifo_ok = 0;
                break;
            }
        }
        consumed += (uint32_t)nr;
        if (!fifo_ok) break;
    }
    CHECK(fifo_ok && consumed == 50000u && k93_audio_lf_ring_available(&r) == 0u,
          "LF ring 50KB multi-wrap odd-chunk FIFO byte-exact");

    /* 32-bit unsigned counter wraparound across UINT32_MAX -> 0 (24/7 uptime safety) */
    r.write_pos = UINT32_MAX - 100u;
    r.read_pos = UINT32_MAX - 100u;
    CHECK(k93_audio_lf_ring_write(&r, tx, 512u) == 512u &&
          k93_audio_lf_ring_available(&r) == 512u &&
          r.write_pos == 411u,
          "LF ring write wraps uint32_t index across UINT32_MAX cleanly");
    memset(rx, 0, sizeof(rx));
    CHECK(k93_audio_lf_ring_read(&r, rx, 512u) == 512u &&
          memcmp(tx, rx, 512u) == 0 &&
          k93_audio_lf_ring_available(&r) == 0u &&
          r.read_pos == 411u,
          "LF ring read wraps uint32_t index across UINT32_MAX byte-exact");

    /* Low-latency RemoteIO I/O duration & latency estimation (< 15 ms target!) */
    double dur44 = k93_audio_recommended_io_duration(44100.0, K93_AUDIO_UNIT_TARGET_IO_FRAMES);
    double dur48 = k93_audio_recommended_io_duration(48000.0, K93_AUDIO_UNIT_TARGET_IO_FRAMES);
    double lat44 = k93_audio_estimate_latency_ms(K93_AUDIO_BACKEND_AUDIOUNIT, 44100.0, dur44);
    double lat48 = k93_audio_estimate_latency_ms(K93_AUDIO_BACKEND_AUDIOUNIT, 48000.0, dur48);
    double latAQ = k93_audio_estimate_latency_ms(K93_AUDIO_BACKEND_AUDIOQUEUE, 48000.0, K93_AUDIO_QUEUE_DEFAULT_IO_DURATION_SEC);
    CHECK(fabs(dur44 - (256.0 / 44100.0)) < 1e-6 && dur44 * 1000.0 < 6.0,
          "44.1 kHz 256-frame RemoteIO I/O buffer duration ~= 5.80 ms");
    CHECK(fabs(dur48 - (256.0 / 48000.0)) < 1e-6 && dur48 * 1000.0 < 5.5,
          "48.0 kHz 256-frame RemoteIO I/O buffer duration ~= 5.33 ms");
    CHECK(lat44 > 5.0 && lat44 < 15.0 && lat48 > 5.0 && lat48 < 15.0,
          "AudioUnit RemoteIO estimated latency strictly < 15 ms");
    CHECK(latAQ >= 60.0 && latAQ <= 100.0,
          "AudioQueue estimated latency in 60-100 ms range");
    CHECK(k93_audio_recommended_io_duration((double)NAN, 256u) >= 0.002 &&
          k93_audio_recommended_io_duration(48000.0, 1u) >= 0.002 &&
          k93_audio_recommended_io_duration(8000.0, 10000u) <= 0.050,
          "recommended_io_duration clamps NaN/tiny/huge into [2 ms, 50 ms]");

    /* Real-time lock-free PCM playback render helper (256 stereo int16 frames = 1024 bytes) */
    k93_audio_lf_ring_reset(&r);
    int16_t src_pcm[512]; /* 256 stereo frames = 1024 bytes */
    for (size_t i = 0u; i < 512u; ++i) {
        src_pcm[i] = (int16_t)((int32_t)(i * 53u) - 16000);
    }
    CHECK(k93_audio_lf_ring_write(&r, src_pcm, sizeof(src_pcm)) == sizeof(src_pcm),
          "push 256 stereo int16 frames (1024B) into playback LF ring");

    volatile uint32_t underruns = 0u;
    int16_t out_pcm[512];
    memset(out_pcm, 0x7F, sizeof(out_pcm));
    /* Stopped engine outputs silence without consuming ring or counting underrun */
    CHECK(k93_audio_render_pcm_s16(&r, out_pcm, sizeof(out_pcm), 0, &underruns) == 0u &&
          out_pcm[0] == 0 && out_pcm[511] == 0 &&
          underruns == 0u && k93_audio_lf_ring_available(&r) == sizeof(src_pcm),
          "stopped render outputs silence without consuming ring or counting underrun");

    /* Full render consumes 1024B exact with 0 underruns */
    CHECK(k93_audio_render_pcm_s16(&r, out_pcm, sizeof(out_pcm), 1, &underruns) == sizeof(out_pcm) &&
          memcmp(out_pcm, src_pcm, sizeof(out_pcm)) == 0 &&
          underruns == 0u,
          "full RT render copies 256 stereo frames exact with 0 underruns");

    /* Partial render (512B available for 1024B request): copies 512B, zeroes tail, increments underrun */
    CHECK(k93_audio_lf_ring_write(&r, src_pcm, 512u) == 512u, "push half-slice 512B");
    memset(out_pcm, 0x55, sizeof(out_pcm));
    CHECK(k93_audio_render_pcm_s16(&r, out_pcm, sizeof(out_pcm), 1, &underruns) == 512u &&
          memcmp(out_pcm, src_pcm, 512u) == 0 &&
          out_pcm[256] == 0 && out_pcm[511] == 0 &&
          underruns == 1u,
          "partial RT render zero-fills shortfall and increments underrun counter");

    /* Empty render outputs full silence and increments underrun */
    memset(out_pcm, 0x33, sizeof(out_pcm));
    CHECK(k93_audio_render_pcm_s16(&r, out_pcm, sizeof(out_pcm), 1, &underruns) == 0u &&
          out_pcm[0] == 0 && out_pcm[511] == 0 &&
          underruns == 2u,
          "empty RT render outputs full silence and increments underrun counter");

    /* Real-time lock-free capture push helper */
    K93AudioLockFreeRing cap_main, cap_cb;
    CHECK(k93_audio_lf_ring_init(&cap_main, 4096u) == 0 &&
          k93_audio_lf_ring_init(&cap_cb, 4096u) == 0,
          "capture main + callback LF rings init");
    volatile uint32_t overruns = 0u;
    int16_t mic_in[256]; /* 512B mono int16 */
    for (size_t i = 0u; i < 256u; ++i) mic_in[i] = (int16_t)(i * 17u - 2000);
    CHECK(k93_audio_capture_push_pcm_s16(&cap_main, &cap_cb, mic_in, sizeof(mic_in), &overruns) == 1 &&
          overruns == 0u &&
          k93_audio_lf_ring_available(&cap_main) == sizeof(mic_in) &&
          k93_audio_lf_ring_available(&cap_cb) == sizeof(mic_in),
          "capture push feeds both main and callback LF rings with 0 overruns");

    /* Without callback ring, returns 0 while still populating main_ring */
    CHECK(k93_audio_capture_push_pcm_s16(&cap_main, NULL, mic_in, sizeof(mic_in), &overruns) == 0 &&
          k93_audio_lf_ring_available(&cap_main) == 2u * sizeof(mic_in),
          "capture push with NULL cb_ring feeds main_ring and returns 0");

    /* Fill cap_main to trigger overrun counter */
    for (int i = 0; i < 8; ++i) {
        (void)k93_audio_capture_push_pcm_s16(&cap_main, NULL, mic_in, sizeof(mic_in), &overruns);
    }
    CHECK(overruns >= 2u, "capture push increments overrun counter when ring full");

    k93_audio_lf_ring_free(&cap_cb);
    k93_audio_lf_ring_free(&cap_main);
    k93_audio_lf_ring_free(&r);
}

/* =========================================================================
 * 5. v2.0.0 Code-Review Regressions (Float Wrap < 1.0f, Single-Row Pack,
 *    H264 Staging Small Cap, Truncated AVCC Reject, LF Ring Overtake Clamp)
 * ========================================================================= */

static void test_v200_review_regressions(void) {
    /* 1. Tiny negative float offset must wrap strictly into [0.0f, 1.0f) */
    float norm_tiny = k93_gles_normalize_row_offset(-1e-8f);
    float wrap_tiny = k93_gles_waterfall_wrap_v(0.0f, -1e-8f);
    CHECK(norm_tiny >= 0.0f && norm_tiny < 1.0f, "normalize_row_offset(-1e-8f) strictly in [0, 1)");
    CHECK(wrap_tiny >= 0.0f && wrap_tiny < 1.0f, "waterfall_wrap_v(0, -1e-8f) strictly in [0, 1)");

    /* 2. Single-row dirty rect (height == 1) takes zero-copy fast path even with padded stride */
    uint8_t padded_row[64];
    for (size_t i = 0; i < sizeof(padded_row); i++) padded_row[i] = (uint8_t)(i + 1u);
    uint8_t *scratch = NULL;
    size_t scratch_cap = 0u;
    const void *upload_ptr = NULL;
    CHECK(k93_gles_pack_dirty_rows(padded_row, 32u, 1u, 64u, &scratch, &scratch_cap, &upload_ptr) == 0 &&
          upload_ptr == padded_row && scratch == NULL && scratch_cap == 0u,
          "height==1 dirty rect with stride>row_bytes uses zero-copy fast path");
    free(scratch);

    /* 3. H264 staging with keep_max < 4096 respects keep_max */
    K93H264AVCCStaging st;
    k93_h264_staging_init(&st, 1024u);
    int is_trans = -1;
    uint8_t *sb = k93_h264_staging_acquire(&st, 512u, &is_trans);
    CHECK(sb != NULL && is_trans == 0 && st.cap <= 1024u,
          "H264 staging initial allocation clamps to keep_max when keep_max < 4096");
    k93_h264_staging_release(&st, sb, is_trans);
    k93_h264_staging_free(&st);

    /* 4. AVCC scan rejects truncated trailing NAL bytes */
    const uint8_t bad_avcc[] = {
        0x00, 0x00, 0x00, 0x04, 0x65, 0x88, 0x84, 0x11, /* valid 4B IDR NAL */
        0x00, 0x00, 0x00, 0x20, 0x41, 0x9A              /* truncated trailing NAL (claims 32B, only 2B) */
    };
    K93H264AccessUnitScan bad_scan;
    CHECK(k93_h264_scan_avcc_au(bad_avcc, sizeof(bad_avcc), &bad_scan) == -1,
          "AVCC scan rejects truncated trailing NAL");

    /* 5. LF ring available/space clamps safely on simulated concurrent overtake */
    K93AudioLockFreeRing r;
    CHECK(k93_audio_lf_ring_init(&r, 4096u) == 0, "reg LF ring init");
    r.write_pos = 100u;
    r.read_pos = 120u; /* simulated transient read_pos ahead of stale write_pos snapshot */
    CHECK(k93_audio_lf_ring_available(&r) == 0u && k93_audio_lf_ring_space(&r) == 4096u,
          "LF ring negative delta clamps to empty (0 available), not full");
    k93_audio_lf_ring_free(&r);
}

int main(void) {
    test_waterfall_uv_math();
    test_dirty_rect_validation_and_packing();
    test_h264_decoder_helpers();
    test_audio_lockfree_and_render();
    test_v200_review_regressions();
    printf("test_gpu_audio_video: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
