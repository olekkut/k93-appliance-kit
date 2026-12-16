/*
 * K93H264Parser.c
 * K93ApplianceKit - Pure C99 H.264 Annex-B / AVCC parser & converter,
 * 188-byte MPEG-TS muxer (PAT/PMT/PES/CRC32), and RFC 6184 RTP packetizer.
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "video/K93H264Parser.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Annex-B & AVCC Iterators and Converters
 * ========================================================================= */

void k93_h264_annexb_iter_init(K93H264AnnexBIter *it,
                               const uint8_t *buf,
                               size_t len) {
    if (!it) {
        return;
    }
    it->buf = buf;
    it->len = buf ? len : 0u;
    it->pos = 0u;
}

static int k93_find_next_start_code(const uint8_t *buf,
                                    size_t len,
                                    size_t from,
                                    size_t *sc_pos,
                                    size_t *sc_len) {
    size_t i = from;
    while (i + 3u <= len) {
        if (buf[i] == 0x00u && buf[i + 1u] == 0x00u) {
            if (buf[i + 2u] == 0x01u) {
                *sc_pos = i;
                *sc_len = 3u;
                return 1;
            }
            if (i + 4u <= len && buf[i + 2u] == 0x00u && buf[i + 3u] == 0x01u) {
                *sc_pos = i;
                *sc_len = 4u;
                return 1;
            }
        }
        ++i;
    }
    return 0;
}

int k93_h264_annexb_next(K93H264AnnexBIter *it, K93H264NALUnit *out_nal) {
    size_t sc_pos = 0;
    size_t sc_len = 0;
    size_t nal_start;
    size_t next_sc_pos = 0;
    size_t next_sc_len = 0;
    size_t nal_end;

    if (!it || !it->buf || !out_nal || it->pos >= it->len) {
        return 0;
    }

    while (k93_find_next_start_code(it->buf, it->len, it->pos, &sc_pos, &sc_len)) {
        nal_start = sc_pos + sc_len;
        if (nal_start >= it->len) {
            it->pos = it->len;
            return 0;
        }

        int has_next_sc = k93_find_next_start_code(it->buf, it->len, nal_start,
                                                   &next_sc_pos, &next_sc_len);
        if (has_next_sc) {
            nal_end = next_sc_pos;
            it->pos = next_sc_pos;
            /* Strip trailing zero_byte padding preceding the next start code (Annex B.1.2) */
            while (nal_end > nal_start && it->buf[nal_end - 1u] == 0x00u) {
                nal_end--;
            }
        } else {
            nal_end = it->len;
            it->pos = it->len;
        }

        if (nal_end > nal_start) {
            uint8_t header = it->buf[nal_start];
            out_nal->data = it->buf + nal_start;
            out_nal->size = nal_end - nal_start;
            out_nal->nal_type = (uint8_t)(header & 0x1Fu);
            out_nal->nal_ref_idc = (uint8_t)((header >> 5) & 0x03u);
            out_nal->start_code_len = sc_len;
            return 1;
        }
    }

    it->pos = it->len;
    return 0;
}

void k93_h264_avcc_iter_init(K93H264AVCCIter *it,
                             const uint8_t *buf,
                             size_t len) {
    if (!it) {
        return;
    }
    it->buf = buf;
    it->len = buf ? len : 0u;
    it->pos = 0u;
}

int k93_h264_avcc_next(K93H264AVCCIter *it, K93H264NALUnit *out_nal) {
    uint32_t nal_len;
    uint8_t header;

    if (!it || !it->buf || !out_nal) {
        return 0;
    }
    if (it->len < it->pos || it->len - it->pos < 4u) {
        it->pos = it->len;
        return 0;
    }

    nal_len = ((uint32_t)it->buf[it->pos]     << 24) |
              ((uint32_t)it->buf[it->pos + 1] << 16) |
              ((uint32_t)it->buf[it->pos + 2] << 8)  |
              ((uint32_t)it->buf[it->pos + 3]);

    if (nal_len == 0u || (size_t)nal_len > it->len - it->pos - 4u) {
        it->pos = it->len;
        return 0;
    }

    it->pos += 4u;
    header = it->buf[it->pos];
    out_nal->data = it->buf + it->pos;
    out_nal->size = (size_t)nal_len;
    out_nal->nal_type = (uint8_t)(header & 0x1Fu);
    out_nal->nal_ref_idc = (uint8_t)((header >> 5) & 0x03u);
    out_nal->start_code_len = 4u;
    it->pos += (size_t)nal_len;
    return 1;
}

