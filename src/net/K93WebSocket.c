#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "net/K93WebSocket.h"
#include "net/K93HTTPParser.h"
#include "core/K93Crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char k93_ws_guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

int k93_ws_compute_accept_key(const char *client_key, char out_accept[32]) {
    if (!client_key || !out_accept) return K93_WS_ERR_INVALID_ARG;
    size_t klen = strlen(client_key);
    if (klen == 0u || klen > 128u) return K93_WS_ERR_INVALID_ARG;

    char concat[256];
    size_t glen = sizeof(k93_ws_guid) - 1u;
    if (klen + glen >= sizeof(concat)) return K93_WS_ERR_INVALID_ARG;

    memcpy(concat, client_key, klen);
    memcpy(concat + klen, k93_ws_guid, glen);

    uint8_t digest[K93_SHA1_DIGEST_LEN];
    k93_sha1(concat, klen + glen, digest);

    size_t b64_len = 0u;
    if (k93_base64_encode(digest, sizeof(digest), out_accept, 32u, &b64_len) != 0) {
        return K93_WS_ERR_BUFFER_SMALL;
    }
    return K93_WS_OK;
}

void k93_ws_mask_payload(uint8_t *data, size_t len, const uint8_t mask_key[4]) {
    if (!data || !mask_key) return;
    for (size_t i = 0u; i < len; i++) {
        data[i] ^= mask_key[i & 3u];
    }
}

int k93_ws_encode_frame(uint8_t opcode,
                        bool fin,
                        bool masked,
                        const uint8_t mask_key[4],
                        const uint8_t *payload,
                        size_t payload_len,
                        uint8_t *out,
                        size_t out_cap,
                        size_t *out_len) {
    if (!out || !out_len) return K93_WS_ERR_INVALID_ARG;
    if (payload_len > 0u && !payload) return K93_WS_ERR_INVALID_ARG;
    if (masked && !mask_key) return K93_WS_ERR_INVALID_ARG;
    if ((opcode & 0x08u) != 0u && (!fin || payload_len > 125u)) {
        return K93_WS_ERR_PROTOCOL;
    }

    size_t hdr_len = 2u;
    if (payload_len >= 126u && payload_len <= 65535u) {
        hdr_len += 2u;
    } else if (payload_len > 65535u) {
        hdr_len += 8u;
    }
    if (masked) hdr_len += 4u;

    if (payload_len > SIZE_MAX - hdr_len || hdr_len + payload_len > out_cap) {
        return K93_WS_ERR_BUFFER_SMALL;
    }

    size_t pos = 0u;
    out[pos++] = (uint8_t)((fin ? 0x80u : 0x00u) | (opcode & 0x0Fu));
    uint8_t mbit = masked ? 0x80u : 0x00u;

    if (payload_len < 126u) {
        out[pos++] = (uint8_t)(mbit | (uint8_t)payload_len);
    } else if (payload_len <= 65535u) {
        out[pos++] = (uint8_t)(mbit | 126u);
        out[pos++] = (uint8_t)((payload_len >> 8) & 0xFFu);
        out[pos++] = (uint8_t)(payload_len & 0xFFu);
    } else {
        uint64_t plen64 = (uint64_t)payload_len;
        out[pos++] = (uint8_t)(mbit | 127u);
        for (int shift = 56; shift >= 0; shift -= 8) {
            out[pos++] = (uint8_t)((plen64 >> shift) & 0xFFu);
        }
    }

    if (masked) {
        memcpy(out + pos, mask_key, 4u);
        pos += 4u;
    }

    if (payload_len > 0u) {
        memcpy(out + pos, payload, payload_len);
        if (masked) {
            k93_ws_mask_payload(out + pos, payload_len, mask_key);
        }
        pos += payload_len;
    }

    *out_len = pos;
    return K93_WS_OK;
}

