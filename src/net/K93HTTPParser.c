#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "net/K93HTTPParser.h"
#include "core/K93Crypto.h"
#include "miniz.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    K93_HP_HEADERS             = 0,
    K93_HP_BODY_CL             = 1,
    K93_HP_BODY_CHUNK_SIZE     = 2,
    K93_HP_BODY_CHUNK_DATA     = 3,
    K93_HP_BODY_CHUNK_CRLF     = 4,
    K93_HP_BODY_CHUNK_TRAILERS = 5,
    K93_HP_BODY_EOF            = 6,
    K93_HP_DONE                = 7,
    K93_HP_ERROR               = 8
};

static int k93_ascii_tolower(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
    return c;
}

static int k93_strcasecmp_local(const char *a, const char *b) {
    while (*a && *b) {
        int ca = k93_ascii_tolower((unsigned char)*a);
        int cb = k93_ascii_tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return k93_ascii_tolower((unsigned char)*a) -
           k93_ascii_tolower((unsigned char)*b);
}

static int k93_strncasecmp_local(const char *a, const char *b, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        int ca = k93_ascii_tolower((unsigned char)a[i]);
        int cb = k93_ascii_tolower((unsigned char)b[i]);
        if (ca != cb || ca == 0 || cb == 0) return ca - cb;
    }
    return 0;
}

static char *k93_strndup_local(const char *s, size_t n) {
    char *out = (char *)malloc(n + 1u);
    if (!out) return NULL;
    if (n > 0u) memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static void k93_http_msg_free_headers(K93HTTPMessage *msg) {
    if (!msg) return;
    for (size_t i = 0u; i < msg->header_count; i++) {
        free(msg->headers[i].name);
        free(msg->headers[i].value);
        msg->headers[i].name = NULL;
        msg->headers[i].value = NULL;
    }
    msg->header_count = 0u;
}

void k93_http_parser_init(K93HTTPParser *p,
                          bool is_request,
                          k93_http_body_cb on_body,
                          void *user_ctx) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->is_request = is_request;
    p->state = K93_HP_HEADERS;
    p->max_header_bytes = K93_HTTP_DEFAULT_MAX_HDR_BYTES;
    p->max_body_bytes = K93_HTTP_DEFAULT_MAX_BODY_BYTES;
    p->on_body = on_body;
    p->user_ctx = user_ctx;
    p->msg.is_request = is_request;
    p->msg.content_length = -1;
}

static void k93_http_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) {
        *p++ = 0u;
    }
}

static bool k93_http_has_ctl(const char *s, size_t len, bool allow_tab) {
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\r' || c == '\n' || c == 0x7Fu) return true;
        if (c < 0x20u && !(allow_tab && c == '\t')) return true;
    }
    return false;
}

void k93_http_parser_set_limits(K93HTTPParser *p,
                                size_t max_header_bytes,
                                size_t max_body_bytes) {
    if (!p) return;
    if (max_header_bytes > 0u) {
        p->max_header_bytes = (max_header_bytes > SIZE_MAX - 8u) ? (SIZE_MAX - 8u) : max_header_bytes;
    }
    if (max_body_bytes > 0u) {
        p->max_body_bytes = max_body_bytes;
    }
}

void k93_http_parser_reset(K93HTTPParser *p, bool is_request) {
    if (!p) return;
    size_t mh = p->max_header_bytes;
    size_t mb = p->max_body_bytes;
    k93_http_body_cb cb = p->on_body;
    void *ctx = p->user_ctx;
    k93_http_msg_free_headers(&p->msg);
    p->hdr_len = 0u;
    uint8_t *saved_buf = p->hdr_buf;
    size_t saved_cap = p->hdr_cap;
    memset(p, 0, sizeof(*p));
    p->hdr_buf = saved_buf;
    p->hdr_cap = saved_cap;
    p->is_request = is_request;
    p->state = K93_HP_HEADERS;
    p->max_header_bytes = mh ? mh : K93_HTTP_DEFAULT_MAX_HDR_BYTES;
    p->max_body_bytes = mb ? mb : K93_HTTP_DEFAULT_MAX_BODY_BYTES;
    p->on_body = cb;
    p->user_ctx = ctx;
    p->msg.is_request = is_request;
    p->msg.content_length = -1;
}

void k93_http_parser_free(K93HTTPParser *p) {
    if (!p) return;
    k93_http_msg_free_headers(&p->msg);
    free(p->hdr_buf);
    p->hdr_buf = NULL;
    p->hdr_len = 0u;
    p->hdr_cap = 0u;
}

const char *k93_http_get_header(const K93HTTPMessage *msg, const char *name) {
    if (!msg || !name) return NULL;
    for (size_t i = 0u; i < msg->header_count; i++) {
        if (msg->headers[i].name && k93_strcasecmp_local(msg->headers[i].name, name) == 0) {
            return msg->headers[i].value;
        }
    }
    return NULL;
}

bool k93_http_header_contains_token(const char *header_val, const char *token) {
    if (!header_val || !token || token[0] == '\0') return false;
    size_t tlen = strlen(token);
    const char *p = header_val;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        const char *start = p;
        while (*p && *p != ',' && *p != ';') p++;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if ((size_t)(end - start) == tlen && k93_strncasecmp_local(start, token, tlen) == 0) {
            return true;
        }
        while (*p && *p != ',') p++;
        if (*p == ',') p++;
    }
    return false;
}