int k93_h264_annexb_to_avcc(const uint8_t *annexb,
                            size_t annexb_len,
                            uint8_t *out,
                            size_t out_cap,
                            size_t *out_len) {
    K93H264AnnexBIter it;
    K93H264NALUnit nal;
    size_t total = 0u;
    int found = 0;

    if (!annexb || annexb_len == 0u || !out_len) {
        return -1;
    }

    k93_h264_annexb_iter_init(&it, annexb, annexb_len);
    while (k93_h264_annexb_next(&it, &nal)) {
        found = 1;
        if (nal.size == 0u || nal.size > (size_t)UINT32_MAX) {
            return -2;
        }
        if (SIZE_MAX - total < 4u || SIZE_MAX - (total + 4u) < nal.size) {
            return -2;
        }
        if (out != NULL) {
            if (total + 4u + nal.size > out_cap) {
                return -3;
            }
            out[total]      = (uint8_t)((nal.size >> 24) & 0xFFu);
            out[total + 1u] = (uint8_t)((nal.size >> 16) & 0xFFu);
            out[total + 2u] = (uint8_t)((nal.size >> 8)  & 0xFFu);
            out[total + 3u] = (uint8_t)(nal.size         & 0xFFu);
            memcpy(out + total + 4u, nal.data, nal.size);
        }
        total += 4u + nal.size;
    }

    if (!found) {
        *out_len = 0u;
        return -4;
    }

    *out_len = total;
    return 0;
}

int k93_h264_avcc_to_annexb(const uint8_t *avcc,
                            size_t avcc_len,
                            uint8_t *out,
                            size_t out_cap,
                            size_t *out_len) {
    size_t pos = 0u;
    size_t total = 0u;
    int found = 0;

    if (!avcc || avcc_len == 0u || !out_len) {
        return -1;
    }

    while (pos < avcc_len) {
        uint32_t nal_len;
        if (avcc_len - pos < 4u) {
            return -2;
        }
        nal_len = ((uint32_t)avcc[pos]      << 24) |
                  ((uint32_t)avcc[pos + 1u] << 16) |
                  ((uint32_t)avcc[pos + 2u] << 8)  |
                  ((uint32_t)avcc[pos + 3u]);
        pos += 4u;

        if (nal_len == 0u || (size_t)nal_len > avcc_len - pos) {
            return -2;
        }
        if (SIZE_MAX - total < 4u || SIZE_MAX - (total + 4u) < (size_t)nal_len) {
            return -2;
        }

        if (out != NULL) {
            if (total + 4u + (size_t)nal_len > out_cap) {
                return -3;
            }
            out[total]      = 0x00u;
            out[total + 1u] = 0x00u;
            out[total + 2u] = 0x00u;
            out[total + 3u] = 0x01u;
            memcpy(out + total + 4u, avcc + pos, (size_t)nal_len);
        }

        total += 4u + (size_t)nal_len;
        pos += (size_t)nal_len;
        found = 1;
    }

    if (!found) {
        *out_len = 0u;
        return -4;
    }

    *out_len = total;
    return 0;
}

int k93_h264_extract_sps_pps_annexb(const uint8_t *annexb,
                                    size_t annexb_len,
                                    const uint8_t **out_sps,
                                    size_t *out_sps_len,
                                    const uint8_t **out_pps,
                                    size_t *out_pps_len) {
    K93H264AnnexBIter it;
    K93H264NALUnit nal;
    int got_sps = 0;
    int got_pps = 0;

    if (out_sps) *out_sps = NULL;
    if (out_sps_len) *out_sps_len = 0u;
    if (out_pps) *out_pps = NULL;
    if (out_pps_len) *out_pps_len = 0u;

    if (!annexb || annexb_len == 0u) {
        return 0;
    }

    k93_h264_annexb_iter_init(&it, annexb, annexb_len);
    while (k93_h264_annexb_next(&it, &nal)) {
        if (!got_sps && nal.nal_type == K93_H264_NAL_SPS) {
            if (out_sps) *out_sps = nal.data;
            if (out_sps_len) *out_sps_len = nal.size;
            got_sps = 1;
        } else if (!got_pps && nal.nal_type == K93_H264_NAL_PPS) {
            if (out_pps) *out_pps = nal.data;
            if (out_pps_len) *out_pps_len = nal.size;
            got_pps = 1;
        }
        if (got_sps && got_pps) {
            break;
        }
    }

    return (got_sps && got_pps) ? 1 : 0;
}