static bool k93_ws_is_valid_utf8(const uint8_t *s, size_t len) {
    size_t i = 0u;
    while (i < len) {
        uint8_t c = s[i];
        if (c < 0x80u) {
            i++;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1u >= len) return false;
            uint8_t c1 = s[i + 1u];
            if ((c1 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(c1 & 0x3Fu);
            if (cp < 0x80u) return false;
            i += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2u >= len) return false;
            uint8_t c1 = s[i + 1u];
            uint8_t c2 = s[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) |
                          ((uint32_t)(c1 & 0x3Fu) << 6) |
                          (uint32_t)(c2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            i += 3u;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (i + 3u >= len) return false;
            uint8_t c1 = s[i + 1u];
            uint8_t c2 = s[i + 2u];
            uint8_t c3 = s[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x07u) << 18) |
                          ((uint32_t)(c1 & 0x3Fu) << 12) |
                          ((uint32_t)(c2 & 0x3Fu) << 6) |
                          (uint32_t)(c3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

int k93_ws_decode_frame_header(const uint8_t *buf, size_t len, K93WSFrameHeader *out_hdr) {
    if (!out_hdr) return K93_WS_ERR_INVALID_ARG;
    if (len < 2u) return 0;
    if (!buf) return K93_WS_ERR_INVALID_ARG;

    memset(out_hdr, 0, sizeof(*out_hdr));
    uint8_t b0 = buf[0];
    uint8_t b1 = buf[1];

    out_hdr->fin = (b0 & 0x80u) != 0u;
    out_hdr->rsv = (uint8_t)((b0 >> 4) & 0x07u);
    out_hdr->opcode = (uint8_t)(b0 & 0x0Fu);
    out_hdr->masked = (b1 & 0x80u) != 0u;

    if (out_hdr->rsv != 0u) return K93_WS_ERR_PROTOCOL;

    switch (out_hdr->opcode) {
        case K93_WS_OP_CONT:
        case K93_WS_OP_TEXT:
        case K93_WS_OP_BINARY:
        case K93_WS_OP_CLOSE:
        case K93_WS_OP_PING:
        case K93_WS_OP_PONG:
            break;
        default:
            return K93_WS_ERR_PROTOCOL;
    }

    uint8_t len7 = (uint8_t)(b1 & 0x7Fu);
    size_t pos = 2u;
    uint64_t plen = 0u;

    if (len7 < 126u) {
        plen = (uint64_t)len7;
    } else if (len7 == 126u) {
        if (len < pos + 2u) return 0;
        plen = ((uint64_t)buf[pos] << 8) | (uint64_t)buf[pos + 1u];
        if (plen < 126u) return K93_WS_ERR_PROTOCOL; /* RFC 6455 minimal length */
        pos += 2u;
    } else {
        if (len < pos + 8u) return 0;
        if ((buf[pos] & 0x80u) != 0u) return K93_WS_ERR_PROTOCOL; /* MSB must be 0 */
        for (size_t i = 0u; i < 8u; i++) {
            plen = (plen << 8) | (uint64_t)buf[pos + i];
        }
        if (plen <= 65535u) return K93_WS_ERR_PROTOCOL; /* RFC 6455 minimal length */
        pos += 8u;
    }

    if ((out_hdr->opcode & 0x08u) != 0u) {
        if (!out_hdr->fin || plen > 125u) return K93_WS_ERR_PROTOCOL;
    }

    if (out_hdr->masked) {
        if (len < pos + 4u) return 0;
        memcpy(out_hdr->mask_key, buf + pos, 4u);
        pos += 4u;
    }

    out_hdr->payload_len = plen;
    out_hdr->header_len = pos;
    return (int)pos;
}

static int k93_ws_rx_append(K93WebSocket *ws, const uint8_t *data, size_t len) {
    if (len == 0u) return K93_WS_OK;
    if (len > SIZE_MAX - ws->rx_len) return K93_WS_ERR_OOM;
    size_t need = ws->rx_len + len;
    if (need > ws->rx_cap) {
        size_t new_cap = (ws->rx_cap == 0u) ? 4096u : ws->rx_cap;
        while (new_cap < need) {
            if (new_cap > SIZE_MAX / 2u) {
                new_cap = need;
                break;
            }
            new_cap *= 2u;
        }
        uint8_t *nb = (uint8_t *)realloc(ws->rx_buf, new_cap);
        if (!nb) return K93_WS_ERR_OOM;
        ws->rx_buf = nb;
        ws->rx_cap = new_cap;
    }
    memcpy(ws->rx_buf + ws->rx_len, data, len);
    ws->rx_len += len;
    return K93_WS_OK;
}

static void k93_ws_rx_consume(K93WebSocket *ws, size_t n) {
    if (n >= ws->rx_len) {
        ws->rx_len = 0u;
        if (ws->rx_cap > 65536u) {
            free(ws->rx_buf);
            ws->rx_buf = NULL;
            ws->rx_cap = 0u;
        }
    } else if (n > 0u) {
        memmove(ws->rx_buf, ws->rx_buf + n, ws->rx_len - n);
        ws->rx_len -= n;
    }
}

static int k93_ws_rx_fill(K93WebSocket *ws, size_t min_bytes) {
    uint8_t tmp[4096];
    while (ws->rx_len < min_bytes) {
        ssize_t n = k93_stream_read(ws->stream, tmp, sizeof(tmp));
        if (n == 0) return K93_WS_ERR_CLOSED;
        if (n < 0) return K93_WS_ERR_IO;
        int rc = k93_ws_rx_append(ws, tmp, (size_t)n);
        if (rc != K93_WS_OK) return rc;
    }
    return K93_WS_OK;
}

int k93_ws_attach(K93WebSocket *ws,
                  K93TLSStream *stream,
                  bool take_stream_ownership,
                  bool is_client,
                  size_t max_payload_bytes) {
    if (!ws || !stream) return K93_WS_ERR_INVALID_ARG;
    memset(ws, 0, sizeof(*ws));
    ws->stream = stream;
    ws->owns_stream = take_stream_ownership;
    ws->is_client = is_client;
    ws->auto_pong = true;
    size_t eff_max = (max_payload_bytes == 0u) ? K93_WS_DEFAULT_MAX_PAYLOAD : max_payload_bytes;
    if (eff_max > SIZE_MAX - 16u) eff_max = SIZE_MAX - 16u;
    ws->max_payload_bytes = eff_max;
    return K93_WS_OK;
}

int k93_ws_feed_initial_rx(K93WebSocket *ws, const uint8_t *data, size_t len) {
    if (!ws || (!data && len > 0u)) return K93_WS_ERR_INVALID_ARG;
    if (len == 0u) return K93_WS_OK;
    return k93_ws_rx_append(ws, data, len);
}

int k93_ws_accept(K93WebSocket *ws,
                  K93TLSStream *stream,
                  bool take_stream_ownership,
                  const char *client_ws_key,
                  size_t max_payload_bytes) {
    if (!ws || !stream || !client_ws_key) return K93_WS_ERR_INVALID_ARG;

    char accept_key[32];
    int rc = k93_ws_compute_accept_key(client_ws_key, accept_key);
    if (rc != K93_WS_OK) return rc;

    char resp[256];
    int n = snprintf(resp, sizeof(resp),
                     "HTTP/1.1 101 Switching Protocols\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: %s\r\n"
                     "\r\n",
                     accept_key);
    if (n <= 0 || (size_t)n >= sizeof(resp)) return K93_WS_ERR_HANDSHAKE;

    if (k93_stream_write_all(stream, resp, (size_t)n) != K93_STREAM_OK) {
        return K93_WS_ERR_IO;
    }

    return k93_ws_attach(ws, stream, take_stream_ownership, false, max_payload_bytes);
}

int k93_ws_connect(K93WebSocket *ws,
                   const char *url,
                   const K93TLSStreamConfig *tls_cfg,
                   const char *extra_headers,
                   size_t max_payload_bytes) {
    if (!ws || !url) return K93_WS_ERR_INVALID_ARG;
    memset(ws, 0, sizeof(*ws));

    K93URL parsed;
    if (k93_url_parse(url, &parsed) != K93_HTTP_OK) {
        return K93_WS_ERR_INVALID_ARG;
    }
    if (strcmp(parsed.scheme, "ws") != 0 && strcmp(parsed.scheme, "wss") != 0) {
        return K93_WS_ERR_INVALID_ARG;
    }

    K93TLSStreamConfig cfg;
    if (tls_cfg) {
        cfg = *tls_cfg;
        cfg.use_tls = parsed.is_tls;
    } else {
        k93_tls_config_init(&cfg, parsed.is_tls);
    }

    K93TLSStream *stream = NULL;
    if (k93_stream_connect(parsed.host, parsed.port, &cfg, &stream) != K93_STREAM_OK || !stream) {
        return K93_WS_ERR_IO;
    }

    uint8_t nonce[16];
    if (k93_random_bytes(nonce, sizeof(nonce)) != 0) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }
    char client_key[32];
    size_t key_len = 0u;
    if (k93_base64_encode(nonce, sizeof(nonce), client_key, sizeof(client_key), &key_len) != 0) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }

    char expected_accept[32];
    if (k93_ws_compute_accept_key(client_key, expected_accept) != K93_WS_OK) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }

    char host_hdr[300];
    int hn = 0;
    if (parsed.is_ipv6) {
        if (parsed.has_explicit_port) {
            hn = snprintf(host_hdr, sizeof(host_hdr), "[%s]:%u", parsed.host, (unsigned int)parsed.port);
        } else {
            hn = snprintf(host_hdr, sizeof(host_hdr), "[%s]", parsed.host);
        }
    } else if (parsed.has_explicit_port) {
        hn = snprintf(host_hdr, sizeof(host_hdr), "%s:%u", parsed.host, (unsigned int)parsed.port);
    } else {
        hn = snprintf(host_hdr, sizeof(host_hdr), "%s", parsed.host);
    }
    if (hn <= 0 || (size_t)hn >= sizeof(host_hdr)) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }

    char target[2100];
    int tn = 0;
    if (parsed.query[0] != '\0') {
        tn = snprintf(target, sizeof(target), "%s?%s", parsed.path, parsed.query);
    } else {
        tn = snprintf(target, sizeof(target), "%s", parsed.path);
    }
    if (tn <= 0 || (size_t)tn >= sizeof(target)) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }

    char req[4096];
    int rn = snprintf(req, sizeof(req),
                      "GET %s HTTP/1.1\r\n"
                      "Host: %s\r\n"
                      "Upgrade: websocket\r\n"
                      "Connection: Upgrade\r\n"
                      "Sec-WebSocket-Key: %s\r\n"
                      "Sec-WebSocket-Version: 13\r\n"
                      "%s"
                      "\r\n",
                      target, host_hdr, client_key,
                      extra_headers ? extra_headers : "");
    if (rn <= 0 || (size_t)rn >= sizeof(req)) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }

    if (k93_stream_write_all(stream, req, (size_t)rn) != K93_STREAM_OK) {
        k93_stream_close(stream);
        return K93_WS_ERR_IO;
    }

    K93HTTPParser hp;
    k93_http_parser_init(&hp, false, NULL, NULL);
    k93_http_parser_set_limits(&hp, 16u * 1024u, 16u * 1024u);
    hp.forbid_body = true;

    uint8_t rbuf[2048];
    uint8_t leftover[2048];
    size_t leftover_len = 0u;
    int prc = K93_HTTP_INCOMPLETE;

    while (prc == K93_HTTP_INCOMPLETE) {
        ssize_t got = k93_stream_read(stream, rbuf, sizeof(rbuf));
        if (got <= 0) {
            k93_http_parser_free(&hp);
            k93_stream_close(stream);
            return K93_WS_ERR_HANDSHAKE;
        }
        size_t consumed = 0u;
        prc = k93_http_parser_feed(&hp, rbuf, (size_t)got, &consumed);
        if (prc == K93_HTTP_OK && consumed < (size_t)got) {
            leftover_len = (size_t)got - consumed;
            memcpy(leftover, rbuf + consumed, leftover_len);
        }
    }

    bool ok = (prc == K93_HTTP_OK && hp.msg.status_code == 101);
    if (ok) {
        const char *upg = k93_http_get_header(&hp.msg, "Upgrade");
        const char *conn = k93_http_get_header(&hp.msg, "Connection");
        const char *acc = k93_http_get_header(&hp.msg, "Sec-WebSocket-Accept");
        if (!k93_http_header_contains_token(upg, "websocket") ||
            !k93_http_header_contains_token(conn, "upgrade") ||
            !acc || strlen(acc) != strlen(expected_accept) ||
            k93_ct_memcmp(acc, expected_accept, strlen(expected_accept)) != 0) {
            ok = false;
        }
    }
    k93_http_parser_free(&hp);

    if (!ok) {
        k93_stream_close(stream);
        return K93_WS_ERR_HANDSHAKE;
    }

    int arc = k93_ws_attach(ws, stream, true, true, max_payload_bytes);
    if (arc != K93_WS_OK) {
        k93_stream_close(stream);
        return arc;
    }

    if (leftover_len > 0u) {
        arc = k93_ws_rx_append(ws, leftover, leftover_len);
        if (arc != K93_WS_OK) {
            k93_ws_close(ws);
            return arc;
        }
    }
    return K93_WS_OK;
}

