#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/K93DSP.h"
#include "gpu/K93GLESFramebufferMath.h"
#include "gpu/K93TerminalCore.h"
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
 * 1. K93TerminalCore (libvterm ANSI / 256-color / truecolor / scrollback / dirty)
 * ========================================================================= */

static void test_terminal_core(void) {
    K93TerminalCore *t = k93_terminal_create(10, 40, 20);
    CHECK(t != NULL, "terminal create 10x40 scrollback 20");
    if (!t) return;

    CHECK(k93_terminal_rows(t) == 10 && k93_terminal_cols(t) == 40, "terminal dims 10x40");
    CHECK(k93_terminal_scrollback_capacity(t) == 20, "terminal scrollback cap 20");

    /* Clear initial dirty flags, then feed colored SGR output */
    k93_terminal_clear_dirty(t);
    CHECK(k93_terminal_has_dirty_rows(t) == 0, "dirty rows cleared");

    const char *seq =
        "\x1b]0;K93SSH-Session\x07"
        "\x1b[1;4mHi\x1b[0m"
        "\x1b[38;5;196mR\x1b[0m"
        "\x1b[38;2;12;34;56m\x1b[48;2;90;80;70mT\x1b[0m";
    k93_terminal_feed(t, (const uint8_t *)seq, strlen(seq));

    CHECK(strcmp(k93_terminal_title(t), "K93SSH-Session") == 0, "OSC window title parsed");
    CHECK(k93_terminal_has_dirty_rows(t) == 1 && k93_terminal_is_row_dirty(t, 0) == 1, "row 0 marked dirty");
    CHECK(k93_terminal_is_row_dirty(t, 5) == 0, "untouched row 5 not dirty");

    K93TerminalCell c;
    CHECK(k93_terminal_get_cell(t, 0, 0, &c) == 0 && c.codepoint == 'H', "cell (0,0) == 'H'");
    CHECK((c.attrs & K93_TERM_ATTR_BOLD) && (c.attrs & K93_TERM_ATTR_UNDERLINE), "cell (0,0) bold+underline");
    CHECK(k93_terminal_get_cell(t, 0, 2, &c) == 0 && c.codepoint == 'R', "cell (0,2) == 'R' (256-color 196)");
    CHECK(((c.fg_rgba >> 24) & 0xFFu) >= 240u && ((c.fg_rgba >> 16) & 0xFFu) <= 10u, "256-color index 196 is bright red");
    CHECK(k93_terminal_get_cell(t, 0, 3, &c) == 0 && c.codepoint == 'T', "cell (0,3) == 'T' (truecolor)");
    CHECK(c.fg_rgba == 0x0C2238FFu && c.bg_rgba == 0x5A5046FFu, "24-bit truecolor fg/bg exact");

    K93TerminalCursor cur;
    k93_terminal_get_cursor(t, &cur);
    CHECK(cur.row == 0 && cur.col == 4 && cur.visible == 1, "cursor at (0,4)");

    /* Push 35 lines to exercise bounded scrollback ring (capacity 20) */
    for (int i = 0; i < 35; i++) {
        char line[32];
        snprintf(line, sizeof(line), "\r\nL%02d", i);
        k93_terminal_feed(t, (const uint8_t *)line, strlen(line));
    }
    int sb_cnt = k93_terminal_scrollback_count(t);
    CHECK(sb_cnt == 20, "scrollback capped cleanly at 20");
    CHECK(k93_terminal_get_scrollback_cell(t, 1, 0, &c) == 0 && c.codepoint == 'L', "scrollback cell readable");

    k93_terminal_set_scroll_offset(t, 5);
    CHECK(k93_terminal_scroll_offset(t) == 5, "scroll_offset set to 5");
    CHECK(k93_terminal_get_cell(t, 0, 0, &c) == 0 && c.codepoint == 'L', "viewport reads scrollback when scrolled up");
    k93_terminal_set_scroll_offset(t, 0);

    /* Alt-screen enter & leave */
    const char *alt_on = "\x1b[?1049h";
    const char *alt_off = "\x1b[?1049l";
    k93_terminal_feed(t, (const uint8_t *)alt_on, strlen(alt_on));
    CHECK(k93_terminal_alt_screen_active(t) == 1, "alt screen entered");
    k93_terminal_feed(t, (const uint8_t *)alt_off, strlen(alt_off));
    CHECK(k93_terminal_alt_screen_active(t) == 0, "alt screen left");

    /* Resize & input encoders */
    CHECK(k93_terminal_resize(t, 24, 80) == 0 && k93_terminal_rows(t) == 24 && k93_terminal_cols(t) == 80, "terminal resize 24x80");
    uint8_t kbuf[32];
    CHECK(k93_terminal_encode_ctrl_char('c', kbuf, sizeof(kbuf)) == 1 && kbuf[0] == 0x03, "CTRL+C == 0x03");
    size_t ulen = k93_terminal_encode_key(t, K93_TERM_KEY_UP, K93_TERM_MOD_NONE, kbuf, sizeof(kbuf));
    CHECK(ulen >= 3 && kbuf[0] == 0x1B, "UP arrow encodes ESC sequence");
    size_t mlen = k93_terminal_encode_mouse(t, 2, 5, 1, K93_TERM_MOUSE_PRESS, K93_TERM_MOD_NONE, kbuf, sizeof(kbuf));
    CHECK(mlen > 0 && kbuf[0] == 0x1B, "mouse CSI encoding non-empty");

    /* Regression: standalone ALT|CTRL invalid ctrl char must return 0 (no stray 0x1B), surrogates rejected */
    CHECK(k93_terminal_encode_utf8(NULL, '1', K93_TERM_MOD_ALT | K93_TERM_MOD_CTRL, kbuf, sizeof(kbuf)) == 0,
          "standalone ALT|CTRL non-ctrl char returns 0 (no stray ESC)");
    CHECK(k93_terminal_encode_utf8(NULL, 'c', K93_TERM_MOD_ALT | K93_TERM_MOD_CTRL, kbuf, sizeof(kbuf)) == 2 &&
          kbuf[0] == 0x1B && kbuf[1] == 0x03,
          "standalone ALT|CTRL+'c' encodes ESC + 0x03");
    CHECK(k93_terminal_encode_utf8(NULL, 0xD800u, K93_TERM_MOD_NONE, kbuf, sizeof(kbuf)) == 0,
          "UTF-16 high surrogate rejected");
    CHECK(k93_terminal_encode_utf8(NULL, 0xDFFFu, K93_TERM_MOD_NONE, kbuf, sizeof(kbuf)) == 0,
          "UTF-16 low surrogate rejected");

    k93_terminal_destroy(t);
}