int k93_h264_extract_sps_pps_avcc(const uint8_t *avcc,
                                  size_t avcc_len,
                                  const uint8_t **out_sps,
                                  size_t *out_sps_len,
                                  const uint8_t **out_pps,
                                  size_t *out_pps_len) {
    K93H264AVCCIter it;
    K93H264NALUnit nal;
    int got_sps = 0;
    int got_pps = 0;

    if (out_sps) *out_sps = NULL;
    if (out_sps_len) *out_sps_len = 0u;
    if (out_pps) *out_pps = NULL;
    if (out_pps_len) *out_pps_len = 0u;

    if (!avcc || avcc_len == 0u) {
        return 0;
    }

    k93_h264_avcc_iter_init(&it, avcc, avcc_len);
    while (k93_h264_avcc_next(&it, &nal)) {
        if (!got_sps && nal.nal_type == K93_H264_NAL_SPS) {
            if (out_sps) *out_sps = nal.data;
            if (out_sps_len) *out_sps_len = nal.size;
            got_sps = 1;
        } else if (!got_pps && nal.nal_type == K93_H264_NAL_PPS) {
            if (out_pps) *out_pps = nal.data;
            if (out_pps_len) *out_pps_len = nal.size;
            got_pps = 1;
        }
        if (got_sps && got_pps) {
            break;
        }
    }

    return (got_sps && got_pps) ? 1 : 0;
}

/* =========================================================================
 * 188-byte MPEG-TS Muxer (ISO/IEC 13818-1)
 * ========================================================================= */

void k93_ts_muxer_init(K93TSMuxer *mux) {
    if (!mux) {
        return;
    }
    memset(mux, 0, sizeof(*mux));
    mux->pmt_pid = K93_TS_PID_PMT;
    mux->video_pid = K93_TS_PID_H264;
}

uint32_t k93_ts_crc32_mpeg2(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int b;

    if (!data) {
        return crc;
    }
    for (i = 0u; i < len; ++i) {
        uint32_t byte = (uint32_t)data[i];
        for (b = 7; b >= 0; --b) {
            uint32_t bit = ((crc >> 31) ^ ((byte >> b) & 1u)) & 1u;
            crc = (crc << 1) ^ (bit ? 0x04C11DB7u : 0u);
        }
    }
    return crc;
}

int k93_ts_write_pat(K93TSMuxer *mux, K93TSWriteFn write_fn, void *ctx) {
    uint8_t pkt[K93_TS_PACKET_SIZE];
    uint32_t crc;
    size_t pos = 0u;
    size_t table_start;

    if (!mux || !write_fn) {
        return -1;
    }

    memset(pkt, 0xFF, sizeof(pkt));
    pkt[pos++] = K93_TS_SYNC_BYTE;
    pkt[pos++] = 0x40u; /* PUSI=1, PID hi=0 */
    pkt[pos++] = 0x00u; /* PID lo=0 */
    pkt[pos++] = (uint8_t)(0x10u | (mux->pat_cc & 0x0Fu));
    mux->pat_cc = (uint8_t)((mux->pat_cc + 1u) & 0x0Fu);

    pkt[pos++] = 0x00u; /* Pointer field */
    table_start = pos;

    pkt[pos++] = 0x00u; /* table_id = PAT */
    pkt[pos++] = 0xB0u; /* section_syntax_indicator=1, reserved */
    pkt[pos++] = 0x0Du; /* section_length = 13 (5 header + 4 prog + 4 CRC) */
    pkt[pos++] = 0x00u; /* transport_stream_id hi */
    pkt[pos++] = 0x01u; /* transport_stream_id lo */
    pkt[pos++] = 0xC1u; /* reserved=11, version=0, current_next=1 */
    pkt[pos++] = 0x00u; /* section_number */
    pkt[pos++] = 0x00u; /* last_section_number */

    /* Program 1 -> PMT PID */
    pkt[pos++] = 0x00u;
    pkt[pos++] = 0x01u;
    pkt[pos++] = (uint8_t)(0xE0u | ((mux->pmt_pid >> 8) & 0x1Fu));
    pkt[pos++] = (uint8_t)(mux->pmt_pid & 0xFFu);

    crc = k93_ts_crc32_mpeg2(pkt + table_start, pos - table_start);
    pkt[pos++] = (uint8_t)((crc >> 24) & 0xFFu);
    pkt[pos++] = (uint8_t)((crc >> 16) & 0xFFu);
    pkt[pos++] = (uint8_t)((crc >> 8)  & 0xFFu);
    pkt[pos++] = (uint8_t)(crc         & 0xFFu);

    write_fn(pkt, ctx);
    mux->packets_written++;
    return 1;
}