int k93_ws_send_frame(K93WebSocket *ws,
                      uint8_t opcode,
                      bool fin,
                      const uint8_t *payload,
                      size_t len) {
    if (!ws || !ws->stream || ws->closed) return K93_WS_ERR_CLOSED;
    if (len > 0u && !payload) return K93_WS_ERR_INVALID_ARG;
    if (len > ws->max_payload_bytes || len > SIZE_MAX - 16u) return K93_WS_ERR_TOO_LARGE;

    uint8_t mask_key[4] = {0, 0, 0, 0};
    if (ws->is_client) {
        if (k93_random_bytes(mask_key, sizeof(mask_key)) != 0) {
            return K93_WS_ERR_IO;
        }
    }

    size_t cap = len + 16u;
    uint8_t stack_buf[512];
    uint8_t *buf = (cap <= sizeof(stack_buf)) ? stack_buf : (uint8_t *)malloc(cap);
    if (!buf) return K93_WS_ERR_OOM;

    size_t frame_len = 0u;
    int rc = k93_ws_encode_frame(opcode, fin, ws->is_client, mask_key,
                                 payload, len, buf, cap, &frame_len);
    if (rc == K93_WS_OK) {
        if (k93_stream_write_all(ws->stream, buf, frame_len) != K93_STREAM_OK) {
            rc = K93_WS_ERR_IO;
        }
    }
    if (buf != stack_buf) free(buf);
    return rc;
}

