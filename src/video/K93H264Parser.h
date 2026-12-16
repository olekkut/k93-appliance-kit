/*
 * K93H264Parser.h
 * K93ApplianceKit - Pure C99 H.264 Annex-B / AVCC parser & converter,
 * 188-byte MPEG-TS muxer (PAT/PMT/PES/CRC32), and RFC 6184 RTP packetizer.
 */

#ifndef K93_H264_PARSER_H
#define K93_H264_PARSER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* H.264 NAL unit types (ISO/IEC 14496-10 Table 7-1) */
typedef enum K93H264NALType {
    K93_H264_NAL_UNSPECIFIED = 0,
    K93_H264_NAL_NON_IDR     = 1,
    K93_H264_NAL_DPA         = 2,
    K93_H264_NAL_DPB         = 3,
    K93_H264_NAL_DPC         = 4,
    K93_H264_NAL_IDR         = 5,
    K93_H264_NAL_SEI         = 6,
    K93_H264_NAL_SPS         = 7,
    K93_H264_NAL_PPS         = 8,
    K93_H264_NAL_AUD         = 9,
    K93_H264_NAL_END_SEQ     = 10,
    K93_H264_NAL_END_STREAM  = 11,
    K93_H264_NAL_FILLER      = 12
} K93H264NALType;

typedef struct K93H264NALUnit {
    const uint8_t *data;           /* Points to NAL header byte (after start code) */
    size_t         size;           /* NAL payload length including header byte */
    uint8_t        nal_type;       /* header & 0x1F */
    uint8_t        nal_ref_idc;    /* (header >> 5) & 0x03 */
    size_t         start_code_len; /* 3 or 4 for Annex-B, 4 for AVCC */
} K93H264NALUnit;

typedef struct K93H264AnnexBIter {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
} K93H264AnnexBIter;

typedef struct K93H264AVCCIter {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
} K93H264AVCCIter;

/* Inline NAL classifiers */
static inline uint8_t k93_h264_nal_type(uint8_t nal_header) {
    return (uint8_t)(nal_header & 0x1Fu);
}

static inline int k93_h264_is_sps(uint8_t nal_type) {
    return nal_type == K93_H264_NAL_SPS;
}

static inline int k93_h264_is_pps(uint8_t nal_type) {
    return nal_type == K93_H264_NAL_PPS;
}

static inline int k93_h264_is_idr(uint8_t nal_type) {
    return nal_type == K93_H264_NAL_IDR;
}

static inline int k93_h264_is_non_idr(uint8_t nal_type) {
    return nal_type == K93_H264_NAL_NON_IDR;
}

static inline int k93_h264_is_vcl(uint8_t nal_type) {
    return nal_type >= K93_H264_NAL_NON_IDR && nal_type <= K93_H264_NAL_IDR;
}

/* Zero-copy Annex-B (0x000001 / 0x00000001) NAL iterator */
void k93_h264_annexb_iter_init(K93H264AnnexBIter *it,
                               const uint8_t *buf,
                               size_t len);
int  k93_h264_annexb_next(K93H264AnnexBIter *it, K93H264NALUnit *out_nal);

/* Zero-copy 4-byte length-prefixed AVCC NAL iterator */
void k93_h264_avcc_iter_init(K93H264AVCCIter *it,
                             const uint8_t *buf,
                             size_t len);
int  k93_h264_avcc_next(K93H264AVCCIter *it, K93H264NALUnit *out_nal);

/*
 * Format conversion.
 * Returns 0 on success, negative error code on malformed input or small buffer.
 * If out == NULL, writes required byte length into *out_len and returns 0.
 */
int k93_h264_annexb_to_avcc(const uint8_t *annexb,
                            size_t annexb_len,
                            uint8_t *out,
                            size_t out_cap,
                            size_t *out_len);

int k93_h264_avcc_to_annexb(const uint8_t *avcc,
                            size_t avcc_len,
                            uint8_t *out,
                            size_t out_cap,
                            size_t *out_len);