int k93_ts_write_pmt(K93TSMuxer *mux, K93TSWriteFn write_fn, void *ctx) {
    uint8_t pkt[K93_TS_PACKET_SIZE];
    uint32_t crc;
    size_t pos = 0u;
    size_t table_start;

    if (!mux || !write_fn) {
        return -1;
    }

    memset(pkt, 0xFF, sizeof(pkt));
    pkt[pos++] = K93_TS_SYNC_BYTE;
    pkt[pos++] = (uint8_t)(0x40u | ((mux->pmt_pid >> 8) & 0x1Fu));
    pkt[pos++] = (uint8_t)(mux->pmt_pid & 0xFFu);
    pkt[pos++] = (uint8_t)(0x10u | (mux->pmt_cc & 0x0Fu));
    mux->pmt_cc = (uint8_t)((mux->pmt_cc + 1u) & 0x0Fu);

    pkt[pos++] = 0x00u; /* Pointer field */
    table_start = pos;

    pkt[pos++] = 0x02u; /* table_id = PMT */
    pkt[pos++] = 0xB0u; /* section_syntax_indicator=1 */
    pkt[pos++] = 0x12u; /* section_length = 18 (9 header + 5 stream + 4 CRC) */
    pkt[pos++] = 0x00u; /* program_number hi */
    pkt[pos++] = 0x01u; /* program_number lo */
    pkt[pos++] = 0xC1u; /* version=0, current_next=1 */
    pkt[pos++] = 0x00u; /* section_number */
    pkt[pos++] = 0x00u; /* last_section_number */

    /* PCR PID = video_pid */
    pkt[pos++] = (uint8_t)(0xE0u | ((mux->video_pid >> 8) & 0x1Fu));
    pkt[pos++] = (uint8_t)(mux->video_pid & 0xFFu);
    pkt[pos++] = 0xF0u; /* program_info_length hi */
    pkt[pos++] = 0x00u; /* program_info_length lo */

    /* Elementary stream: H.264 (0x1B) */
    pkt[pos++] = K93_TS_STREAM_H264;
    pkt[pos++] = (uint8_t)(0xE0u | ((mux->video_pid >> 8) & 0x1Fu));
    pkt[pos++] = (uint8_t)(mux->video_pid & 0xFFu);
    pkt[pos++] = 0xF0u; /* ES_info_length hi */
    pkt[pos++] = 0x00u; /* ES_info_length lo */

    crc = k93_ts_crc32_mpeg2(pkt + table_start, pos - table_start);
    pkt[pos++] = (uint8_t)((crc >> 24) & 0xFFu);
    pkt[pos++] = (uint8_t)((crc >> 16) & 0xFFu);
    pkt[pos++] = (uint8_t)((crc >> 8)  & 0xFFu);
    pkt[pos++] = (uint8_t)(crc         & 0xFFu);

    write_fn(pkt, ctx);
    mux->packets_written++;
    return 1;
}