static bool k93_parse_u64_decimal(const char *s, size_t len, uint64_t *out) {
    if (!s || len == 0u || !out) return false;
    uint64_t v = 0u;
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') return false;
        uint64_t d = (uint64_t)(c - '0');
        if (v > (UINT64_MAX - d) / 10u) return false;
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

static int k93_http_parse_header_block(K93HTTPParser *p, const char *blk, size_t blk_len) {
    if (memchr(blk, '\0', blk_len) != NULL) {
        return K93_HTTP_ERR_SYNTAX;
    }

    /* Parse start line */
    const char *line_end = NULL;
    for (size_t i = 0u; i + 1u < blk_len; i++) {
        if (blk[i] == '\r' && blk[i + 1u] == '\n') {
            line_end = blk + i;
            break;
        }
    }
    if (!line_end) line_end = blk + blk_len;

    size_t sl_len = (size_t)(line_end - blk);
    if (sl_len < 10u) return K93_HTTP_ERR_SYNTAX;

    if (p->is_request) {
        const char *sp1 = (const char *)memchr(blk, ' ', sl_len);
        if (!sp1 || sp1 == blk) return K93_HTTP_ERR_SYNTAX;
        size_t mlen = (size_t)(sp1 - blk);
        if (mlen >= sizeof(p->msg.method)) return K93_HTTP_ERR_SYNTAX;
        for (size_t i = 0u; i < mlen; i++) {
            unsigned char c = (unsigned char)blk[i];
            if (c < 0x21u || c > 0x7Eu) return K93_HTTP_ERR_SYNTAX;
        }
        memcpy(p->msg.method, blk, mlen);
        p->msg.method[mlen] = '\0';

        const char *tstart = sp1 + 1;
        size_t rem = (size_t)(line_end - tstart);
        const char *sp2 = (const char *)memchr(tstart, ' ', rem);
        if (!sp2 || sp2 == tstart) return K93_HTTP_ERR_SYNTAX;
        size_t tlen = (size_t)(sp2 - tstart);
        if (tlen >= sizeof(p->msg.target)) return K93_HTTP_ERR_HEADER_TOO_BIG;
        for (size_t i = 0u; i < tlen; i++) {
            unsigned char c = (unsigned char)tstart[i];
            if (c < 0x21u || c == 0x7Fu) return K93_HTTP_ERR_SYNTAX;
        }
        memcpy(p->msg.target, tstart, tlen);
        p->msg.target[tlen] = '\0';

        const char *ver = sp2 + 1;
        size_t vlen = (size_t)(line_end - ver);
        if (vlen != 8u || memcmp(ver, "HTTP/", 5u) != 0 || ver[6] != '.' ||
            ver[5] < '0' || ver[5] > '9' || ver[7] < '0' || ver[7] > '9') {
            return K93_HTTP_ERR_SYNTAX;
        }
        p->msg.http_major = ver[5] - '0';
        p->msg.http_minor = ver[7] - '0';
    } else {
        if (sl_len < 12u || memcmp(blk, "HTTP/", 5u) != 0 || blk[6] != '.' || blk[8] != ' ' ||
            blk[5] < '0' || blk[5] > '9' || blk[7] < '0' || blk[7] > '9') {
            return K93_HTTP_ERR_SYNTAX;
        }
        p->msg.http_major = blk[5] - '0';
        p->msg.http_minor = blk[7] - '0';

        if (blk[9] < '1' || blk[9] > '5' ||
            blk[10] < '0' || blk[10] > '9' ||
            blk[11] < '0' || blk[11] > '9') {
            return K93_HTTP_ERR_SYNTAX;
        }
        p->msg.status_code = (blk[9] - '0') * 100 + (blk[10] - '0') * 10 + (blk[11] - '0');
        if (sl_len > 12u && blk[12] != ' ') return K93_HTTP_ERR_SYNTAX;
        if (sl_len > 13u) {
            size_t rlen = sl_len - 13u;
            if (k93_http_has_ctl(blk + 13u, rlen, true)) {
                return K93_HTTP_ERR_SYNTAX;
            }
            if (rlen >= sizeof(p->msg.reason)) rlen = sizeof(p->msg.reason) - 1u;
            memcpy(p->msg.reason, blk + 13u, rlen);
            p->msg.reason[rlen] = '\0';
        }
    }

    /* Default keep-alive per HTTP version */
    p->msg.keep_alive = (p->msg.http_major > 1 || (p->msg.http_major == 1 && p->msg.http_minor >= 1));

    bool seen_cl = false;
    bool seen_te = false;
    bool te_seen_chunked = false;
    bool te_last_was_chunked = false;
    bool te_invalid = false;

    const char *cur = line_end;
    const char *blk_end = blk + blk_len;
    while (cur < blk_end) {
        if (cur + 2 <= blk_end && cur[0] == '\r' && cur[1] == '\n') {
            cur += 2;
        }
        if (cur >= blk_end) break;

        const char *next = cur;
        while (next + 1 < blk_end && !(next[0] == '\r' && next[1] == '\n')) {
            next++;
        }
        if (next + 1 < blk_end && next[0] == '\r' && next[1] == '\n') {
            /* line is [cur, next) */
        } else {
            next = blk_end;
        }

        size_t llen = (size_t)(next - cur);
        if (llen == 0u) break;

        const char *colon = (const char *)memchr(cur, ':', llen);
        if (!colon || colon == cur) return K93_HTTP_ERR_SYNTAX;

        size_t nlen = (size_t)(colon - cur);
        for (size_t i = 0u; i < nlen; i++) {
            unsigned char c = (unsigned char)cur[i];
            /* RFC 9110 token chars: reject whitespace & CTL in header field name */
            if (c <= 0x20u || c >= 0x7Fu) return K93_HTTP_ERR_SYNTAX;
        }

        const char *vstart = colon + 1;
        const char *vend = next;
        while (vstart < vend && (*vstart == ' ' || *vstart == '\t')) vstart++;
        while (vend > vstart && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;
        size_t vlen = (size_t)(vend - vstart);

        if (k93_http_has_ctl(vstart, vlen, true)) {
            return K93_HTTP_ERR_SYNTAX;
        }

        if (p->msg.header_count >= K93_HTTP_MAX_HEADERS) {
            return K93_HTTP_ERR_TOO_MANY_HDRS;
        }

        char *hname = k93_strndup_local(cur, nlen);
        char *hval = k93_strndup_local(vstart, vlen);
        if (!hname || !hval) {
            free(hname);
            free(hval);
            return K93_HTTP_ERR_OOM;
        }

        p->msg.headers[p->msg.header_count].name = hname;
        p->msg.headers[p->msg.header_count].value = hval;
        p->msg.header_count++;

        if (k93_strcasecmp_local(hname, "Content-Length") == 0) {
            uint64_t cl = 0u;
            if (!k93_parse_u64_decimal(hval, vlen, &cl) || cl > (uint64_t)INT64_MAX) {
                return K93_HTTP_ERR_SYNTAX;
            }
            if (seen_cl && p->msg.content_length != (int64_t)cl) {
                return K93_HTTP_ERR_SMUGGLING;
            }
            seen_cl = true;
            p->msg.content_length = (int64_t)cl;
        } else if (k93_strcasecmp_local(hname, "Transfer-Encoding") == 0) {
            seen_te = true;
            const char *tp = hval;
            size_t tok_count = 0u;
            while (*tp) {
                while (*tp == ' ' || *tp == '\t' || *tp == ',') tp++;
                if (*tp == '\0') break;
                const char *ts = tp;
                while (*tp && *tp != ',') tp++;
                const char *te = tp;
                while (te > ts && (te[-1] == ' ' || te[-1] == '\t')) te--;
                size_t tlen = (size_t)(te - ts);
                if (tlen == 0u) {
                    te_invalid = true;
                    break;
                }
                tok_count++;
                bool is_ch = (tlen == 7u && k93_strncasecmp_local(ts, "chunked", 7u) == 0);
                if (is_ch) {
                    if (te_seen_chunked) {
                        te_invalid = true; /* duplicate chunked */
                        break;
                    }
                    te_seen_chunked = true;
                    te_last_was_chunked = true;
                } else {
                    if (te_seen_chunked) {
                        te_invalid = true; /* chunked must be final coding */
                        break;
                    }
                    te_last_was_chunked = false;
                }
            }
            if (tok_count == 0u) {
                te_invalid = true;
            }
        } else if (k93_strcasecmp_local(hname, "Connection") == 0) {
            if (k93_http_header_contains_token(hval, "close")) {
                p->msg.keep_alive = false;
            } else if (k93_http_header_contains_token(hval, "keep-alive")) {
                p->msg.keep_alive = true;
            }
        }

        cur = next;
    }

    /* RFC 9112 §6.3: reject messages with both Transfer-Encoding and Content-Length,
     * duplicate/non-final chunked TE, or requests with non-chunked TE. */
    if (seen_te && seen_cl) {
        return K93_HTTP_ERR_SMUGGLING;
    }
    if (te_invalid) {
        return K93_HTTP_ERR_SMUGGLING;
    }
    if (seen_te) {
        if (te_last_was_chunked) {
            p->msg.is_chunked = true;
        } else if (p->is_request) {
            return K93_HTTP_ERR_SMUGGLING;
        }
    }

    p->msg.headers_complete = true;

    /* RFC 9112 §6.3: 1xx, 204, and 304 responses NEVER have a message body,
     * even if Content-Length or Transfer-Encoding is present. */
    if (!p->is_request &&
        ((p->msg.status_code >= 100 && p->msg.status_code < 200) ||
         p->msg.status_code == 204 || p->msg.status_code == 304)) {
        p->msg.is_chunked = false;
        p->msg.message_complete = true;
        p->state = K93_HP_DONE;
    } else if (p->forbid_body) {
        p->msg.message_complete = true;
        p->state = K93_HP_DONE;
    } else if (p->msg.is_chunked) {
        p->state = K93_HP_BODY_CHUNK_SIZE;
    } else if (p->msg.content_length >= 0) {
        if ((uint64_t)p->msg.content_length > (uint64_t)p->max_body_bytes) {
            return K93_HTTP_ERR_BODY_TOO_BIG;
        }
        if (p->msg.content_length == 0) {
            p->msg.message_complete = true;
            p->state = K93_HP_DONE;
        } else {
            p->state = K93_HP_BODY_CL;
        }
    } else if (p->is_request) {
        p->msg.message_complete = true;
        p->state = K93_HP_DONE;
    } else {
        p->expect_body_eof = true;
        p->state = K93_HP_BODY_EOF;
    }

    return K93_HTTP_OK;
}

static int k93_emit_body(K93HTTPParser *p, const uint8_t *data, size_t len) {
    if (len == 0u) return K93_HTTP_OK;
    if (len > p->max_body_bytes - p->body_bytes_received) {
        return K93_HTTP_ERR_BODY_TOO_BIG;
    }
    p->body_bytes_received += len;
    if (p->on_body) {
        if (p->on_body(data, len, p->user_ctx) != 0) {
            return K93_HTTP_ERR_ABORTED;
        }
    }
    return K93_HTTP_OK;
}

static int k93_parse_hex_chunk_size(const char *line, size_t len, size_t *out_sz) {
    size_t pos = 0u;
    if (len == 0u) return K93_HTTP_ERR_CHUNK_SYNTAX;

    size_t val = 0u;
    size_t digits = 0u;
    while (pos < len) {
        unsigned char c = (unsigned char)line[pos];
        size_t d = 0u;
        if (c >= '0' && c <= '9') d = (size_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (size_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (size_t)(c - 'A' + 10);
        else break;

        if (val > (SIZE_MAX >> 4)) {
            return K93_HTTP_ERR_CHUNK_OVERFLOW;
        }
        val = (val << 4) | d;
        digits++;
        pos++;
    }
    if (digits == 0u) return K93_HTTP_ERR_CHUNK_SYNTAX;

    while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    /* Only optional chunk extension ';' allowed after hex digits */
    if (pos < len && line[pos] != ';') {
        return K93_HTTP_ERR_CHUNK_SYNTAX;
    }

    *out_sz = val;
    return K93_HTTP_OK;
}

int k93_http_parser_feed(K93HTTPParser *p,
                         const uint8_t *data,
                         size_t len,
                         size_t *out_consumed) {
    if (out_consumed) *out_consumed = 0u;
    if (!p || (!data && len > 0u)) return K93_HTTP_ERR_INVALID_ARG;
    if (p->state == K93_HP_DONE) return K93_HTTP_OK;
    if (p->state == K93_HP_ERROR) return K93_HTTP_ERR_SYNTAX;

    size_t pos = 0u;
    while (pos < len && p->state != K93_HP_DONE) {
        if (p->state == K93_HP_HEADERS) {
            /* Append byte-by-byte or chunked until \r\n\r\n so we never over-consume */
            if (p->hdr_len >= p->max_header_bytes) {
                p->state = K93_HP_ERROR;
                if (out_consumed) *out_consumed = pos;
                return K93_HTTP_ERR_HEADER_TOO_BIG;
            }
            if (p->hdr_len + 1u > p->hdr_cap) {
                size_t max_alloc = (p->max_header_bytes <= SIZE_MAX - 4u)
                                       ? (p->max_header_bytes + 4u)
                                       : SIZE_MAX;
                size_t new_cap = (p->hdr_cap == 0u) ? 1024u
                                                    : ((p->hdr_cap > max_alloc / 2u) ? max_alloc : p->hdr_cap * 2u);
                if (new_cap > max_alloc) new_cap = max_alloc;
                if (new_cap < p->hdr_len + 1u) new_cap = p->hdr_len + 1u;
                uint8_t *nb = (uint8_t *)realloc(p->hdr_buf, new_cap);
                if (!nb) {
                    p->state = K93_HP_ERROR;
                    return K93_HTTP_ERR_OOM;
                }
                p->hdr_buf = nb;
                p->hdr_cap = new_cap;
            }
            p->hdr_buf[p->hdr_len++] = data[pos++];

            if (p->hdr_len >= 4u &&
                p->hdr_buf[p->hdr_len - 4u] == '\r' &&
                p->hdr_buf[p->hdr_len - 3u] == '\n' &&
                p->hdr_buf[p->hdr_len - 2u] == '\r' &&
                p->hdr_buf[p->hdr_len - 1u] == '\n') {
                int rc = k93_http_parse_header_block(p, (const char *)p->hdr_buf, p->hdr_len - 4u);
                if (rc != K93_HTTP_OK) {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return rc;
                }
            }
        } else if (p->state == K93_HP_BODY_CL) {
            size_t want = (size_t)p->msg.content_length - p->body_bytes_received;
            size_t avail = len - pos;
            size_t take = (avail < want) ? avail : want;
            int rc = k93_emit_body(p, data + pos, take);
            if (rc != K93_HTTP_OK) {
                p->state = K93_HP_ERROR;
                if (out_consumed) *out_consumed = pos;
                return rc;
            }
            pos += take;
            if (p->body_bytes_received >= (size_t)p->msg.content_length) {
                p->msg.message_complete = true;
                p->state = K93_HP_DONE;
            }
        } else if (p->state == K93_HP_BODY_EOF) {
            size_t take = len - pos;
            int rc = k93_emit_body(p, data + pos, take);
            if (rc != K93_HTTP_OK) {
                p->state = K93_HP_ERROR;
                if (out_consumed) *out_consumed = pos;
                return rc;
            }
            pos += take;
        } else if (p->state == K93_HP_BODY_CHUNK_SIZE) {
            uint8_t ch = data[pos++];
            if (ch == '\n') {
                if (p->chunk_line_len == 0u || p->chunk_line[p->chunk_line_len - 1u] != '\r') {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_CHUNK_SYNTAX;
                }
                p->chunk_line_len--; /* strip CR */
                p->chunk_line[p->chunk_line_len] = '\0';

                size_t csz = 0u;
                int rc = k93_parse_hex_chunk_size(p->chunk_line, p->chunk_line_len, &csz);
                p->chunk_line_len = 0u;
                if (rc != K93_HTTP_OK) {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return rc;
                }
                if (csz > p->max_body_bytes - p->body_bytes_received) {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_BODY_TOO_BIG;
                }
                if (csz == 0u) {
                    p->state = K93_HP_BODY_CHUNK_TRAILERS;
                    p->chunk_line_len = 0u;
                    p->trailer_bytes = 0u;
                    p->trailer_prev_ch = 0u;
                } else {
                    p->chunk_remaining = csz;
                    p->state = K93_HP_BODY_CHUNK_DATA;
                }
            } else {
                if (p->chunk_line_len + 1u >= sizeof(p->chunk_line)) {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_CHUNK_OVERFLOW;
                }
                p->chunk_line[p->chunk_line_len++] = (char)ch;
            }
        } else if (p->state == K93_HP_BODY_CHUNK_DATA) {
            size_t avail = len - pos;
            size_t take = (avail < p->chunk_remaining) ? avail : p->chunk_remaining;
            int rc = k93_emit_body(p, data + pos, take);
            if (rc != K93_HTTP_OK) {
                p->state = K93_HP_ERROR;
                if (out_consumed) *out_consumed = pos;
                return rc;
            }
            pos += take;
            p->chunk_remaining -= take;
            if (p->chunk_remaining == 0u) {
                p->chunk_line_len = 0u;
                p->state = K93_HP_BODY_CHUNK_CRLF;
            }
        } else if (p->state == K93_HP_BODY_CHUNK_CRLF) {
            uint8_t ch = data[pos++];
            if (p->chunk_line_len == 0u) {
                if (ch != '\r') {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_CHUNK_SYNTAX;
                }
                p->chunk_line_len = 1u;
            } else {
                if (ch != '\n') {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_CHUNK_SYNTAX;
                }
                p->chunk_line_len = 0u;
                p->state = K93_HP_BODY_CHUNK_SIZE;
            }
        } else if (p->state == K93_HP_BODY_CHUNK_TRAILERS) {
            uint8_t ch = data[pos++];
            size_t max_tr = (p->max_header_bytes > 0u && p->max_header_bytes < 8192u)
                                ? p->max_header_bytes
                                : 8192u;
            if (p->trailer_bytes >= max_tr) {
                p->state = K93_HP_ERROR;
                if (out_consumed) *out_consumed = pos;
                return K93_HTTP_ERR_HEADER_TOO_BIG;
            }
            p->trailer_bytes++;

            if (ch == '\n') {
                if (p->chunk_line_len == 0u || p->trailer_prev_ch != '\r') {
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_CHUNK_SYNTAX;
                }
                if (p->chunk_line_len == 1u) {
                    /* Empty trailer line (\r\n) -> chunked body complete */
                    p->chunk_line_len = 0u;
                    p->trailer_prev_ch = 0u;
                    p->msg.message_complete = true;
                    p->state = K93_HP_DONE;
                } else {
                    /* Non-empty trailer header line ended cleanly with \r\n */
                    p->chunk_line_len = 0u;
                    p->trailer_prev_ch = 0u;
                }
            } else {
                if (p->trailer_prev_ch == '\r') {
                    /* Bare CR inside trailer line */
                    p->state = K93_HP_ERROR;
                    if (out_consumed) *out_consumed = pos;
                    return K93_HTTP_ERR_CHUNK_SYNTAX;
                }
                p->trailer_prev_ch = ch;
                p->chunk_line_len++;
            }
        }
    }

    if (out_consumed) *out_consumed = pos;
    return (p->state == K93_HP_DONE) ? K93_HTTP_OK : K93_HTTP_INCOMPLETE;
}

int k93_http_parser_finish_eof(K93HTTPParser *p) {
    if (!p) return K93_HTTP_ERR_INVALID_ARG;
    if (p->state == K93_HP_DONE) return K93_HTTP_OK;
    if (p->state == K93_HP_BODY_EOF) {
        p->msg.message_complete = true;
        p->state = K93_HP_DONE;
        return K93_HTTP_OK;
    }
    return K93_HTTP_ERR_SYNTAX;
}

/* ---------------- Range Parser ---------------- */

int k93_http_parse_range(const char *range_header,
                         int64_t total_size,
                         K93HTTPRange *out_range) {
    if (!range_header || total_size <= 0 || !out_range) return K93_HTTP_ERR_INVALID_ARG;
    memset(out_range, 0, sizeof(*out_range));

    const char *p = range_header;
    while (*p == ' ' || *p == '\t') p++;
    if (k93_strncasecmp_local(p, "bytes=", 6u) != 0) return K93_HTTP_ERR_SYNTAX;
    p += 6;

    /* Reject multi-range for single-range parser simplicity or take first? Let's reject ',' cleanly */
    if (strchr(p, ',') != NULL) return K93_HTTP_ERR_SYNTAX;

    const char *dash = strchr(p, '-');
    if (!dash) return K93_HTTP_ERR_SYNTAX;

    size_t start_len = (size_t)(dash - p);
    const char *end_str = dash + 1;
    size_t end_len = strlen(end_str);
    while (end_len > 0u && (end_str[end_len - 1u] == ' ' || end_str[end_len - 1u] == '\t')) {
        end_len--;
    }

    if (start_len == 0u && end_len == 0u) return K93_HTTP_ERR_SYNTAX;

    if (start_len == 0u) {
        /* Suffix range: bytes=-N */
        uint64_t suffix = 0u;
        if (!k93_parse_u64_decimal(end_str, end_len, &suffix) || suffix == 0u) {
            return K93_HTTP_ERR_SYNTAX;
        }
        int64_t start = ((uint64_t)total_size > suffix) ? (total_size - (int64_t)suffix) : 0;
        out_range->start = start;
        out_range->end = total_size - 1;
        out_range->valid = true;
        return K93_HTTP_OK;
    }

    uint64_t start_u = 0u;
    if (!k93_parse_u64_decimal(p, start_len, &start_u) || start_u >= (uint64_t)total_size) {
        return K93_HTTP_ERR_SYNTAX;
    }

    int64_t end_val = total_size - 1;
    if (end_len > 0u) {
        uint64_t end_u = 0u;
        if (!k93_parse_u64_decimal(end_str, end_len, &end_u) || end_u < start_u) {
            return K93_HTTP_ERR_SYNTAX;
        }
        if (end_u >= (uint64_t)total_size) {
            end_val = total_size - 1;
        } else {
            end_val = (int64_t)end_u;
        }
    }

    out_range->start = (int64_t)start_u;
    out_range->end = end_val;
    out_range->valid = true;
    return K93_HTTP_OK;
}

/* ---------------- URL Parser & Percent Codec ---------------- */

int k93_url_parse(const char *url_str, K93URL *out_url) {
    if (!url_str || !out_url) return K93_HTTP_ERR_INVALID_ARG;
    memset(out_url, 0, sizeof(*out_url));

    /* Reject CTLs, whitespace, and DEL anywhere in URL (prevents request-line/CRLF injection) */
    for (const char *scan = url_str; *scan != '\0'; scan++) {
        unsigned char c = (unsigned char)*scan;
        if (c < 0x21u || c == 0x7Fu) {
            return K93_HTTP_ERR_SYNTAX;
        }
    }

    const char *sep = strstr(url_str, "://");
    if (!sep || sep == url_str) return K93_HTTP_ERR_SYNTAX;

    size_t slen = (size_t)(sep - url_str);
    if (slen >= sizeof(out_url->scheme)) return K93_HTTP_ERR_SYNTAX;
    for (size_t i = 0u; i < slen; i++) {
        unsigned char c = (unsigned char)url_str[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) {
            return K93_HTTP_ERR_SYNTAX;
        }
        out_url->scheme[i] = (char)k93_ascii_tolower(c);
    }
    out_url->scheme[slen] = '\0';

    if (strcmp(out_url->scheme, "https") == 0 || strcmp(out_url->scheme, "wss") == 0) {
        out_url->port = 443u;
        out_url->is_tls = true;
    } else if (strcmp(out_url->scheme, "http") == 0 || strcmp(out_url->scheme, "ws") == 0) {
        out_url->port = 80u;
    } else if (strcmp(out_url->scheme, "mqtts") == 0) {
        out_url->port = 8883u;
        out_url->is_tls = true;
    } else if (strcmp(out_url->scheme, "mqtt") == 0) {
        out_url->port = 1883u;
    } else if (strcmp(out_url->scheme, "rtsp") == 0) {
        out_url->port = 554u;
    }

    const char *auth_start = sep + 3;
    const char *auth_end = auth_start;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') {
        auth_end++;
    }
    if (auth_end == auth_start) return K93_HTTP_ERR_SYNTAX;

    /* Optional userinfo@ */
    const char *host_start = auth_start;
    const char *at = (const char *)memchr(auth_start, '@', (size_t)(auth_end - auth_start));
    if (at) {
        size_t ulen = (size_t)(at - auth_start);
        if (ulen >= sizeof(out_url->userinfo)) return K93_HTTP_ERR_SYNTAX;
        memcpy(out_url->userinfo, auth_start, ulen);
        out_url->userinfo[ulen] = '\0';
        host_start = at + 1;
    }

    const char *port_sep = NULL;
    const char *host_end = auth_end;
    if (host_start < auth_end && *host_start == '[') {
        /* IPv6 literal */
        out_url->is_ipv6 = true;
        const char *rb = (const char *)memchr(host_start + 1, ']', (size_t)(auth_end - host_start - 1));
        if (!rb) return K93_HTTP_ERR_SYNTAX;
        size_t hlen = (size_t)(rb - (host_start + 1));
        if (hlen == 0u || hlen >= sizeof(out_url->host)) return K93_HTTP_ERR_SYNTAX;
        memcpy(out_url->host, host_start + 1, hlen);
        out_url->host[hlen] = '\0';
        if (rb + 1 < auth_end) {
            if (rb[1] != ':') return K93_HTTP_ERR_SYNTAX;
            port_sep = rb + 1;
        }
    } else {
        port_sep = (const char *)memchr(host_start, ':', (size_t)(auth_end - host_start));
        if (port_sep) host_end = port_sep;
        size_t hlen = (size_t)(host_end - host_start);
        if (hlen == 0u || hlen >= sizeof(out_url->host)) return K93_HTTP_ERR_SYNTAX;
        memcpy(out_url->host, host_start, hlen);
        out_url->host[hlen] = '\0';
    }

    if (port_sep) {
        const char *pstr = port_sep + 1;
        size_t plen = (size_t)(auth_end - pstr);
        uint64_t pval = 0u;
        if (!k93_parse_u64_decimal(pstr, plen, &pval) || pval == 0u || pval > 65535u) {
            return K93_HTTP_ERR_SYNTAX;
        }
        out_url->port = (uint16_t)pval;
        out_url->has_explicit_port = true;
    }

    /* Path, query, fragment */
    const char *cur = auth_end;
    const char *q = strchr(cur, '?');
    const char *f = strchr(cur, '#');
    if (f && q && f < q) q = NULL;

    const char *path_end = q ? q : (f ? f : cur + strlen(cur));
    if (cur < path_end) {
        size_t plen = (size_t)(path_end - cur);
        if (plen >= sizeof(out_url->path)) return K93_HTTP_ERR_HEADER_TOO_BIG;
        memcpy(out_url->path, cur, plen);
        out_url->path[plen] = '\0';
    } else {
        out_url->path[0] = '/';
        out_url->path[1] = '\0';
    }

    if (q) {
        const char *qend = f ? f : q + strlen(q);
        size_t qlen = (size_t)(qend - (q + 1));
        if (qlen >= sizeof(out_url->query)) return K93_HTTP_ERR_HEADER_TOO_BIG;
        memcpy(out_url->query, q + 1, qlen);
        out_url->query[qlen] = '\0';
    }

    if (f) {
        size_t flen = strlen(f + 1);
        if (flen >= sizeof(out_url->fragment)) return K93_HTTP_ERR_HEADER_TOO_BIG;
        memcpy(out_url->fragment, f + 1, flen);
        out_url->fragment[flen] = '\0';
    }

    return K93_HTTP_OK;
}

static int k93_hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

int k93_url_encode(const char *in, size_t in_len, char *out, size_t out_cap) {
    static const char hex[] = "0123456789ABCDEF";
    if ((!in && in_len > 0u) || !out || out_cap == 0u) return -1;

    size_t pos = 0u;
    for (size_t i = 0u; i < in_len; i++) {
        unsigned char c = (unsigned char)in[i];
        bool unreserved = (c >= 'A' && c <= 'Z') ||
                          (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') ||
                          c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            if (pos + 2u > out_cap) return -1;
            out[pos++] = (char)c;
        } else {
            if (pos + 4u > out_cap) return -1;
            out[pos++] = '%';
            out[pos++] = hex[(c >> 4) & 0x0Fu];
            out[pos++] = hex[c & 0x0Fu];
        }
    }
    out[pos] = '\0';
    return (int)pos;
}

int k93_url_decode(const char *in, size_t in_len, char *out, size_t out_cap, bool plus_as_space) {
    if ((!in && in_len > 0u) || !out || out_cap == 0u) return -1;

    size_t pos = 0u;
    for (size_t i = 0u; i < in_len; i++) {
        if (pos + 2u > out_cap) return -1;
        unsigned char c = (unsigned char)in[i];
        if (c == '%') {
            if (in_len - i <= 2u) return -1;
            int hi = k93_hex_val((unsigned char)in[i + 1u]);
            int lo = k93_hex_val((unsigned char)in[i + 2u]);
            if (hi < 0 || lo < 0) return -1;
            out[pos++] = (char)((hi << 4) | lo);
            i += 2u;
        } else if (plus_as_space && c == '+') {
            out[pos++] = ' ';
        } else {
            out[pos++] = (char)c;
        }
    }
    out[pos] = '\0';
    return (int)pos;
}

/* ---------------- Gzip & Deflate Decompression via miniz ---------------- */

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t max_out;
    bool bomb_hit;
    bool oom;
    mz_ulong crc;
    bool track_crc;
} k93_inflate_ctx_t;

static int k93_inflate_put_cb(const void *pBuf, int len, void *pUser) {
    k93_inflate_ctx_t *ctx = (k93_inflate_ctx_t *)pUser;
    if (!ctx || len < 0) return 0;
    if (len == 0) return 1;

    size_t ulen = (size_t)len;
    if (ulen > ctx->max_out || ctx->len > ctx->max_out - ulen) {
        ctx->bomb_hit = true;
        return 0; /* Immediately abort zip bomb */
    }

    size_t need = ctx->len + ulen + 1u;
    if (need > ctx->cap) {
        size_t new_cap = (ctx->cap == 0u) ? 4096u : ctx->cap;
        while (new_cap < need) {
            if (new_cap > (ctx->max_out + 1u) / 2u) {
                new_cap = ctx->max_out + 1u;
                break;
            }
            new_cap *= 2u;
        }
        if (new_cap < need) new_cap = need;
        uint8_t *nb = (uint8_t *)realloc(ctx->buf, new_cap);
        if (!nb) {
            ctx->oom = true;
            return 0;
        }
        ctx->buf = nb;
        ctx->cap = new_cap;
    }

    memcpy(ctx->buf + ctx->len, pBuf, ulen);
    ctx->len += ulen;
    ctx->buf[ctx->len] = '\0';

    if (ctx->track_crc) {
        ctx->crc = mz_crc32(ctx->crc, (const unsigned char *)pBuf, ulen);
    }
    return 1;
}

int k93_http_decompress_deflate(const uint8_t *in,
                                size_t in_len,
                                bool zlib_wrapped,
                                size_t max_out_bytes,
                                uint8_t **out,
                                size_t *out_len) {
    if (!in || in_len == 0u || max_out_bytes == 0u || max_out_bytes >= SIZE_MAX || !out || !out_len) {
        return K93_HTTP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *out_len = 0u;

    k93_inflate_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.max_out = max_out_bytes;

    size_t consumed = in_len;
    int flags = zlib_wrapped ? (TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32) : 0;
    int ok = tinfl_decompress_mem_to_callback(in, &consumed, k93_inflate_put_cb, &ctx, flags);
    if (ok != 1) {
        free(ctx.buf);
        if (ctx.bomb_hit) return K93_HTTP_ERR_BOMB_LIMIT;
        if (ctx.oom || ok < 0) return K93_HTTP_ERR_OOM;
        return K93_HTTP_ERR_DECOMPRESS;
    }

    if (!ctx.buf) {
        ctx.buf = (uint8_t *)calloc(1u, 1u);
        if (!ctx.buf) return K93_HTTP_ERR_OOM;
    }
    *out = ctx.buf;
    *out_len = ctx.len;
    return K93_HTTP_OK;
}

int k93_http_decompress_gzip(const uint8_t *in,
                             size_t in_len,
                             size_t max_out_bytes,
                             uint8_t **out,
                             size_t *out_len) {
    if (!in || max_out_bytes == 0u || max_out_bytes >= SIZE_MAX || !out || !out_len) {
        return K93_HTTP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *out_len = 0u;

    /* RFC 1952 minimum gzip frame: 10-byte header + 8-byte trailer */
    if (in_len < 18u || in[0] != 0x1Fu || in[1] != 0x8Bu || in[2] != 0x08u) {
        return K93_HTTP_ERR_DECOMPRESS;
    }
    uint8_t flg = in[3];
    if ((flg & 0xE0u) != 0u) return K93_HTTP_ERR_DECOMPRESS; /* reserved flags */

    size_t pos = 10u;
    if (flg & 0x04u) { /* FEXTRA */
        if (pos + 2u > in_len - 8u) return K93_HTTP_ERR_DECOMPRESS;
        size_t xlen = (size_t)in[pos] | ((size_t)in[pos + 1u] << 8);
        pos += 2u;
        if (xlen > (in_len - 8u) - pos) return K93_HTTP_ERR_DECOMPRESS;
        pos += xlen;
    }
    if (flg & 0x08u) { /* FNAME */
        while (pos < in_len - 8u && in[pos] != 0u) pos++;
        if (pos >= in_len - 8u) return K93_HTTP_ERR_DECOMPRESS;
        pos++;
    }
    if (flg & 0x10u) { /* FCOMMENT */
        while (pos < in_len - 8u && in[pos] != 0u) pos++;
        if (pos >= in_len - 8u) return K93_HTTP_ERR_DECOMPRESS;
        pos++;
    }
    if (flg & 0x02u) { /* FHCRC */
        if (pos + 2u > in_len - 8u) return K93_HTTP_ERR_DECOMPRESS;
        pos += 2u;
    }

    size_t deflate_avail = (in_len - 8u) - pos;
    size_t consumed = deflate_avail;

    k93_inflate_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.max_out = max_out_bytes;
    ctx.crc = MZ_CRC32_INIT;
    ctx.track_crc = true;

    int ok = tinfl_decompress_mem_to_callback(in + pos, &consumed, k93_inflate_put_cb, &ctx, 0);
    if (ok != 1) {
        free(ctx.buf);
        if (ctx.bomb_hit) return K93_HTTP_ERR_BOMB_LIMIT;
        if (ctx.oom || ok < 0) return K93_HTTP_ERR_OOM;
        return K93_HTTP_ERR_DECOMPRESS;
    }

    /* Trailer immediately follows consumed deflate bytes */
    size_t tr_pos = pos + consumed;
    if (tr_pos + 8u > in_len) {
        free(ctx.buf);
        return K93_HTTP_ERR_DECOMPRESS;
    }
    uint32_t expected_crc = (uint32_t)in[tr_pos] |
                            ((uint32_t)in[tr_pos + 1u] << 8) |
                            ((uint32_t)in[tr_pos + 2u] << 16) |
                            ((uint32_t)in[tr_pos + 3u] << 24);
    uint32_t expected_isize = (uint32_t)in[tr_pos + 4u] |
                              ((uint32_t)in[tr_pos + 5u] << 8) |
                              ((uint32_t)in[tr_pos + 6u] << 16) |
                              ((uint32_t)in[tr_pos + 7u] << 24);

    if ((uint32_t)ctx.crc != expected_crc || (uint32_t)(ctx.len & 0xFFFFFFFFu) != expected_isize) {
        free(ctx.buf);
        return K93_HTTP_ERR_DECOMPRESS;
    }

    if (!ctx.buf) {
        ctx.buf = (uint8_t *)calloc(1u, 1u);
        if (!ctx.buf) return K93_HTTP_ERR_OOM;
    }
    *out = ctx.buf;
    *out_len = ctx.len;
    return K93_HTTP_OK;
}

/* ---------------- Streaming Multipart/Form-Data Parser ---------------- */

enum {
    K93_MP_PREAMBLE = 0,
    K93_MP_HEADERS  = 1,
    K93_MP_BODY     = 2,
    K93_MP_DONE     = 3,
    K93_MP_ERROR    = 4
};

static const char *k93_skip_to_next_param_semi(const char *p) {
    bool in_quote = false;
    while (*p) {
        if (in_quote) {
            if (*p == '\\' && p[1] != '\0') {
                p += 2;
                continue;
            }
            if (*p == '"') {
                in_quote = false;
            }
            p++;
            continue;
        }
        if (*p == '"') {
            in_quote = true;
            p++;
            continue;
        }
        if (*p == ';') {
            return p;
        }
        p++;
    }
    return p;
}

int k93_multipart_extract_boundary(const char *content_type,
                                   char *out_boundary,
                                   size_t out_cap) {
    if (!content_type || !out_boundary || out_cap < 2u) return K93_HTTP_ERR_INVALID_ARG;
    out_boundary[0] = '\0';

    const char *p = content_type;
    while (*p) {
        p = k93_skip_to_next_param_semi(p);
        if (*p == ';') p++;
        while (*p == ' ' || *p == '\t') p++;
        if (k93_strncasecmp_local(p, "boundary=", 9u) == 0) {
            p += 9;
            bool quoted = false;
            if (*p == '"') {
                quoted = true;
                p++;
            }
            const char *start = p;
            while (*p) {
                if (quoted && *p == '"') break;
                if (!quoted && (*p == ';' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) break;
                p++;
            }
            size_t blen = (size_t)(p - start);
            if (blen == 0u || blen >= out_cap) return K93_HTTP_ERR_SYNTAX;
            memcpy(out_boundary, start, blen);
            out_boundary[blen] = '\0';
            return K93_HTTP_OK;
        }
    }
    return K93_HTTP_ERR_SYNTAX;
}

static void k93_mp_extract_param(const char *hdr, const char *key, char *out, size_t out_cap) {
    if (!hdr || !key || !out || out_cap == 0u) return;
    out[0] = '\0';
    size_t klen = strlen(key);
    const char *p = hdr;
    while (*p) {
        p = k93_skip_to_next_param_semi(p);
        if (*p == ';') p++;
        while (*p == ' ' || *p == '\t') p++;
        if (k93_strncasecmp_local(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1u;
            bool quoted = (*p == '"');
            if (quoted) p++;
            size_t pos = 0u;
            while (*p && pos + 1u < out_cap) {
                if (quoted && *p == '"') break;
                if (!quoted && (*p == ';' || *p == '\r' || *p == '\n')) break;
                if (quoted && *p == '\\' && p[1] != '\0') p++;
                out[pos++] = *p++;
            }
            out[pos] = '\0';
            return;
        }
    }
}

static const uint8_t *k93_memmem_local(const uint8_t *hay, size_t hlen,
                                       const uint8_t *ndl, size_t nlen) {
    if (nlen == 0u) return hay;
    if (hlen < nlen) return NULL;
    for (size_t i = 0u; i + nlen <= hlen; i++) {
        if (hay[i] == ndl[0] && memcmp(hay + i, ndl, nlen) == 0) {
            return hay + i;
        }
    }
    return NULL;
}

static void k93_mp_consume(K93MultipartParser *mp, size_t n) {
    if (n >= mp->buf_len) {
        mp->buf_len = 0u;
    } else if (n > 0u) {
        memmove(mp->buf, mp->buf + n, mp->buf_len - n);
        mp->buf_len -= n;
    }
}

int k93_multipart_init(K93MultipartParser *mp,
                       const char *boundary,
                       k93_mp_part_begin_cb on_begin,
                       k93_mp_part_data_cb on_data,
                       k93_mp_part_end_cb on_end,
                       void *user_ctx) {
    if (!mp || !boundary || boundary[0] == '\0') return K93_HTTP_ERR_INVALID_ARG;
    size_t blen = strlen(boundary);
    if (blen > 70u) return K93_HTTP_ERR_SYNTAX; /* RFC 2046 max boundary 70 chars */

    memset(mp, 0, sizeof(*mp));
    memcpy(mp->boundary, "--", 2u);
    memcpy(mp->boundary + 2u, boundary, blen + 1u);
    mp->boundary_len = blen + 2u;
    mp->state = K93_MP_PREAMBLE;
    mp->max_hdr_bytes = 8192u;
    mp->on_begin = on_begin;
    mp->on_data = on_data;
    mp->on_end = on_end;
    mp->user_ctx = user_ctx;
    return K93_HTTP_OK;
}

static int k93_mp_parse_part_headers(K93MultipartParser *mp, const char *hdr, size_t hlen) {
    mp->part_name[0] = '\0';
    mp->part_filename[0] = '\0';
    mp->part_content_type[0] = '\0';

    const char *cur = hdr;
    const char *end = hdr + hlen;
    while (cur < end) {
        const char *nl = cur;
        while (nl + 1 < end && !(nl[0] == '\r' && nl[1] == '\n')) nl++;
        bool found_crlf = (nl + 1 < end && nl[0] == '\r' && nl[1] == '\n');
        if (!found_crlf) {
            nl = end;
        }
        size_t llen = (size_t)(nl - cur);
        if (llen > 0u) {
            char line[512];
            size_t cpy = (llen < sizeof(line) - 1u) ? llen : (sizeof(line) - 1u);
            memcpy(line, cur, cpy);
            line[cpy] = '\0';

            if (k93_strncasecmp_local(line, "Content-Disposition:", 20u) == 0) {
                k93_mp_extract_param(line + 20, "name", mp->part_name, sizeof(mp->part_name));
                k93_mp_extract_param(line + 20, "filename", mp->part_filename, sizeof(mp->part_filename));
            } else if (k93_strncasecmp_local(line, "Content-Type:", 13u) == 0) {
                const char *v = line + 13;
                while (*v == ' ' || *v == '\t') v++;
                size_t vlen = strlen(v);
                while (vlen > 0u && (v[vlen - 1u] == ' ' || v[vlen - 1u] == '\t')) vlen--;
                if (vlen >= sizeof(mp->part_content_type)) {
                    vlen = sizeof(mp->part_content_type) - 1u;
                }
                memcpy(mp->part_content_type, v, vlen);
                mp->part_content_type[vlen] = '\0';
            }
        }
        if (found_crlf) cur = nl + 2;
        else break;
    }

    mp->in_part = true;
    if (mp->on_begin) {
        if (mp->on_begin(mp->part_name, mp->part_filename, mp->part_content_type, mp->user_ctx) != 0) {
            return K93_HTTP_ERR_ABORTED;
        }
    }
    return K93_HTTP_OK;
}

int k93_multipart_feed(K93MultipartParser *mp, const uint8_t *data, size_t len) {
    if (!mp || (!data && len > 0u)) return K93_HTTP_ERR_INVALID_ARG;
    if (mp->state == K93_MP_DONE) return K93_HTTP_OK;
    if (mp->state == K93_MP_ERROR) return K93_HTTP_ERR_SYNTAX;

    /* Feed in bounded chunks so mp->buf never grows unboundedly even if caller passes a huge buffer */
    size_t offset = 0u;
    while (offset < len && mp->state != K93_MP_DONE) {
        size_t chunk = len - offset;
        if (chunk > 4096u) chunk = 4096u;

        size_t need = mp->buf_len + chunk;
        if (need > mp->max_hdr_bytes + 8192u) {
            mp->state = K93_MP_ERROR;
            return K93_HTTP_ERR_HEADER_TOO_BIG;
        }
        if (need > mp->buf_cap) {
            size_t new_cap = (mp->buf_cap == 0u) ? 4096u : mp->buf_cap * 2u;
            while (new_cap < need) new_cap *= 2u;
            uint8_t *nb = (uint8_t *)realloc(mp->buf, new_cap);
            if (!nb) {
                mp->state = K93_MP_ERROR;
                return K93_HTTP_ERR_OOM;
            }
            mp->buf = nb;
            mp->buf_cap = new_cap;
        }
        memcpy(mp->buf + mp->buf_len, data + offset, chunk);
        mp->buf_len += chunk;
        offset += chunk;

        /* Process state machine as far as possible on buffered bytes */
        for (;;) {
            if (mp->state == K93_MP_PREAMBLE) {
                const uint8_t *found = k93_memmem_local(mp->buf, mp->buf_len,
                                                        (const uint8_t *)mp->boundary,
                                                        mp->boundary_len);
                if (!found) {
                    /* Keep only tail that could match partial boundary */
                    if (mp->buf_len > mp->boundary_len) {
                        k93_mp_consume(mp, mp->buf_len - mp->boundary_len);
                    }
                    break;
                }
                size_t after = (size_t)(found - mp->buf) + mp->boundary_len;
                if (after + 2u > mp->buf_len) {
                    k93_mp_consume(mp, (size_t)(found - mp->buf));
                    break;
                }
                if (mp->buf[after] == '-' && mp->buf[after + 1u] == '-') {
                    k93_mp_consume(mp, after + 2u);
                    mp->state = K93_MP_DONE;
                    mp->finished = true;
                    break;
                }
                if (mp->buf[after] == '\r' && mp->buf[after + 1u] == '\n') {
                    k93_mp_consume(mp, after + 2u);
                    mp->state = K93_MP_HEADERS;
                    continue;
                }
                mp->state = K93_MP_ERROR;
                return K93_HTTP_ERR_SYNTAX;
            } else if (mp->state == K93_MP_HEADERS) {
                if (mp->buf_len >= 2u && mp->buf[0] == '\r' && mp->buf[1] == '\n') {
                    /* Headerless part (--boundary\r\n\r\n) */
                    int rc = k93_mp_parse_part_headers(mp, "", 0u);
                    if (rc != K93_HTTP_OK) {
                        mp->state = K93_MP_ERROR;
                        return rc;
                    }
                    k93_mp_consume(mp, 2u);
                    mp->state = K93_MP_BODY;
                    continue;
                }
                const uint8_t crlfcrlf[4] = {'\r', '\n', '\r', '\n'};
                const uint8_t *hend = k93_memmem_local(mp->buf, mp->buf_len, crlfcrlf, 4u);
                if (!hend) {
                    if (mp->buf_len > mp->max_hdr_bytes) {
                        mp->state = K93_MP_ERROR;
                        return K93_HTTP_ERR_HEADER_TOO_BIG;
                    }
                    break;
                }
                size_t hlen = (size_t)(hend - mp->buf);
                int rc = k93_mp_parse_part_headers(mp, (const char *)mp->buf, hlen);
                if (rc != K93_HTTP_OK) {
                    mp->state = K93_MP_ERROR;
                    return rc;
                }
                k93_mp_consume(mp, hlen + 4u);
                mp->state = K93_MP_BODY;
                continue;
            } else if (mp->state == K93_MP_BODY) {
                /* Search for "\r\n--boundary" */
                uint8_t needle[132];
                needle[0] = '\r';
                needle[1] = '\n';
                memcpy(needle + 2u, mp->boundary, mp->boundary_len);
                size_t nlen = mp->boundary_len + 2u;

                const uint8_t *found = k93_memmem_local(mp->buf, mp->buf_len, needle, nlen);
                if (found) {
                    size_t data_len = (size_t)(found - mp->buf);
                    if (data_len > 0u && mp->on_data) {
                        if (mp->on_data(mp->buf, data_len, mp->user_ctx) != 0) {
                            mp->state = K93_MP_ERROR;
                            return K93_HTTP_ERR_ABORTED;
                        }
                    }
                    size_t after = data_len + nlen;
                    if (after + 2u > mp->buf_len) {
                        /* Emit payload up to boundary, wait for 2 bytes after boundary (-- or \r\n) */
                        k93_mp_consume(mp, data_len);
                        break;
                    }
                    if (mp->in_part && mp->on_end) {
                        if (mp->on_end(mp->user_ctx) != 0) {
                            mp->state = K93_MP_ERROR;
                            return K93_HTTP_ERR_ABORTED;
                        }
                    }
                    mp->in_part = false;
                    if (mp->buf[after] == '-' && mp->buf[after + 1u] == '-') {
                        k93_mp_consume(mp, after + 2u);
                        mp->state = K93_MP_DONE;
                        mp->finished = true;
                        break;
                    }
                    if (mp->buf[after] == '\r' && mp->buf[after + 1u] == '\n') {
                        k93_mp_consume(mp, after + 2u);
                        mp->state = K93_MP_HEADERS;
                        continue;
                    }
                    mp->state = K93_MP_ERROR;
                    return K93_HTTP_ERR_SYNTAX;
                } else {
                    /* Flush everything except last (nlen - 1) bytes so RAM stays O(1) */
                    if (mp->buf_len > nlen) {
                        size_t safe = mp->buf_len - nlen;
                        if (mp->on_data) {
                            if (mp->on_data(mp->buf, safe, mp->user_ctx) != 0) {
                                mp->state = K93_MP_ERROR;
                                return K93_HTTP_ERR_ABORTED;
                            }
                        }
                        k93_mp_consume(mp, safe);
                    }
                    break;
                }
            } else {
                break;
            }
        }
    }
    return (mp->state == K93_MP_DONE) ? K93_HTTP_OK : K93_HTTP_INCOMPLETE;
}

int k93_multipart_finish(K93MultipartParser *mp) {
    if (!mp) return K93_HTTP_ERR_INVALID_ARG;
    return mp->finished ? K93_HTTP_OK : K93_HTTP_ERR_SYNTAX;
}

void k93_multipart_free(K93MultipartParser *mp) {
    if (!mp) return;
    free(mp->buf);
    mp->buf = NULL;
    mp->buf_len = 0u;
    mp->buf_cap = 0u;
}

/* ---------------- HTTP Basic & Digest Auth Builders ---------------- */

int k93_http_build_basic_auth(const char *username,
                              const char *password,
                              char *out,
                              size_t out_cap) {
    if (!out || out_cap < 12u) return K93_HTTP_ERR_INVALID_ARG;
    const char *u = username ? username : "";
    const char *pw = password ? password : "";
    size_t ulen = strlen(u);
    size_t plen = strlen(pw);
    if (ulen > 1024u || plen > 1024u) return K93_HTTP_ERR_INVALID_ARG;
    if (memchr(u, ':', ulen) != NULL ||
        k93_http_has_ctl(u, ulen, false) ||
        k93_http_has_ctl(pw, plen, false)) {
        return K93_HTTP_ERR_INVALID_ARG;
    }

    size_t raw_len = ulen + 1u + plen;
    uint8_t *raw = (uint8_t *)malloc(raw_len + 1u);
    if (!raw) return K93_HTTP_ERR_OOM;
    memcpy(raw, u, ulen);
    raw[ulen] = ':';
    memcpy(raw + ulen + 1u, pw, plen);
    raw[raw_len] = '\0';

    memcpy(out, "Basic ", 6u);
    size_t b64_len = 0u;
    int rc = k93_base64_encode(raw, raw_len, out + 6u, out_cap - 6u, &b64_len);
    k93_http_secure_zero(raw, raw_len);
    free(raw);
    return (rc == 0) ? K93_HTTP_OK : K93_HTTP_ERR_INVALID_ARG;
}

int k93_http_parse_digest_challenge(const char *www_authenticate,
                                    K93DigestChallenge *out_challenge) {
    if (!www_authenticate || !out_challenge) return K93_HTTP_ERR_INVALID_ARG;
    memset(out_challenge, 0, sizeof(*out_challenge));

    const char *p = www_authenticate;
    while (*p == ' ' || *p == '\t') p++;
    if (k93_strncasecmp_local(p, "Digest", 6u) != 0 ||
        (p[6] != ' ' && p[6] != '\t')) {
        return K93_HTTP_ERR_SYNTAX;
    }
    p += 7;

    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (*p == '\0') break;

        const char *kstart = p;
        while (*p && *p != '=' && *p != ',' && *p != ' ' && *p != '\t') p++;
        size_t klen = (size_t)(p - kstart);
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '=' || klen == 0u) break;
        p++;
        while (*p == ' ' || *p == '\t') p++;

        char val[128];
        size_t vpos = 0u;
        if (*p == '"') {
            p++;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1] != '\0') p++;
                if (vpos + 1u < sizeof(val)) val[vpos++] = *p;
                p++;
            }
            if (*p == '"') p++;
        } else {
            while (*p && *p != ',' && *p != ' ' && *p != '\t') {
                if (vpos + 1u < sizeof(val)) val[vpos++] = *p;
                p++;
            }
        }
        val[vpos] = '\0';

        if (klen == 5u && k93_strncasecmp_local(kstart, "realm", 5u) == 0) {
            size_t cpy = (vpos < sizeof(out_challenge->realm) - 1u) ? vpos : (sizeof(out_challenge->realm) - 1u);
            memcpy(out_challenge->realm, val, cpy);
            out_challenge->realm[cpy] = '\0';
        } else if (klen == 5u && k93_strncasecmp_local(kstart, "nonce", 5u) == 0) {
            size_t cpy = (vpos < sizeof(out_challenge->nonce) - 1u) ? vpos : (sizeof(out_challenge->nonce) - 1u);
            memcpy(out_challenge->nonce, val, cpy);
            out_challenge->nonce[cpy] = '\0';
        } else if (klen == 6u && k93_strncasecmp_local(kstart, "opaque", 6u) == 0) {
            size_t cpy = (vpos < sizeof(out_challenge->opaque) - 1u) ? vpos : (sizeof(out_challenge->opaque) - 1u);
            memcpy(out_challenge->opaque, val, cpy);
            out_challenge->opaque[cpy] = '\0';
        } else if (klen == 3u && k93_strncasecmp_local(kstart, "qop", 3u) == 0) {
            size_t cpy = (vpos < sizeof(out_challenge->qop) - 1u) ? vpos : (sizeof(out_challenge->qop) - 1u);
            memcpy(out_challenge->qop, val, cpy);
            out_challenge->qop[cpy] = '\0';
        } else if (klen == 9u && k93_strncasecmp_local(kstart, "algorithm", 9u) == 0) {
            size_t cpy = (vpos < sizeof(out_challenge->algorithm) - 1u) ? vpos : (sizeof(out_challenge->algorithm) - 1u);
            memcpy(out_challenge->algorithm, val, cpy);
            out_challenge->algorithm[cpy] = '\0';
        } else if (klen == 5u && k93_strncasecmp_local(kstart, "stale", 5u) == 0) {
            out_challenge->stale = (k93_strcasecmp_local(val, "true") == 0);
        }
    }

    if (out_challenge->realm[0] == '\0' || out_challenge->nonce[0] == '\0') {
        return K93_HTTP_ERR_SYNTAX;
    }
    if (out_challenge->algorithm[0] == '\0') {
        snprintf(out_challenge->algorithm, sizeof(out_challenge->algorithm), "MD5");
    }
    return K93_HTTP_OK;
}

static void k93_digest_hash_hex(bool use_sha256, const char *in, char out_hex[65]) {
    if (use_sha256) {
        uint8_t digest[K93_SHA256_DIGEST_LEN];
        k93_sha256(in, strlen(in), digest);
        (void)k93_hex_encode(digest, sizeof(digest), out_hex, 65u);
    } else {
        uint8_t digest[K93_MD5_DIGEST_LEN];
        k93_md5(in, strlen(in), digest);
        (void)k93_hex_encode(digest, sizeof(digest), out_hex, 65u);
    }
}

static bool k93_digest_append_str(char *out, size_t cap, size_t *pos, const char *s) {
    size_t slen = strlen(s);
    if (slen >= cap - *pos) return false;
    memcpy(out + *pos, s, slen);
    *pos += slen;
    out[*pos] = '\0';
    return true;
}

static bool k93_digest_append_quoted(char *out, size_t cap, size_t *pos, const char *s) {
    if (!k93_digest_append_str(out, cap, pos, "\"")) return false;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\') {
            if (*pos + 2u >= cap) return false;
            out[(*pos)++] = '\\';
            out[(*pos)++] = *p;
        } else {
            if (*pos + 1u >= cap) return false;
            out[(*pos)++] = *p;
        }
    }
    if (*pos + 1u >= cap) return false;
    out[(*pos)++] = '"';
    out[*pos] = '\0';
    return true;
}