/* Extract first SPS and/or PPS NAL unit (without start code / length prefix) */
int k93_h264_extract_sps_pps_annexb(const uint8_t *annexb,
                                    size_t annexb_len,
                                    const uint8_t **out_sps,
                                    size_t *out_sps_len,
                                    const uint8_t **out_pps,
                                    size_t *out_pps_len);

int k93_h264_extract_sps_pps_avcc(const uint8_t *avcc,
                                  size_t avcc_len,
                                  const uint8_t **out_sps,
                                  size_t *out_sps_len,
                                  const uint8_t **out_pps,
                                  size_t *out_pps_len);

/* =========================================================================
 * 188-byte MPEG-TS Muxer (PAT, PMT, PES with PTS/DTS + Annex-B H.264)
 * ========================================================================= */

#define K93_TS_PACKET_SIZE 188u
#define K93_TS_SYNC_BYTE   0x47u
#define K93_TS_PID_PAT     0x0000u
#define K93_TS_PID_PMT     0x1000u
#define K93_TS_PID_H264    0x0100u
#define K93_TS_STREAM_H264 0x1Bu

typedef void (*K93TSWriteFn)(const uint8_t packet[K93_TS_PACKET_SIZE], void *ctx);

typedef struct K93TSMuxer {
    uint8_t  pat_cc;
    uint8_t  pmt_cc;
    uint8_t  video_cc;
    uint16_t pmt_pid;
    uint16_t video_pid;
    uint32_t packets_written;
} K93TSMuxer;

void     k93_ts_muxer_init(K93TSMuxer *mux);
uint32_t k93_ts_crc32_mpeg2(const uint8_t *data, size_t len);
int      k93_ts_write_pat(K93TSMuxer *mux, K93TSWriteFn write_fn, void *ctx);
int      k93_ts_write_pmt(K93TSMuxer *mux, K93TSWriteFn write_fn, void *ctx);

/*
 * Muxes one Annex-B H.264 access unit into 188-byte MPEG-TS packets.
 * Automatically emits PAT + PMT before keyframes.
 * Returns number of 188-byte TS packets emitted, or negative on error.
 */
int k93_ts_write_h264_frame(K93TSMuxer *mux,
                            const uint8_t *annexb_data,
                            size_t annexb_len,
                            uint64_t pts_90khz,
                            uint64_t dts_90khz,
                            int is_keyframe,
                            K93TSWriteFn write_fn,
                            void *ctx);

/* =========================================================================
 * RFC 6184 H.264 RTP Packetizer (Single NAL + FU-A fragmentation)
 * ========================================================================= */

#define K93_RTP_HEADER_SIZE   12u
#define K93_RTP_DEFAULT_MTU   1400u
#define K93_RTP_MIN_MTU       64u
#define K93_RTP_FU_A_TYPE     28u

typedef void (*K93RTPPacketFn)(const uint8_t *rtp_packet, size_t len, void *ctx);

typedef struct K93RTPPacketizer {
    uint32_t ssrc;
    uint16_t seq;
    uint8_t  payload_type;
    size_t   mtu;
} K93RTPPacketizer;

void k93_rtp_init(K93RTPPacketizer *pkt,
                  uint32_t ssrc,
                  uint8_t payload_type,
                  size_t mtu);

/*
 * Packetizes a single raw NAL unit (no start code) into 1 Single-NAL RTP packet
 * or N FU-A fragmented RTP packets, each <= pkt->mtu bytes.
 * Returns number of RTP packets emitted, or negative on error.
 */
int k93_rtp_packetize_nal(K93RTPPacketizer *pkt,
                          const uint8_t *nal,
                          size_t nal_len,
                          uint32_t timestamp_90khz,
                          int is_last_nal_of_frame,
                          K93RTPPacketFn emit_fn,
                          void *ctx);

/* Packetizes an entire Annex-B access unit (all NALs in frame). */
int k93_rtp_packetize_annexb(K93RTPPacketizer *pkt,
                             const uint8_t *annexb,
                             size_t annexb_len,
                             uint32_t timestamp_90khz,
                             K93RTPPacketFn emit_fn,
                             void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* K93_H264_PARSER_H */