static void k93_encode_pes_ts(uint8_t out[5], uint8_t prefix, uint64_t ts90k) {
    uint64_t t = ts90k & ((UINT64_C(1) << 33) - 1u);
    out[0] = (uint8_t)(((prefix & 0x0Fu) << 4) | (((t >> 30) & 0x07u) << 1) | 1u);
    out[1] = (uint8_t)((t >> 22) & 0xFFu);
    out[2] = (uint8_t)((((t >> 15) & 0x7Fu) << 1) | 1u);
    out[3] = (uint8_t)((t >> 7)  & 0xFFu);
    out[4] = (uint8_t)(((t & 0x7Fu) << 1) | 1u);
}

static void k93_encode_pcr(uint8_t out[6], uint64_t pcr_base) {
    uint64_t b = pcr_base & ((UINT64_C(1) << 33) - 1u);
    out[0] = (uint8_t)((b >> 25) & 0xFFu);
    out[1] = (uint8_t)((b >> 17) & 0xFFu);
    out[2] = (uint8_t)((b >> 9)  & 0xFFu);
    out[3] = (uint8_t)((b >> 1)  & 0xFFu);
    out[4] = (uint8_t)(((b & 1u) << 7) | 0x7Eu);
    out[5] = 0x00u; /* PCR extension = 0 */
}

int k93_ts_write_h264_frame(K93TSMuxer *mux,
                            const uint8_t *annexb_data,
                            size_t annexb_len,
                            uint64_t pts_90khz,
                            uint64_t dts_90khz,
                            int is_keyframe,
                            K93TSWriteFn write_fn,
                            void *ctx) {
    uint8_t pes_hdr[19];
    size_t pes_hdr_len = 0u;
    size_t total_stream_bytes;
    size_t stream_offset = 0u;
    int packets_emitted = 0;
    int first_packet = 1;
    int has_dts;

    if (!mux || !annexb_data || annexb_len == 0u || !write_fn) {
        return -1;
    }

    if (is_keyframe) {
        if (k93_ts_write_pat(mux, write_fn, ctx) < 0) return -1;
        if (k93_ts_write_pmt(mux, write_fn, ctx) < 0) return -1;
        packets_emitted += 2;
    }

    has_dts = (dts_90khz != pts_90khz) ? 1 : 0;

    pes_hdr[0] = 0x00u;
    pes_hdr[1] = 0x00u;
    pes_hdr[2] = 0x01u;
    pes_hdr[3] = 0xE0u; /* Video stream 0 */
    pes_hdr[4] = 0x00u; /* PES packet length = 0 (unbounded video) */
    pes_hdr[5] = 0x00u;
    pes_hdr[6] = 0x80u; /* Marker bits 10 */

    if (has_dts) {
        pes_hdr[7] = 0xC0u; /* PTS + DTS */
        pes_hdr[8] = 10u;
        k93_encode_pes_ts(pes_hdr + 9,  0x03u, pts_90khz);
        k93_encode_pes_ts(pes_hdr + 14, 0x01u, dts_90khz);
        pes_hdr_len = 19u;
    } else {
        pes_hdr[7] = 0x80u; /* PTS only */
        pes_hdr[8] = 5u;
        k93_encode_pes_ts(pes_hdr + 9,  0x02u, pts_90khz);
        pes_hdr_len = 14u;
    }

    if (SIZE_MAX - pes_hdr_len < annexb_len) {
        return -2;
    }
    total_stream_bytes = pes_hdr_len + annexb_len;

    while (stream_offset < total_stream_bytes) {
        uint8_t pkt[K93_TS_PACKET_SIZE];
        size_t pos = 0u;
        size_t remaining = total_stream_bytes - stream_offset;
        int want_pcr = (first_packet && is_keyframe) ? 1 : 0;
        size_t min_adapt = want_pcr ? 8u : 0u; /* len(1) + flags(1) + PCR(6) */
        size_t max_payload = (K93_TS_PACKET_SIZE - 4u) - min_adapt;
        size_t payload_len;
        size_t adapt_total;

        if (remaining >= max_payload) {
            payload_len = max_payload;
            adapt_total = min_adapt;
        } else {
            payload_len = remaining;
            adapt_total = (K93_TS_PACKET_SIZE - 4u) - payload_len;
        }

        pkt[pos++] = K93_TS_SYNC_BYTE;
        pkt[pos++] = (uint8_t)((first_packet ? 0x40u : 0x00u) |
                               ((mux->video_pid >> 8) & 0x1Fu));
        pkt[pos++] = (uint8_t)(mux->video_pid & 0xFFu);
        pkt[pos++] = (uint8_t)((adapt_total > 0u ? 0x30u : 0x10u) |
                               (mux->video_cc & 0x0Fu));
        mux->video_cc = (uint8_t)((mux->video_cc + 1u) & 0x0Fu);

        if (adapt_total > 0u) {
            if (adapt_total == 1u) {
                pkt[pos++] = 0x00u; /* adaptation_field_length = 0 */
            } else {
                size_t af_len = adapt_total - 1u;
                size_t af_end = pos + 1u + af_len;
                pkt[pos++] = (uint8_t)af_len;
                if (want_pcr) {
                    pkt[pos++] = 0x50u; /* random_access_indicator + PCR_flag */
                    k93_encode_pcr(pkt + pos, dts_90khz);
                    pos += 6u;
                } else {
                    pkt[pos++] = 0x00u;
                }
                while (pos < af_end) {
                    pkt[pos++] = 0xFFu;
                }
            }
        }

        /* Copy payload spanning [pes_hdr | annexb_data] */
        {
            size_t to_copy = payload_len;
            while (to_copy > 0u) {
                if (stream_offset < pes_hdr_len) {
                    size_t hdr_avail = pes_hdr_len - stream_offset;
                    size_t n = to_copy < hdr_avail ? to_copy : hdr_avail;
                    memcpy(pkt + pos, pes_hdr + stream_offset, n);
                    pos += n;
                    stream_offset += n;
                    to_copy -= n;
                } else {
                    size_t data_off = stream_offset - pes_hdr_len;
                    memcpy(pkt + pos, annexb_data + data_off, to_copy);
                    pos += to_copy;
                    stream_offset += to_copy;
                    to_copy = 0u;
                }
            }
        }

        write_fn(pkt, ctx);
        mux->packets_written++;
        packets_emitted++;
        first_packet = 0;
    }

    return packets_emitted;
}