int k93_ws_send_text(K93WebSocket *ws, const char *text, size_t len) {
    return k93_ws_send_frame(ws, K93_WS_OP_TEXT, true, (const uint8_t *)text, len);
}

int k93_ws_send_binary(K93WebSocket *ws, const uint8_t *data, size_t len) {
    return k93_ws_send_frame(ws, K93_WS_OP_BINARY, true, data, len);
}

int k93_ws_send_ping(K93WebSocket *ws, const uint8_t *payload, size_t len) {
    return k93_ws_send_frame(ws, K93_WS_OP_PING, true, payload, len);
}

int k93_ws_send_pong(K93WebSocket *ws, const uint8_t *payload, size_t len) {
    return k93_ws_send_frame(ws, K93_WS_OP_PONG, true, payload, len);
}

int k93_ws_send_close(K93WebSocket *ws, uint16_t code, const char *reason) {
    if (!ws || !ws->stream) return K93_WS_ERR_INVALID_ARG;
    uint8_t body[125];
    size_t blen = 0u;
    if (code != 0u) {
        body[0] = (uint8_t)((code >> 8) & 0xFFu);
        body[1] = (uint8_t)(code & 0xFFu);
        blen = 2u;
        if (reason) {
            size_t rlen = strlen(reason);
            if (rlen > 123u) rlen = 123u;
            memcpy(body + 2u, reason, rlen);
            blen += rlen;
        }
    }
    int rc = k93_ws_send_frame(ws, K93_WS_OP_CLOSE, true, body, blen);
    ws->closed = true;
    return rc;
}