/* =========================================================================
 * 2. K93H264Parser (Annex-B <-> AVCC, MPEG-TS Muxer, RFC 6184 RTP FU-A)
 * ========================================================================= */

typedef struct TSCapture {
    int count;
    int pat_count;
    int pmt_count;
    int vid_count;
    int bad_sync;
    int bad_cc;
    int last_vid_cc;
} TSCapture;

static void on_ts_packet(const uint8_t pkt[K93_TS_PACKET_SIZE], void *ctx) {
    TSCapture *c = (TSCapture *)ctx;
    c->count++;
    if (pkt[0] != K93_TS_SYNC_BYTE) {
        c->bad_sync++;
        return;
    }
    uint16_t pid = (uint16_t)(((uint16_t)(pkt[1] & 0x1Fu) << 8) | pkt[2]);
    uint8_t cc = (uint8_t)(pkt[3] & 0x0Fu);
    if (pid == K93_TS_PID_PAT) {
        c->pat_count++;
    } else if (pid == K93_TS_PID_PMT) {
        c->pmt_count++;
    } else if (pid == K93_TS_PID_H264) {
        if (c->last_vid_cc >= 0 && ((c->last_vid_cc + 1) & 0x0Fu) != cc) {
            c->bad_cc++;
        }
        c->last_vid_cc = cc;
        c->vid_count++;
    }
}

typedef struct RTPCapture {
    int count;
    int max_len;
    int marker_on_last;
    int bad_hdr;
    int fua_start;
    int fua_end;
    uint8_t reassembled[8192];
    size_t reassembled_len;
} RTPCapture;

