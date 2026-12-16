#ifndef K93_WEBSOCKET_H
#define K93_WEBSOCKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net/K93TLSStream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define K93_WS_DEFAULT_MAX_PAYLOAD (4u * 1024u * 1024u)

typedef enum {
    K93_WS_OP_CONT   = 0x0,
    K93_WS_OP_TEXT   = 0x1,
    K93_WS_OP_BINARY = 0x2,
    K93_WS_OP_CLOSE  = 0x8,
    K93_WS_OP_PING   = 0x9,
    K93_WS_OP_PONG   = 0xA
} K93WSOpcode;

typedef enum {
    K93_WS_OK                = 0,
    K93_WS_ERR_INVALID_ARG   = -1,
    K93_WS_ERR_OOM           = -2,
    K93_WS_ERR_IO            = -3,
    K93_WS_ERR_HANDSHAKE     = -4,
    K93_WS_ERR_PROTOCOL      = -5,
    K93_WS_ERR_TOO_LARGE     = -6,
    K93_WS_ERR_CLOSED        = -7,
    K93_WS_ERR_BUFFER_SMALL  = -8
} K93WSStatus;

typedef struct {
    bool fin;
    uint8_t rsv;
    uint8_t opcode;
    bool masked;
    uint8_t mask_key[4];
    uint64_t payload_len;
    size_t header_len;
} K93WSFrameHeader;

typedef struct {
    uint8_t opcode;      /* K93_WS_OP_TEXT, K93_WS_OP_BINARY, K93_WS_OP_CLOSE, K93_WS_OP_PING, K93_WS_OP_PONG */
    uint8_t *data;       /* Heap-allocated payload (+1 NUL terminator); free via k93_ws_message_free */
    size_t len;
    uint16_t close_code; /* Populated when opcode == K93_WS_OP_CLOSE and len >= 2 */
} K93WSMessage;

typedef struct K93WebSocket {
    K93TLSStream *stream;
    bool owns_stream;
    bool is_client;
    bool auto_pong;
    bool closed;
    size_t max_payload_bytes;
    uint8_t *rx_buf;
    size_t rx_len;
    size_t rx_cap;
    uint8_t *frag_buf;
    size_t frag_len;
    size_t frag_cap;
    uint8_t frag_opcode;
    bool in_fragment;
    size_t frag_count;
} K93WebSocket;

/* Low-level RFC 6455 handshake & framing helpers (pure memory, directly unit-testable). */
int k93_ws_compute_accept_key(const char *client_key, char out_accept[32]);
void k93_ws_mask_payload(uint8_t *data, size_t len, const uint8_t mask_key[4]);

/* Encodes a single RFC 6455 frame into `out[0..out_cap)`. */
int k93_ws_encode_frame(uint8_t opcode,
                        bool fin,
                        bool masked,
                        const uint8_t mask_key[4],
                        const uint8_t *payload,
                        size_t payload_len,
                        uint8_t *out,
                        size_t out_cap,
                        size_t *out_len);

/*
 * Decodes an RFC 6455 frame header from `buf[0..len)`.
 * Returns:
 *   >0  header length in bytes,
 *    0  if more bytes are needed,
 *   <0  K93WSStatus error on malformed header.
 */
int k93_ws_decode_frame_header(const uint8_t *buf, size_t len, K93WSFrameHeader *out_hdr);

/* High-level WebSocket client/server over K93TLSStream (supports ws:// and wss://). */
int k93_ws_connect(K93WebSocket *ws,
                   const char *url,
                   const K93TLSStreamConfig *tls_cfg,
                   const char *extra_headers,
                   size_t max_payload_bytes);

/*
 * Server-side RFC 6455 upgrade: writes HTTP 101 Switching Protocols with computed
 * Sec-WebSocket-Accept and initializes `ws` in server mode (expects masked client frames).
 */
int k93_ws_accept(K93WebSocket *ws,
                  K93TLSStream *stream,
                  bool take_stream_ownership,
                  const char *client_ws_key,
                  size_t max_payload_bytes);

/* Attaches an already-upgraded K93TLSStream without sending/reading HTTP upgrade headers. */
int k93_ws_attach(K93WebSocket *ws,
                  K93TLSStream *stream,
                  bool take_stream_ownership,
                  bool is_client,
                  size_t max_payload_bytes);

/* Feeds already-read bytes (e.g. pipelined right after HTTP 101 Upgrade) into rx_buf. */
int k93_ws_feed_initial_rx(K93WebSocket *ws, const uint8_t *data, size_t len);

int k93_ws_send_frame(K93WebSocket *ws,
                      uint8_t opcode,
                      bool fin,
                      const uint8_t *payload,
                      size_t len);

int k93_ws_send_text(K93WebSocket *ws, const char *text, size_t len);
int k93_ws_send_binary(K93WebSocket *ws, const uint8_t *data, size_t len);
int k93_ws_send_ping(K93WebSocket *ws, const uint8_t *payload, size_t len);
int k93_ws_send_pong(K93WebSocket *ws, const uint8_t *payload, size_t len);
int k93_ws_send_close(K93WebSocket *ws, uint16_t code, const char *reason);

/*
 * Receives the next complete message (reassembling continuation frames up to
 * max_payload_bytes and replying PONG automatically to PING when auto_pong=true).
 * Returns K93_WS_OK on message received (including CLOSE frame), or negative K93WSStatus.
 */
int k93_ws_recv_message(K93WebSocket *ws, K93WSMessage *out_msg);

void k93_ws_message_free(K93WSMessage *msg);
void k93_ws_close(K93WebSocket *ws);

#ifdef __cplusplus
}
#endif

#endif /* K93_WEBSOCKET_H */