static void k93_ws_reset_fragments(K93WebSocket *ws) {
    free(ws->frag_buf);
    ws->frag_buf = NULL;
    ws->frag_len = 0u;
    ws->frag_cap = 0u;
    ws->frag_opcode = 0u;
    ws->in_fragment = false;
    ws->frag_count = 0u;
}

int k93_ws_recv_message(K93WebSocket *ws, K93WSMessage *out_msg) {
    if (!ws || !ws->stream || !out_msg) return K93_WS_ERR_INVALID_ARG;
    memset(out_msg, 0, sizeof(*out_msg));
    if (ws->closed) return K93_WS_ERR_CLOSED;

    size_t auto_pong_count = 0u;

    for (;;) {
        K93WSFrameHeader hdr;
        int hrc = 0;
        for (;;) {
            if (ws->rx_len >= 2u) {
                hrc = k93_ws_decode_frame_header(ws->rx_buf, ws->rx_len, &hdr);
                if (hrc != 0) break;
            }
            size_t want = (ws->rx_len < 2u) ? 2u : (ws->rx_len + 1u);
            int frc = k93_ws_rx_fill(ws, want);
            if (frc != K93_WS_OK) {
                k93_ws_reset_fragments(ws);
                return frc;
            }
        }
        if (hrc < 0) {
            k93_ws_reset_fragments(ws);
            return hrc;
        }

        /* Enforce RFC 6455 masking rules */
        if (!ws->is_client && !hdr.masked) {
            k93_ws_reset_fragments(ws);
            return K93_WS_ERR_PROTOCOL;
        }
        if (ws->is_client && hdr.masked) {
            k93_ws_reset_fragments(ws);
            return K93_WS_ERR_PROTOCOL;
        }

        if (hdr.payload_len > (uint64_t)ws->max_payload_bytes) {
            k93_ws_reset_fragments(ws);
            return K93_WS_ERR_TOO_LARGE;
        }
        size_t plen = (size_t)hdr.payload_len;
        if (plen > SIZE_MAX - hdr.header_len) {
            k93_ws_reset_fragments(ws);
            return K93_WS_ERR_TOO_LARGE;
        }
        size_t total_frame = hdr.header_len + plen;

        int frc = k93_ws_rx_fill(ws, total_frame);
        if (frc != K93_WS_OK) {
            k93_ws_reset_fragments(ws);
            return frc;
        }

        uint8_t *payload_ptr = ws->rx_buf + hdr.header_len;
        if (hdr.masked && plen > 0u) {
            k93_ws_mask_payload(payload_ptr, plen, hdr.mask_key);
        }

        /* Control frames may be interleaved inside fragmented messages (preserve ws->frag_*) */
        if ((hdr.opcode & 0x08u) != 0u) {
            if (hdr.opcode == K93_WS_OP_CLOSE) {
                if (plen == 1u) {
                    k93_ws_reset_fragments(ws);
                    return K93_WS_ERR_PROTOCOL;
                }
                if (plen > 2u && !k93_ws_is_valid_utf8(payload_ptr + 2u, plen - 2u)) {
                    k93_ws_reset_fragments(ws);
                    return K93_WS_ERR_PROTOCOL;
                }
            }

            if (hdr.opcode == K93_WS_OP_PING && ws->auto_pong) {
                if (++auto_pong_count > 128u) {
                    k93_ws_reset_fragments(ws);
                    return K93_WS_ERR_PROTOCOL;
                }
                uint8_t ping_copy[125];
                if (plen > 0u) memcpy(ping_copy, payload_ptr, plen);
                k93_ws_rx_consume(ws, total_frame);
                int prc = k93_ws_send_pong(ws, ping_copy, plen);
                if (prc != K93_WS_OK) {
                    k93_ws_reset_fragments(ws);
                    return prc;
                }
                continue;
            }

            uint8_t *ctl = (uint8_t *)malloc(plen + 1u);
            if (!ctl) {
                k93_ws_reset_fragments(ws);
                return K93_WS_ERR_OOM;
            }
            if (plen > 0u) memcpy(ctl, payload_ptr, plen);
            ctl[plen] = '\0';
            k93_ws_rx_consume(ws, total_frame);

            out_msg->opcode = hdr.opcode;
            out_msg->data = ctl;
            out_msg->len = plen;
            if (hdr.opcode == K93_WS_OP_CLOSE) {
                if (plen >= 2u) {
                    out_msg->close_code = (uint16_t)(((uint16_t)ctl[0] << 8) | (uint16_t)ctl[1]);
                }
                k93_ws_reset_fragments(ws);
                ws->closed = true;
            }
            return K93_WS_OK;
        }

        /* Data frames (TEXT, BINARY, CONT) */
        if (hdr.opcode == K93_WS_OP_CONT) {
            if (!ws->in_fragment) {
                k93_ws_reset_fragments(ws);
                return K93_WS_ERR_PROTOCOL;
            }
        } else {
            if (ws->in_fragment) {
                k93_ws_reset_fragments(ws);
                return K93_WS_ERR_PROTOCOL;
            }
            ws->frag_opcode = hdr.opcode;
            ws->in_fragment = !hdr.fin;
            ws->frag_count = 0u;
        }

        if (++ws->frag_count > 4096u) {
            k93_ws_reset_fragments(ws);
            return K93_WS_ERR_TOO_LARGE;
        }

        if (plen > ws->max_payload_bytes - ws->frag_len) {
            k93_ws_reset_fragments(ws);
            return K93_WS_ERR_TOO_LARGE;
        }

        size_t need = ws->frag_len + plen + 1u;
        if (need > ws->frag_cap) {
            size_t max_alloc = ws->max_payload_bytes + 1u;
            size_t new_cap = (ws->frag_cap == 0u)
                                 ? (need < 256u ? 256u : need)
                                 : ((ws->frag_cap > max_alloc / 2u) ? max_alloc : ws->frag_cap * 2u);
            if (new_cap < need) new_cap = need;
            if (new_cap > max_alloc) new_cap = max_alloc;
            uint8_t *nb = (uint8_t *)realloc(ws->frag_buf, new_cap);
            if (!nb) {
                k93_ws_reset_fragments(ws);
                return K93_WS_ERR_OOM;
            }
            ws->frag_buf = nb;
            ws->frag_cap = new_cap;
        }
        if (plen > 0u) {
            memcpy(ws->frag_buf + ws->frag_len, payload_ptr, plen);
            ws->frag_len += plen;
        }
        ws->frag_buf[ws->frag_len] = '\0';
        k93_ws_rx_consume(ws, total_frame);

        if (hdr.fin) {
            uint8_t *done_buf = ws->frag_buf;
            size_t done_len = ws->frag_len;
            uint8_t done_op = ws->frag_opcode;
            ws->frag_buf = NULL;
            ws->frag_len = 0u;
            ws->frag_cap = 0u;
            ws->frag_opcode = 0u;
            ws->in_fragment = false;
            ws->frag_count = 0u;

            if (done_op == K93_WS_OP_TEXT && !k93_ws_is_valid_utf8(done_buf, done_len)) {
                free(done_buf);
                return K93_WS_ERR_PROTOCOL;
            }
            out_msg->opcode = done_op;
            out_msg->data = done_buf;
            out_msg->len = done_len;
            return K93_WS_OK;
        }
    }
}

void k93_ws_message_free(K93WSMessage *msg) {
    if (!msg) return;
    free(msg->data);
    msg->data = NULL;
    msg->len = 0u;
    msg->opcode = 0u;
    msg->close_code = 0u;
}

void k93_ws_close(K93WebSocket *ws) {
    if (!ws) return;
    if (ws->stream && ws->owns_stream) {
        k93_stream_close(ws->stream);
    }
    ws->stream = NULL;
    ws->closed = true;
    free(ws->rx_buf);
    ws->rx_buf = NULL;
    ws->rx_len = 0u;
    ws->rx_cap = 0u;
    k93_ws_reset_fragments(ws);
}