static void on_rtp_pkt(const uint8_t *pkt, size_t len, void *ctx) {
    RTPCapture *c = (RTPCapture *)ctx;
    if (len < K93_RTP_HEADER_SIZE) {
        c->bad_hdr++;
        return;
    }
    if ((pkt[0] >> 6) != 2u) c->bad_hdr++;
    int marker = (pkt[1] & 0x80u) != 0;
    c->marker_on_last = marker;
    if ((int)len > c->max_len) c->max_len = (int)len;
    c->count++;

    const uint8_t *pl = pkt + K93_RTP_HEADER_SIZE;
    size_t pl_len = len - K93_RTP_HEADER_SIZE;
    if (pl_len >= 2 && (pl[0] & 0x1Fu) == K93_RTP_FU_A_TYPE) {
        uint8_t fu_ind = pl[0];
        uint8_t fu_hdr = pl[1];
        if (fu_hdr & 0x80u) {
            c->fua_start++;
            uint8_t reconstructed_nal_hdr = (uint8_t)((fu_ind & 0xE0u) | (fu_hdr & 0x1Fu));
            if (c->reassembled_len < sizeof(c->reassembled)) {
                c->reassembled[c->reassembled_len++] = reconstructed_nal_hdr;
            }
        }
        if (fu_hdr & 0x40u) {
            c->fua_end++;
        }
        size_t chunk = pl_len - 2;
        if (c->reassembled_len + chunk <= sizeof(c->reassembled)) {
            memcpy(c->reassembled + c->reassembled_len, pl + 2, chunk);
            c->reassembled_len += chunk;
        }
    } else if (c->reassembled_len + pl_len <= sizeof(c->reassembled)) {
        memcpy(c->reassembled + c->reassembled_len, pl, pl_len);
        c->reassembled_len += pl_len;
    }
}