int k93_http_build_digest_auth(const K93DigestChallenge *challenge,
                               const char *method,
                               const char *uri,
                               const char *username,
                               const char *password,
                               const char *cnonce,
                               uint32_t nc,
                               char *out,
                               size_t out_cap) {
    if (!challenge || !method || !uri || !username || !password || !out || out_cap < 64u) {
        return K93_HTTP_ERR_INVALID_ARG;
    }
    if (challenge->realm[0] == '\0' || challenge->nonce[0] == '\0') {
        return K93_HTTP_ERR_INVALID_ARG;
    }

    if (k93_http_has_ctl(method, strlen(method), false) ||
        k93_http_has_ctl(uri, strlen(uri), false) ||
        k93_http_has_ctl(username, strlen(username), false) ||
        k93_http_has_ctl(password, strlen(password), false) ||
        k93_http_has_ctl(challenge->realm, strlen(challenge->realm), false) ||
        k93_http_has_ctl(challenge->nonce, strlen(challenge->nonce), false) ||
        k93_http_has_ctl(challenge->opaque, strlen(challenge->opaque), false) ||
        k93_http_has_ctl(challenge->qop, strlen(challenge->qop), false) ||
        k93_http_has_ctl(challenge->algorithm, strlen(challenge->algorithm), false) ||
        (cnonce && k93_http_has_ctl(cnonce, strlen(cnonce), false))) {
        return K93_HTTP_ERR_INVALID_ARG;
    }

    /* Strict RFC 7616/2617 algorithm allowlist (prevent silent downgrade to MD5) */
    bool use_sha256 = false;
    bool is_sess = false;
    const char *alg = "MD5";
    if (challenge->algorithm[0] == '\0' || k93_strcasecmp_local(challenge->algorithm, "MD5") == 0) {
        alg = "MD5";
    } else if (k93_strcasecmp_local(challenge->algorithm, "MD5-sess") == 0) {
        alg = "MD5-sess";
        is_sess = true;
    } else if (k93_strcasecmp_local(challenge->algorithm, "SHA-256") == 0) {
        alg = "SHA-256";
        use_sha256 = true;
    } else if (k93_strcasecmp_local(challenge->algorithm, "SHA-256-sess") == 0) {
        alg = "SHA-256-sess";
        use_sha256 = true;
        is_sess = true;
    } else {
        return K93_HTTP_ERR_SYNTAX;
    }

    bool use_qop_auth = false;
    if (challenge->qop[0] != '\0') {
        if (!k93_http_header_contains_token(challenge->qop, "auth")) {
            return K93_HTTP_ERR_SYNTAX;
        }
        use_qop_auth = true;
    }

    char rand_cnonce[33];
    const char *eff_cnonce = NULL;
    if (cnonce && cnonce[0] != '\0') {
        eff_cnonce = cnonce;
    } else {
        uint8_t rbytes[16];
        if (k93_random_bytes(rbytes, sizeof(rbytes)) != 0 ||
            k93_hex_encode(rbytes, sizeof(rbytes), rand_cnonce, sizeof(rand_cnonce)) != 0) {
            return K93_HTTP_ERR_INVALID_ARG;
        }
        eff_cnonce = rand_cnonce;
    }

    uint32_t eff_nc = (nc == 0u) ? 1u : nc;
    char nc_str[16];
    snprintf(nc_str, sizeof(nc_str), "%08x", (unsigned int)eff_nc);

    /* HA1 = H(username:realm:password) */
    char a1_buf[512];
    int n1 = snprintf(a1_buf, sizeof(a1_buf), "%s:%s:%s", username, challenge->realm, password);
    if (n1 < 0 || (size_t)n1 >= sizeof(a1_buf)) {
        k93_http_secure_zero(a1_buf, sizeof(a1_buf));
        return K93_HTTP_ERR_INVALID_ARG;
    }
    char ha1[65];
    k93_digest_hash_hex(use_sha256, a1_buf, ha1);
    k93_http_secure_zero(a1_buf, sizeof(a1_buf));

    if (is_sess) {
        char sess_buf[384];
        int ns = snprintf(sess_buf, sizeof(sess_buf), "%s:%s:%s", ha1, challenge->nonce, eff_cnonce);
        if (ns < 0 || (size_t)ns >= sizeof(sess_buf)) {
            k93_http_secure_zero(sess_buf, sizeof(sess_buf));
            k93_http_secure_zero(ha1, sizeof(ha1));
            return K93_HTTP_ERR_INVALID_ARG;
        }
        k93_digest_hash_hex(use_sha256, sess_buf, ha1);
        k93_http_secure_zero(sess_buf, sizeof(sess_buf));
    }

    /* HA2 = H(method:uri) */
    char a2_buf[1280];
    int n2 = snprintf(a2_buf, sizeof(a2_buf), "%s:%s", method, uri);
    if (n2 < 0 || (size_t)n2 >= sizeof(a2_buf)) {
        k93_http_secure_zero(ha1, sizeof(ha1));
        return K93_HTTP_ERR_INVALID_ARG;
    }
    char ha2[65];
    k93_digest_hash_hex(use_sha256, a2_buf, ha2);

    /* response */
    char resp_in[512];
    int nr = 0;
    if (use_qop_auth) {
        nr = snprintf(resp_in, sizeof(resp_in), "%s:%s:%s:%s:auth:%s",
                      ha1, challenge->nonce, nc_str, eff_cnonce, ha2);
    } else {
        nr = snprintf(resp_in, sizeof(resp_in), "%s:%s:%s", ha1, challenge->nonce, ha2);
    }
    k93_http_secure_zero(ha1, sizeof(ha1));
    if (nr < 0 || (size_t)nr >= sizeof(resp_in)) {
        k93_http_secure_zero(resp_in, sizeof(resp_in));
        return K93_HTTP_ERR_INVALID_ARG;
    }
    char resp_hex[65];
    k93_digest_hash_hex(use_sha256, resp_in, resp_hex);
    k93_http_secure_zero(resp_in, sizeof(resp_in));

    size_t pos = 0u;
    out[0] = '\0';
    bool ok = k93_digest_append_str(out, out_cap, &pos, "Digest username=") &&
              k93_digest_append_quoted(out, out_cap, &pos, username) &&
              k93_digest_append_str(out, out_cap, &pos, ", realm=") &&
              k93_digest_append_quoted(out, out_cap, &pos, challenge->realm) &&
              k93_digest_append_str(out, out_cap, &pos, ", nonce=") &&
              k93_digest_append_quoted(out, out_cap, &pos, challenge->nonce) &&
              k93_digest_append_str(out, out_cap, &pos, ", uri=") &&
              k93_digest_append_quoted(out, out_cap, &pos, uri) &&
              k93_digest_append_str(out, out_cap, &pos, ", algorithm=") &&
              k93_digest_append_str(out, out_cap, &pos, alg);
    if (ok && use_qop_auth) {
        ok = k93_digest_append_str(out, out_cap, &pos, ", qop=auth, nc=") &&
             k93_digest_append_str(out, out_cap, &pos, nc_str) &&
             k93_digest_append_str(out, out_cap, &pos, ", cnonce=") &&
             k93_digest_append_quoted(out, out_cap, &pos, eff_cnonce);
    }
    if (ok) {
        ok = k93_digest_append_str(out, out_cap, &pos, ", response=") &&
             k93_digest_append_quoted(out, out_cap, &pos, resp_hex);
    }
    if (ok && challenge->opaque[0] != '\0') {
        ok = k93_digest_append_str(out, out_cap, &pos, ", opaque=") &&
             k93_digest_append_quoted(out, out_cap, &pos, challenge->opaque);
    }

    return ok ? K93_HTTP_OK : K93_HTTP_ERR_INVALID_ARG;
}