/* =========================================================================
 * RFC 6184 H.264 RTP Packetizer
 * ========================================================================= */

void k93_rtp_init(K93RTPPacketizer *pkt,
                  uint32_t ssrc,
                  uint8_t payload_type,
                  size_t mtu) {
    if (!pkt) {
        return;
    }
    pkt->ssrc = ssrc;
    pkt->seq = 0u;
    pkt->payload_type = (uint8_t)(payload_type & 0x7Fu);
    if (mtu == 0u) {
        pkt->mtu = K93_RTP_DEFAULT_MTU;
    } else if (mtu < K93_RTP_MIN_MTU) {
        pkt->mtu = K93_RTP_MIN_MTU;
    } else {
        pkt->mtu = mtu;
    }
}

static void k93_rtp_write_header(K93RTPPacketizer *pkt,
                                 uint8_t out[K93_RTP_HEADER_SIZE],
                                 int marker,
                                 uint32_t timestamp_90khz) {
    uint16_t seq = pkt->seq++;
    out[0] = 0x80u; /* V=2, P=0, X=0, CC=0 */
    out[1] = (uint8_t)((marker ? 0x80u : 0x00u) | (pkt->payload_type & 0x7Fu));
    out[2] = (uint8_t)((seq >> 8) & 0xFFu);
    out[3] = (uint8_t)(seq & 0xFFu);
    out[4] = (uint8_t)((timestamp_90khz >> 24) & 0xFFu);
    out[5] = (uint8_t)((timestamp_90khz >> 16) & 0xFFu);
    out[6] = (uint8_t)((timestamp_90khz >> 8)  & 0xFFu);
    out[7] = (uint8_t)(timestamp_90khz         & 0xFFu);
    out[8] = (uint8_t)((pkt->ssrc >> 24) & 0xFFu);
    out[9] = (uint8_t)((pkt->ssrc >> 16) & 0xFFu);
    out[10] = (uint8_t)((pkt->ssrc >> 8) & 0xFFu);
    out[11] = (uint8_t)(pkt->ssrc        & 0xFFu);
}