static void test_h264_parser_ts_rtp(void) {
    /* Synthetic Annex-B stream: 4-byte SPS + 3-byte PPS + 4-byte IDR + 3-byte Non-IDR */
    const uint8_t annexb[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F, 0xDA,
        0x00, 0x00, 0x01,       0x68, 0xCE, 0x3C, 0x80,
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00, 0x10, 0x20,
        0x00, 0x00, 0x01,       0x41, 0x9A, 0x24
    };

    K93H264AnnexBIter ait;
    k93_h264_annexb_iter_init(&ait, annexb, sizeof(annexb));
    K93H264NALUnit nal;
    uint8_t types[4] = {0};
    int n_nals = 0;
    while (k93_h264_annexb_next(&ait, &nal) == 1 && n_nals < 4) {
        types[n_nals++] = nal.nal_type;
    }
    CHECK(n_nals == 4, "Annex-B iterator found 4 NALUs");
    CHECK(k93_h264_is_sps(types[0]) && k93_h264_is_pps(types[1]) &&
          k93_h264_is_idr(types[2]) && k93_h264_is_non_idr(types[3]),
          "NALU types SPS/PPS/IDR/Non-IDR");

    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_len = 0, pps_len = 0;
    CHECK(k93_h264_extract_sps_pps_annexb(annexb, sizeof(annexb), &sps, &sps_len, &pps, &pps_len) == 1,
          "extract SPS/PPS from Annex-B");
    CHECK(sps_len == 5 && sps[0] == 0x67 && pps_len == 4 && pps[0] == 0x68, "extracted SPS/PPS exact");

    /* Regression: Annex-B trailing_zero_8bits (5+ zeroes before start code) stripped from preceding NAL */
    const uint8_t annexb_pad[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F, 0xDA,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x68, 0xCE, 0x3C, 0x80
    };
    const uint8_t *psps = NULL, *ppps = NULL;
    size_t psps_len = 0, ppps_len = 0;
    CHECK(k93_h264_extract_sps_pps_annexb(annexb_pad, sizeof(annexb_pad), &psps, &psps_len, &ppps, &ppps_len) == 1,
          "extract SPS/PPS with 5-zero padding");
    CHECK(psps_len == 5 && memcmp(psps, sps, 5) == 0 && ppps_len == 4 && memcmp(ppps, pps, 4) == 0,
          "Annex-B strips trailing zero padding before start code");

    /* Annex-B -> AVCC -> Annex-B round-trip */
    size_t req_avcc = 0;
    CHECK(k93_h264_annexb_to_avcc(annexb, sizeof(annexb), NULL, 0, &req_avcc) == 0 && req_avcc > 0, "AVCC size query");
    uint8_t avcc[128];
    size_t avcc_len = 0;
    CHECK(k93_h264_annexb_to_avcc(annexb, sizeof(annexb), avcc, sizeof(avcc), &avcc_len) == 0 && avcc_len == req_avcc,
          "Annex-B -> AVCC conversion");

    const uint8_t *asps = NULL, *apps = NULL;
    size_t asps_len = 0, apps_len = 0;
    CHECK(k93_h264_extract_sps_pps_avcc(avcc, avcc_len, &asps, &asps_len, &apps, &apps_len) == 1,
          "extract SPS/PPS from AVCC");
    CHECK(asps_len == sps_len && memcmp(asps, sps, sps_len) == 0 && apps_len == pps_len && memcmp(apps, pps, pps_len) == 0,
          "AVCC SPS/PPS matches Annex-B");

    uint8_t back[128];
    size_t back_len = 0;
    CHECK(k93_h264_avcc_to_annexb(avcc, avcc_len, back, sizeof(back), &back_len) == 0 && back_len > 0,
          "AVCC -> Annex-B conversion");

    /* Truncated/corrupt AVCC rejected */
    const uint8_t bad_avcc[6] = {0x00, 0x00, 0x01, 0x00, 0x65, 0x00};
    size_t dummy = 0;
    CHECK(k93_h264_avcc_to_annexb(bad_avcc, sizeof(bad_avcc), back, sizeof(back), &dummy) < 0,
          "corrupt AVCC length rejected");

    /* 188-byte MPEG-TS muxer */
    const uint8_t crc_check_vec[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(k93_ts_crc32_mpeg2(crc_check_vec, 9) == 0x0376E6E7u, "MPEG-2 CRC32 standard check vector");

    K93TSMuxer mux;
    k93_ts_muxer_init(&mux);
    TSCapture tsc;
    memset(&tsc, 0, sizeof(tsc));
    tsc.last_vid_cc = -1;
    int npkts = k93_ts_write_h264_frame(&mux, annexb, sizeof(annexb), 90000, 90000, 1, on_ts_packet, &tsc);
    CHECK(npkts >= 3 && npkts == tsc.count, "TS mux emitted >= 3 packets");
    CHECK(tsc.bad_sync == 0 && tsc.bad_cc == 0, "TS sync bytes 0x47 and continuity counters valid");
    CHECK(tsc.pat_count == 1 && tsc.pmt_count == 1 && tsc.vid_count >= 1, "TS emitted PAT + PMT + H264 video");

    /* RFC 6184 RTP Single-NAL and FU-A fragmentation */
    K93RTPPacketizer rtp;
    k93_rtp_init(&rtp, 0x12345678u, 96, 1400);

    uint8_t small_nal[48];
    small_nal[0] = 0x67;
    for (int i = 1; i < 48; i++) small_nal[i] = (uint8_t)i;
    RTPCapture rcap;
    memset(&rcap, 0, sizeof(rcap));
    CHECK(k93_rtp_packetize_nal(&rtp, small_nal, sizeof(small_nal), 90000, 1, on_rtp_pkt, &rcap) == 1, "RTP Single-NAL 1 pkt");
    CHECK(rcap.bad_hdr == 0 && rcap.marker_on_last == 1 && rcap.reassembled_len == sizeof(small_nal) &&
          memcmp(rcap.reassembled, small_nal, sizeof(small_nal)) == 0, "RTP Single-NAL payload exact");

    uint8_t big_nal[4000];
    big_nal[0] = 0x65;
    for (int i = 1; i < 4000; i++) big_nal[i] = (uint8_t)((i * 31 + 7) & 0xFF);
    memset(&rcap, 0, sizeof(rcap));
    int fua_pkts = k93_rtp_packetize_nal(&rtp, big_nal, sizeof(big_nal), 180000, 1, on_rtp_pkt, &rcap);
    CHECK(fua_pkts >= 3 && fua_pkts == rcap.count, "RTP FU-A split 4000B NAL into >= 3 packets");
    CHECK(rcap.max_len <= 1400 && rcap.bad_hdr == 0, "RTP FU-A respects MTU <= 1400");
    CHECK(rcap.fua_start == 1 && rcap.fua_end == 1 && rcap.marker_on_last == 1, "RTP FU-A S/E/M flags exact");
    CHECK(rcap.reassembled_len == sizeof(big_nal) && memcmp(rcap.reassembled, big_nal, sizeof(big_nal)) == 0,
          "RTP FU-A reassembled NAL byte-exact");
}

/* =========================================================================
 * 3. K93DSP (FFT, Hann, dBFS, Resampler, I/Q, PCM)
 * ========================================================================= */

static void test_dsp(void) {
    const size_t N = 256;
    const int k0 = 7;
    const double two_pi = 6.28318530717958647692;

    float in_r[256], in_i[256], out_r[256], out_i[256];
    for (size_t m = 0; m < N; m++) {
        in_r[m] = (float)cos(two_pi * (double)k0 * (double)m / (double)N);
        in_i[m] = 0.0f;
    }

    K93DSPFFTPlan *plan = k93_dsp_fft_create(N);
    CHECK(plan != NULL && k93_dsp_fft_size(plan) == N, "FFT plan 256 created");
    CHECK(k93_dsp_fft_create(300) == NULL, "FFT rejects non-power-of-two");

    CHECK(k93_dsp_fft_forward(plan, in_r, NULL, out_r, out_i) == 0, "FFT real cosine forward");
    float peak_mag = sqrtf(out_r[k0] * out_r[k0] + out_i[k0] * out_i[k0]);
    float mirror_mag = sqrtf(out_r[N - (size_t)k0] * out_r[N - (size_t)k0] + out_i[N - (size_t)k0] * out_i[N - (size_t)k0]);
    float leak_mag = sqrtf(out_r[12] * out_r[12] + out_i[12] * out_i[12]);
    CHECK(fabsf(peak_mag - 128.0f) < 1e-2f && fabsf(mirror_mag - 128.0f) < 1e-2f, "FFT real cosine peak == N/2");
    CHECK(leak_mag < 1e-3f, "FFT non-tone bin near zero");

    /* Complex exponential exp(+j 2pi k0 m / N) -> single peak at bin k0 of magnitude N */
    for (size_t m = 0; m < N; m++) {
        double ph = two_pi * (double)k0 * (double)m / (double)N;
        in_r[m] = (float)cos(ph);
        in_i[m] = (float)sin(ph);
    }
    CHECK(k93_dsp_fft_forward(plan, in_r, in_i, in_r, in_i) == 0, "FFT in-place complex forward");
    float cpeak = sqrtf(in_r[k0] * in_r[k0] + in_i[k0] * in_i[k0]);
    float cmirror = sqrtf(in_r[N - (size_t)k0] * in_r[N - (size_t)k0] + in_i[N - (size_t)k0] * in_i[N - (size_t)k0]);
    CHECK(fabsf(cpeak - 256.0f) < 1e-2f && cmirror < 1e-2f, "FFT complex tone single-sided peak == N");

    /* dBFS spectrum */
    float db[129];
    k93_dsp_power_spectrum_db(out_r, out_i, N, db, 129, -120.0f);
    CHECK(fabsf(db[k0] - (-6.0206f)) < 0.05f, "dBFS unit cosine peak ~ -6.02 dBFS");
    CHECK(db[12] <= -100.0f, "dBFS quiet bin at floor");
    k93_dsp_fft_destroy(plan);

    /* Periodic Hann window (matches Apple vDSP_hann_window(..., 0): win[0]=0, win[N/2]=1, win[k]=win[N-k]) */
    float win[64];
    k93_dsp_hann_fill(win, 64);
    CHECK(fabsf(win[0]) < 1e-5f && fabsf(win[32] - 1.0f) < 1e-5f, "Periodic Hann win[0]==0 & win[N/2]==1");
    CHECK(fabsf(win[10] - win[54]) < 1e-5f && fabsf(win[1] - win[63]) < 1e-5f, "Periodic Hann symmetry win[k]==win[N-k]");
    float sig[64];
    for (int i = 0; i < 64; i++) sig[i] = 1.0f;
    k93_dsp_hann_window(sig, 64);
    CHECK(fabsf(sig[32] - win[32]) < 1e-5f, "k93_dsp_hann_window matches fill");

    /* Linear resampler (2x mono ramp) */
    const float ramp[5] = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    float up[16];
    size_t uframes = k93_dsp_resample_linear(ramp, 5, 1000.0, up, 16, 2000.0, 1);
    CHECK(uframes >= 8 && fabsf(up[0] - 0.0f) < 1e-4f && fabsf(up[1] - 0.5f) < 1e-4f && fabsf(up[2] - 1.0f) < 1e-4f,
          "linear resampler 2x interpolation exact");
    CHECK(k93_dsp_resample_linear(ramp, 5, (double)NAN, up, 16, 2000.0, 1) == 0,
          "linear resampler rejects NaN in_rate");
    CHECK(k93_dsp_resample_linear(ramp, 5, 1000.0, up, 16, (double)INFINITY, 1) == 0,
          "linear resampler rejects Inf out_rate");

    /* I/Q & PCM converters */
    const uint8_t iq8[4] = {0, 255, 128, 127};
    float fi[2], fq[2];
    k93_dsp_iq_u8_to_float(iq8, 2, fi, fq);
    CHECK(fabsf(fi[0] - (-1.0f)) < 1e-4f && fabsf(fq[0] - 1.0f) < 1e-4f, "IQ u8 endpoints [-1, +1]");
    CHECK(fabsf(fi[1]) < 0.01f && fabsf(fq[1]) < 0.01f, "IQ u8 midpoint near 0");

    const int16_t iq16[2] = {-32768, 16384};
    k93_dsp_iq_s16_to_float(iq16, 1, fi, fq);
    CHECK(fabsf(fi[0] - (-1.0f)) < 1e-5f && fabsf(fq[0] - 0.5f) < 1e-5f, "IQ s16 conversion exact");

    const int16_t pcm_in[4] = {-32768, -16384, 0, 16384};
    float pcm_f[4];
    int16_t pcm_out[4];
    k93_dsp_pcm_s16_to_float(pcm_in, 4, pcm_f);
    k93_dsp_pcm_float_to_s16(pcm_f, 4, pcm_out);
    CHECK(abs((int)pcm_out[0] - (int)pcm_in[0]) <= 1 && pcm_out[2] == 0 && abs((int)pcm_out[3] - (int)pcm_in[3]) <= 1,
          "PCM s16 <-> float round-trip");

    const float edge_f[3] = { (float)NAN, (float)INFINITY, -(float)INFINITY };
    int16_t edge_s16[3] = { 123, 123, 123 };
    k93_dsp_pcm_float_to_s16(edge_f, 3, edge_s16);
    CHECK(edge_s16[0] == 0 && edge_s16[1] == 32767 && edge_s16[2] == -32767,
          "PCM float->s16 maps NaN->0 and clamps +-Inf");
}

/* =========================================================================
 * 4. K93GLESFramebufferMath (RGB565, Odd-Width Packing, renderedContentRect)
 * ========================================================================= */

static void test_gles_framebuffer_math(void) {
    CHECK(k93_gles_bytes_per_pixel(K93_GLES_PIXFMT_RGBA8) == 4u, "RGBA8 bpp == 4");
    CHECK(k93_gles_bytes_per_pixel(K93_GLES_PIXFMT_BGRA8) == 4u, "BGRA8 bpp == 4");
    CHECK(k93_gles_bytes_per_pixel(K93_GLES_PIXFMT_RGB565) == 2u, "RGB565 bpp == 2");
    CHECK(k93_gles_bytes_per_pixel(99) == 0u && k93_gles_bytes_per_pixel(-1) == 0u,
          "invalid pixelFormat bpp == 0");

    CHECK(k93_gles_unpack_alignment(K93_GLES_PIXFMT_RGBA8) == 4, "RGBA8 unpack alignment == 4");
    CHECK(k93_gles_unpack_alignment(K93_GLES_PIXFMT_BGRA8) == 4, "BGRA8 unpack alignment == 4");
    CHECK(k93_gles_unpack_alignment(K93_GLES_PIXFMT_RGB565) == 2, "RGB565 unpack alignment == 2");
    CHECK(k93_gles_unpack_alignment(42) == 0, "invalid pixelFormat unpack alignment == 0");

    /* Fast path: tightly packed odd-width RGB565 performs zero copy & zero alloc */
    uint8_t *scratch = NULL;
    size_t scratch_cap = 0u;
    uint16_t tight13[13 * 5];
    for (size_t i = 0u; i < 13u * 5u; ++i) {
        tight13[i] = (uint16_t)(0x1000u + i);
    }
    const void *up_ptr = NULL;
    CHECK(k93_gles_pack_dirty_rows(tight13, 13u * 2u, 5u, 13u * 2u, &scratch, &scratch_cap, &up_ptr) == 0 &&
          up_ptr == tight13 && scratch == NULL && scratch_cap == 0u,
          "tight odd-width RGB565 fast path zero-alloc");
    CHECK(k93_gles_pack_dirty_rows(tight13, 13u * 2u, 5u, 0u, &scratch, &scratch_cap, &up_ptr) == 0 &&
          up_ptr == tight13 && scratch == NULL && scratch_cap == 0u,
          "stride==0 odd-width RGB565 fast path zero-alloc");

    /* Padded stride odd-width RGB565 (13x7 with stride=64 and 0xEE canary bytes) */
    uint8_t padded[7 * 64];
    memset(padded, 0xEE, sizeof(padded));
    for (size_t y = 0u; y < 7u; ++y) {
        for (size_t x = 0u; x < 26u; ++x) {
            padded[y * 64u + x] = (uint8_t)((y * 31u + x) & 0x7Fu);
        }
    }
    CHECK(k93_gles_pack_dirty_rows(padded, 26u, 7u, 64u, &scratch, &scratch_cap, &up_ptr) == 0 &&
          up_ptr == scratch && scratch != NULL && scratch_cap == 182u,
          "odd-width RGB565 row packing allocates exact 182B");

    int pack_exact = 1;
    const uint8_t *packed_u8 = (const uint8_t *)up_ptr;
    for (size_t y = 0u; y < 7u; ++y) {
        for (size_t x = 0u; x < 26u; ++x) {
            uint8_t expect = (uint8_t)((y * 31u + x) & 0x7Fu);
            if (packed_u8[y * 26u + x] != expect) {
                pack_exact = 0;
            }
        }
    }
    CHECK(pack_exact, "odd-width RGB565 packed bytes exact with zero canary/OOB bleed");

    /* Steady-state reuse: 100 smaller/equal dirty rects must perform zero realloc */
    uint8_t *saved_ptr = scratch;
    size_t saved_cap = scratch_cap;
    int zero_realloc = 1;
    for (int iter = 0; iter < 100; ++iter) {
        size_t w = (size_t)(1 + (iter % 13));
        size_t h = (size_t)(1 + (iter % 7));
        if (k93_gles_pack_dirty_rows(padded, w * 2u, h, 64u, &scratch, &scratch_cap, &up_ptr) != 0 ||
            scratch != saved_ptr || scratch_cap != saved_cap) {
            zero_realloc = 0;
            break;
        }
    }
    CHECK(zero_realloc, "100 steady-state dirty-rect packs reuse scratch buffer with zero realloc");

    /* Reject invalid stride & overflow cleanly without clobbering scratch */
    CHECK(k93_gles_pack_dirty_rows(padded, 26u, 7u, 24u, &scratch, &scratch_cap, &up_ptr) == -1,
          "pack rejects stride < row_bytes");
    CHECK(k93_gles_pack_dirty_rows(padded, 26u, SIZE_MAX, 64u, &scratch, &scratch_cap, &up_ptr) == -1,
          "pack rejects size_t overflow");
    CHECK(scratch == saved_ptr && scratch_cap == saved_cap,
          "rejected pack calls preserve scratch buffer");
    free(scratch);
    scratch = NULL;
    scratch_cap = 0u;

    /* renderedContentRect: 1440x900 (16:10) inside 1024x768 (4:3 landscape) */
    K93GLESRectD land = { 0.0, 0.0, 1024.0, 768.0 };
    K93GLESRectD r_land = k93_gles_rendered_content_rect(land, 1440, 900, 1, 1.0, 0.0, 0.0);
    CHECK(fabs(r_land.x - 0.0) < 1e-6 && fabs(r_land.y - 64.0) < 1e-6 &&
          fabs(r_land.width - 1024.0) < 1e-6 && fabs(r_land.height - 640.0) < 1e-6,
          "1440x900 in 1024x768 -> {0, 64, 1024, 640}");

    /* renderedContentRect: 1440x900 inside 768x1024 (portrait) */
    K93GLESRectD port = { 0.0, 0.0, 768.0, 1024.0 };
    K93GLESRectD r_port = k93_gles_rendered_content_rect(port, 1440, 900, 1, 1.0, 0.0, 0.0);
    CHECK(fabs(r_port.x - 0.0) < 1e-6 && fabs(r_port.y - 272.0) < 1e-6 &&
          fabs(r_port.width - 768.0) < 1e-6 && fabs(r_port.height - 480.0) < 1e-6,
          "1440x900 in 768x1024 -> {0, 272, 768, 480}");

    /* renderedContentRect: 768x1024 pillarboxed inside 1024x768 */
    K93GLESRectD r_pillar = k93_gles_rendered_content_rect(land, 768, 1024, 1, 1.0, 0.0, 0.0);
    CHECK(fabs(r_pillar.x - 224.0) < 1e-6 && fabs(r_pillar.y - 0.0) < 1e-6 &&
          fabs(r_pillar.width - 576.0) < 1e-6 && fabs(r_pillar.height - 768.0) < 1e-6,
          "768x1024 in 1024x768 -> {224, 0, 576, 768}");

    /* renderedContentRect: zoom=2.0 + pan=(0.25, -0.5) matches OpenGL NDC Y-flip */
    K93GLESRectD r_zp = k93_gles_rendered_content_rect(land, 1024, 768, 1, 2.0, 0.25, -0.5);
    CHECK(fabs(r_zp.x - (-384.0)) < 1e-6 && fabs(r_zp.y - (-192.0)) < 1e-6 &&
          fabs(r_zp.width - 2048.0) < 1e-6 && fabs(r_zp.height - 1536.0) < 1e-6,
          "zoom=2.0 pan=(0.25,-0.5) exact NDC-to-UIKit transform");

    /* fit_aspect=0 fills full bounds; non-zero origin preserved */
    K93GLESRectD off_bounds = { 10.0, 20.0, 1024.0, 768.0 };
    K93GLESRectD r_stretch = k93_gles_rendered_content_rect(off_bounds, 1440, 900, 0, 1.0, 0.0, 0.0);
    CHECK(fabs(r_stretch.x - 10.0) < 1e-6 && fabs(r_stretch.y - 20.0) < 1e-6 &&
          fabs(r_stretch.width - 1024.0) < 1e-6 && fabs(r_stretch.height - 768.0) < 1e-6,
          "fit_aspect=0 fills exact offset bounds");

    /* Invalid/empty bounds return zero rect */
    K93GLESRectD empty_b = { 0.0, 0.0, 0.0, 768.0 };
    K93GLESRectD r_empty = k93_gles_rendered_content_rect(empty_b, 1440, 900, 1, 1.0, 0.0, 0.0);
    CHECK(r_empty.width == 0.0 && r_empty.height == 0.0, "empty bounds returns zero rect");
}

int main(void) {
    test_terminal_core();
    test_h264_parser_ts_rtp();
    test_dsp();
    test_gles_framebuffer_math();
    printf("test_media_dsp_term: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