int k93_rtp_packetize_nal(K93RTPPacketizer *pkt,
                          const uint8_t *nal,
                          size_t nal_len,
                          uint32_t timestamp_90khz,
                          int is_last_nal_of_frame,
                          K93RTPPacketFn emit_fn,
                          void *ctx) {
    uint8_t stack_buf[2048];
    uint8_t *buf = stack_buf;
    int heap_buf = 0;
    size_t mtu;
    int emitted = 0;

    if (!pkt || !nal || nal_len == 0u || !emit_fn) {
        return -1;
    }

    mtu = pkt->mtu >= K93_RTP_MIN_MTU ? pkt->mtu : K93_RTP_DEFAULT_MTU;
    if (mtu > sizeof(stack_buf)) {
        buf = (uint8_t *)malloc(mtu);
        if (!buf) {
            return -2;
        }
        heap_buf = 1;
    }

    if (nal_len <= mtu - K93_RTP_HEADER_SIZE) {
        /* Single NAL Unit Packet (RFC 6184 Section 5.6) */
        k93_rtp_write_header(pkt, buf, is_last_nal_of_frame ? 1 : 0, timestamp_90khz);
        memcpy(buf + K93_RTP_HEADER_SIZE, nal, nal_len);
        emit_fn(buf, K93_RTP_HEADER_SIZE + nal_len, ctx);
        emitted = 1;
    } else {
        /* Fragmentation Unit FU-A (RFC 6184 Section 5.8) */
        uint8_t nal_hdr = nal[0];
        uint8_t fu_indicator = (uint8_t)((nal_hdr & 0xE0u) | K93_RTP_FU_A_TYPE);
        uint8_t nal_type = (uint8_t)(nal_hdr & 0x1Fu);
        size_t max_frag = mtu - K93_RTP_HEADER_SIZE - 2u;
        size_t offset = 1u; /* Skip original NAL header byte */

        while (offset < nal_len) {
            size_t rem = nal_len - offset;
            size_t chunk = rem > max_frag ? max_frag : rem;
            int is_first = (offset == 1u) ? 1 : 0;
            int is_last = (offset + chunk == nal_len) ? 1 : 0;
            uint8_t fu_header = (uint8_t)((is_first ? 0x80u : 0x00u) |
                                          (is_last  ? 0x40u : 0x00u) |
                                          nal_type);
            int marker = (is_last && is_last_nal_of_frame) ? 1 : 0;

            k93_rtp_write_header(pkt, buf, marker, timestamp_90khz);
            buf[K93_RTP_HEADER_SIZE]      = fu_indicator;
            buf[K93_RTP_HEADER_SIZE + 1u] = fu_header;
            memcpy(buf + K93_RTP_HEADER_SIZE + 2u, nal + offset, chunk);

            emit_fn(buf, K93_RTP_HEADER_SIZE + 2u + chunk, ctx);
            offset += chunk;
            emitted++;
        }
    }

    if (heap_buf) {
        free(buf);
    }
    return emitted;
}

int k93_rtp_packetize_annexb(K93RTPPacketizer *pkt,
                             const uint8_t *annexb,
                             size_t annexb_len,
                             uint32_t timestamp_90khz,
                             K93RTPPacketFn emit_fn,
                             void *ctx) {
    K93H264AnnexBIter it;
    K93H264NALUnit curr;
    K93H264NALUnit next;
    int has_curr;
    int total_emitted = 0;

    if (!pkt || !annexb || annexb_len == 0u || !emit_fn) {
        return -1;
    }

    k93_h264_annexb_iter_init(&it, annexb, annexb_len);
    has_curr = k93_h264_annexb_next(&it, &curr);
    if (!has_curr) {
        return 0;
    }

    while (has_curr) {
        int has_next = k93_h264_annexb_next(&it, &next);
        int is_last = has_next ? 0 : 1;
        int n = k93_rtp_packetize_nal(pkt,
                                      curr.data,
                                      curr.size,
                                      timestamp_90khz,
                                      is_last,
                                      emit_fn,
                                      ctx);
        if (n < 0) {
            return n;
        }
        total_emitted += n;
        curr = next;
        has_curr = has_next;
    }

    return total_emitted;
}
