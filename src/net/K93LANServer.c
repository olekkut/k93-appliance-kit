#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "net/K93LANServer.h"
#include "core/K93Crypto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define K93_SERVER_MAX_CONNS 16u

typedef struct {
    bool is_ws;
    char method[16];
    char pattern[256];
    k93_server_route_cb http_cb;
    k93_server_ws_cb ws_cb;
    void *user_ctx;
} K93ServerRoute;

struct K93LANServer {
    char bind_address[64];
    uint16_t cfg_port;
    uint16_t bound_port;
    size_t max_header_bytes;
    size_t max_body_bytes;
    uint32_t conn_timeout_ms;
    char bearer_token[256];
    size_t bearer_token_len;

    int listen_fd;
    int stop_pipe[2];
    bool running;
    bool thread_started;
    pthread_t accept_thread;
    pthread_mutex_t mu;
    pthread_cond_t active_cond;
    size_t active_conns;
    int client_fds[K93_SERVER_MAX_CONNS];

    K93ServerRoute routes[K93_SERVER_MAX_ROUTES];
    size_t route_count;
};

static void k93_srv_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) {
        *p++ = 0u;
    }
}

static uint64_t k93_srv_now_ms(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return 0u;
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)(tv.tv_usec / 1000);
}

static bool k93_srv_has_ctl(const char *s, bool allow_tab) {
    if (!s) return false;
    for (const char *p = s; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\r' || c == '\n' || c == 0x7Fu) return true;
        if (c < 0x20u && !(allow_tab && c == '\t')) return true;
    }
    return false;
}

static int k93_srv_strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        int ca = (a[i] >= 'A' && a[i] <= 'Z') ? (a[i] - 'A' + 'a') : (unsigned char)a[i];
        int cb = (b[i] >= 'A' && b[i] <= 'Z') ? (b[i] - 'A' + 'a') : (unsigned char)b[i];
        if (ca != cb || ca == 0 || cb == 0) return ca - cb;
    }
    return 0;
}

static void k93_srv_set_cloexec(int fd) {
#ifdef FD_CLOEXEC
    if (fd >= 0) {
        int fl = fcntl(fd, F_GETFD, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
    }
#else
    (void)fd;
#endif
}

static int k93_srv_tolower(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
    return c;
}

static int k93_srv_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = k93_srv_tolower((unsigned char)*a);
        int cb = k93_srv_tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return k93_srv_tolower((unsigned char)*a) - k93_srv_tolower((unsigned char)*b);
}

static int k93_srv_hex(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

/* ---------------- Strict Path Traversal Normalizer ---------------- */

static bool k93_path_has_bad_segment_or_chars(const char *s, size_t len) {
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\0' || c == '\\' || c < 0x20u || c == 0x7Fu) {
            return true;
        }
    }
    size_t pos = 0u;
    while (pos < len) {
        while (pos < len && s[pos] == '/') pos++;
        size_t seg_start = pos;
        while (pos < len && s[pos] != '/') pos++;
        size_t seg_len = pos - seg_start;
        if (seg_len == 2u && s[seg_start] == '.' && s[seg_start + 1u] == '.') {
            return true;
        }
    }
    return false;
}

static int k93_path_decode_pass(const char *in, size_t in_len, char *out, size_t out_cap, size_t *out_len) {
    size_t pos = 0u;
    for (size_t i = 0u; i < in_len; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '\\' || c < 0x20u || c == 0x7Fu) return -1;
        if (c == '%') {
            if (i + 2u >= in_len) return -1;
            int hi = k93_srv_hex((unsigned char)in[i + 1u]);
            int lo = k93_srv_hex((unsigned char)in[i + 2u]);
            if (hi < 0 || lo < 0) return -1;
            unsigned char dec = (unsigned char)((hi << 4) | lo);
            /* Reject encoded NUL, encoded backslash, encoded slash, or CTL chars */
            if (dec == 0u || dec == '\\' || dec == '/' || dec < 0x20u || dec == 0x7Fu) {
                return -1;
            }
            if (pos + 2u > out_cap) return -1;
            out[pos++] = (char)dec;
            i += 2u;
        } else {
            if (pos + 2u > out_cap) return -1;
            out[pos++] = (char)c;
        }
    }
    out[pos] = '\0';
    *out_len = pos;
    return 0;
}

int k93_url_sanitize_path(const char *raw_path, char *out_path, size_t out_cap) {
    if (!raw_path || !out_path || out_cap < 2u) return K93_SERVER_ERR_PATH_REJECTED;
    size_t rlen = strlen(raw_path);
    if (rlen == 0u || rlen >= 1024u || raw_path[0] != '/') {
        return K93_SERVER_ERR_PATH_REJECTED;
    }

    if (k93_path_has_bad_segment_or_chars(raw_path, rlen)) {
        return K93_SERVER_ERR_PATH_REJECTED;
    }

    /* Pass 1 percent-decode */
    char pass1[1024];
    size_t p1_len = 0u;
    if (k93_path_decode_pass(raw_path, rlen, pass1, sizeof(pass1), &p1_len) != 0) {
        return K93_SERVER_ERR_PATH_REJECTED;
    }
    if (k93_path_has_bad_segment_or_chars(pass1, p1_len)) {
        return K93_SERVER_ERR_PATH_REJECTED;
    }

    /* Iterative percent-decode check (up to 4 passes) to catch double/triple-encoded traversal */
    char cur_check[1024];
    memcpy(cur_check, pass1, p1_len + 1u);
    size_t cur_len = p1_len;
    for (int pass = 0; pass < 3 && memchr(cur_check, '%', cur_len) != NULL; pass++) {
        char next_check[1024];
        size_t next_len = 0u;
        if (k93_path_decode_pass(cur_check, cur_len, next_check, sizeof(next_check), &next_len) != 0) {
            return K93_SERVER_ERR_PATH_REJECTED;
        }
        if (k93_path_has_bad_segment_or_chars(next_check, next_len)) {
            return K93_SERVER_ERR_PATH_REJECTED;
        }
        memcpy(cur_check, next_check, next_len + 1u);
        cur_len = next_len;
    }

    /* Normalize into out_path: collapse duplicate '/' and '.' segments */
    size_t out_pos = 0u;
    size_t i = 0u;
    while (i < p1_len) {
        while (i < p1_len && pass1[i] == '/') i++;
        size_t seg_start = i;
        while (i < p1_len && pass1[i] != '/') i++;
        size_t seg_len = i - seg_start;
        if (seg_len == 0u) continue;
        if (seg_len == 1u && pass1[seg_start] == '.') continue;
        if (seg_len == 2u && pass1[seg_start] == '.' && pass1[seg_start + 1u] == '.') {
            return K93_SERVER_ERR_PATH_REJECTED;
        }
        if (out_pos + 1u + seg_len + 1u > out_cap) {
            return K93_SERVER_ERR_PATH_REJECTED;
        }
        out_path[out_pos++] = '/';
        memcpy(out_path + out_pos, pass1 + seg_start, seg_len);
        out_pos += seg_len;
    }

    if (out_pos == 0u) {
        out_path[0] = '/';
        out_path[1] = '\0';
    } else {
        out_path[out_pos] = '\0';
    }
    return K93_SERVER_OK;
}

/* ---------------- Server Config & Lifecycle ---------------- */

void k93_server_config_init(K93LANServerConfig *cfg, uint16_t port) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->bind_address = "127.0.0.1";
    cfg->port = port;
    cfg->max_header_bytes = K93_SERVER_DEFAULT_MAX_HEADER_BYTES;
    cfg->max_body_bytes = K93_SERVER_DEFAULT_MAX_BODY_BYTES;
    cfg->conn_timeout_ms = K93_SERVER_DEFAULT_TIMEOUT_MS;
}

K93LANServer *k93_server_create(const K93LANServerConfig *cfg) {
    K93LANServer *srv = (K93LANServer *)calloc(1u, sizeof(K93LANServer));
    if (!srv) return NULL;

    K93LANServerConfig local;
    if (cfg) {
        local = *cfg;
    } else {
        k93_server_config_init(&local, 0u);
    }

    const char *addr = (local.bind_address && local.bind_address[0] != '\0')
                           ? local.bind_address
                           : "0.0.0.0";
    size_t alen = strlen(addr);
    if (alen >= sizeof(srv->bind_address)) alen = sizeof(srv->bind_address) - 1u;
    memcpy(srv->bind_address, addr, alen);
    srv->bind_address[alen] = '\0';

    srv->cfg_port = local.port;
    srv->max_header_bytes = local.max_header_bytes ? local.max_header_bytes : K93_SERVER_DEFAULT_MAX_HEADER_BYTES;
    if (srv->max_header_bytes > SIZE_MAX - 8u) srv->max_header_bytes = SIZE_MAX - 8u;
    srv->max_body_bytes = local.max_body_bytes ? local.max_body_bytes : K93_SERVER_DEFAULT_MAX_BODY_BYTES;
    if (srv->max_body_bytes > SIZE_MAX - 2u) srv->max_body_bytes = SIZE_MAX - 2u;
    srv->conn_timeout_ms = local.conn_timeout_ms ? local.conn_timeout_ms : K93_SERVER_DEFAULT_TIMEOUT_MS;

    if (local.bearer_token && local.bearer_token[0] != '\0') {
        size_t tlen = strlen(local.bearer_token);
        if (tlen >= sizeof(srv->bearer_token)) {
            free(srv);
            return NULL;
        }
        memcpy(srv->bearer_token, local.bearer_token, tlen + 1u);
        srv->bearer_token_len = tlen;
    }

    srv->listen_fd = -1;
    srv->stop_pipe[0] = -1;
    srv->stop_pipe[1] = -1;
    for (size_t i = 0u; i < K93_SERVER_MAX_CONNS; i++) {
        srv->client_fds[i] = -1;
    }
    pthread_mutex_init(&srv->mu, NULL);
    pthread_cond_init(&srv->active_cond, NULL);
    return srv;
}

int k93_server_add_route(K93LANServer *srv,
                         const char *method,
                         const char *pattern,
                         k93_server_route_cb handler,
                         void *user_ctx) {
    if (!srv || !pattern || pattern[0] == '\0' || !handler) return K93_SERVER_ERR_INVALID_ARG;
    pthread_mutex_lock(&srv->mu);
    if (srv->route_count >= K93_SERVER_MAX_ROUTES) {
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_ROUTES_FULL;
    }
    K93ServerRoute *r = &srv->routes[srv->route_count++];
    memset(r, 0, sizeof(*r));
    r->is_ws = false;
    const char *m = (method && method[0] != '\0') ? method : "*";
    size_t mlen = strlen(m);
    if (mlen >= sizeof(r->method)) mlen = sizeof(r->method) - 1u;
    memcpy(r->method, m, mlen);
    r->method[mlen] = '\0';

    size_t plen = strlen(pattern);
    if (plen >= sizeof(r->pattern)) plen = sizeof(r->pattern) - 1u;
    memcpy(r->pattern, pattern, plen);
    r->pattern[plen] = '\0';

    r->http_cb = handler;
    r->user_ctx = user_ctx;
    pthread_mutex_unlock(&srv->mu);
    return K93_SERVER_OK;
}

int k93_server_add_ws_route(K93LANServer *srv,
                            const char *pattern,
                            k93_server_ws_cb handler,
                            void *user_ctx) {
    if (!srv || !pattern || pattern[0] == '\0' || !handler) return K93_SERVER_ERR_INVALID_ARG;
    pthread_mutex_lock(&srv->mu);
    if (srv->route_count >= K93_SERVER_MAX_ROUTES) {
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_ROUTES_FULL;
    }
    K93ServerRoute *r = &srv->routes[srv->route_count++];
    memset(r, 0, sizeof(*r));
    r->is_ws = true;
    memcpy(r->method, "GET", 4u);

    size_t plen = strlen(pattern);
    if (plen >= sizeof(r->pattern)) plen = sizeof(r->pattern) - 1u;
    memcpy(r->pattern, pattern, plen);
    r->pattern[plen] = '\0';

    r->ws_cb = handler;
    r->user_ctx = user_ctx;
    pthread_mutex_unlock(&srv->mu);
    return K93_SERVER_OK;
}

static bool k93_route_pattern_matches(const char *pattern, const char *path) {
    if (strcmp(pattern, "*") == 0 || strcmp(pattern, "/*") == 0) return true;
    size_t plen = strlen(pattern);
    if (plen > 0u && pattern[plen - 1u] == '*') {
        size_t prefix_len = plen - 1u;
        /* Trailing wildcard pattern matches prefix paths (including exact prefix without trailing slash) */
        if (strncmp(path, pattern, prefix_len) == 0) return true;
        if (prefix_len > 1u && pattern[prefix_len - 1u] == '/' &&
            strlen(path) == prefix_len - 1u &&
            strncmp(path, pattern, prefix_len - 1u) == 0) {
            return true;
        }
        return false;
    }
    return strcmp(pattern, path) == 0;
}

/* ---------------- Response Helpers ---------------- */

static const char *k93_http_reason_phrase(int code) {
    switch (code) {
        case 101: return "Switching Protocols";
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default:  return "OK";
    }
}

int k93_server_send_response(K93ServerResponse *res,
                             int status_code,
                             const char *content_type,
                             const char *extra_headers,
                             const void *body,
                             size_t body_len) {
    if (!res || !res->stream || res->headers_sent) return K93_SERVER_ERR_INVALID_ARG;
    if (body_len > 0u && !body) return K93_SERVER_ERR_INVALID_ARG;
    const char *ct = (content_type && content_type[0] != '\0') ? content_type : "application/octet-stream";
    if (k93_srv_has_ctl(ct, true)) return K93_SERVER_ERR_INVALID_ARG;

    char hdr[2048];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %lu\r\n"
                     "Connection: close\r\n"
                     "%s"
                     "\r\n",
                     status_code,
                     k93_http_reason_phrase(status_code),
                     ct,
                     (unsigned long)body_len,
                     extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr)) return K93_SERVER_ERR_INVALID_ARG;

    res->headers_sent = true;
    res->status_code = status_code;

    if (k93_stream_write_all(res->stream, hdr, (size_t)n) != K93_STREAM_OK) {
        return K93_SERVER_ERR_IO;
    }
    if (body && body_len > 0u) {
        if (k93_stream_write_all(res->stream, body, body_len) != K93_STREAM_OK) {
            return K93_SERVER_ERR_IO;
        }
    }
    return K93_SERVER_OK;
}

int k93_server_send_text(K93ServerResponse *res, int status_code, const char *text) {
    const char *s = text ? text : "";
    return k93_server_send_response(res, status_code, "text/plain; charset=utf-8", NULL, s, strlen(s));
}

int k93_server_send_json(K93ServerResponse *res, int status_code, const char *json) {
    const char *s = json ? json : "{}";
    return k93_server_send_response(res, status_code, "application/json; charset=utf-8", NULL, s, strlen(s));
}

int k93_server_begin_chunked(K93ServerResponse *res,
                             int status_code,
                             const char *content_type,
                             const char *extra_headers) {
    if (!res || !res->stream || res->headers_sent) return K93_SERVER_ERR_INVALID_ARG;
    const char *ct = (content_type && content_type[0] != '\0') ? content_type : "application/octet-stream";
    if (k93_srv_has_ctl(ct, true)) return K93_SERVER_ERR_INVALID_ARG;

    char hdr[2048];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Transfer-Encoding: chunked\r\n"
                     "Connection: close\r\n"
                     "%s"
                     "\r\n",
                     status_code,
                     k93_http_reason_phrase(status_code),
                     ct,
                     extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr)) return K93_SERVER_ERR_INVALID_ARG;

    res->headers_sent = true;
    res->chunked_active = true;
    res->status_code = status_code;
    return (k93_stream_write_all(res->stream, hdr, (size_t)n) == K93_STREAM_OK)
               ? K93_SERVER_OK
               : K93_SERVER_ERR_IO;
}

int k93_server_send_chunk(K93ServerResponse *res, const void *data, size_t len) {
    if (!res || !res->stream || !res->chunked_active) return K93_SERVER_ERR_INVALID_ARG;
    if (len == 0u) return K93_SERVER_OK;
    if (!data) return K93_SERVER_ERR_INVALID_ARG;

    char sz[32];
    int n = snprintf(sz, sizeof(sz), "%lx\r\n", (unsigned long)len);
    if (n <= 0) return K93_SERVER_ERR_INVALID_ARG;
    if (k93_stream_write_all(res->stream, sz, (size_t)n) != K93_STREAM_OK) return K93_SERVER_ERR_IO;
    if (k93_stream_write_all(res->stream, data, len) != K93_STREAM_OK) return K93_SERVER_ERR_IO;
    if (k93_stream_write_all(res->stream, "\r\n", 2u) != K93_STREAM_OK) return K93_SERVER_ERR_IO;
    return K93_SERVER_OK;
}

int k93_server_end_chunked(K93ServerResponse *res) {
    if (!res || !res->stream || !res->chunked_active) return K93_SERVER_ERR_INVALID_ARG;
    res->chunked_active = false;
    return (k93_stream_write_all(res->stream, "0\r\n\r\n", 5u) == K93_STREAM_OK)
               ? K93_SERVER_OK
               : K93_SERVER_ERR_IO;
}

int k93_server_begin_sse(K93ServerResponse *res, const char *extra_headers) {
    if (!res || !res->stream || res->headers_sent) return K93_SERVER_ERR_INVALID_ARG;
    char hdr[2048];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: text/event-stream\r\n"
                     "Cache-Control: no-cache\r\n"
                     "Connection: close\r\n"
                     "%s"
                     "\r\n",
                     extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr)) return K93_SERVER_ERR_INVALID_ARG;
    res->headers_sent = true;
    res->sse_active = true;
    res->status_code = 200;
    return (k93_stream_write_all(res->stream, hdr, (size_t)n) == K93_STREAM_OK)
               ? K93_SERVER_OK
               : K93_SERVER_ERR_IO;
}

int k93_server_send_sse_event(K93ServerResponse *res,
                              const char *event_name,
                              const char *event_id,
                              const char *data) {
    if (!res || !res->stream || !res->sse_active) return K93_SERVER_ERR_INVALID_ARG;
    if (event_name && event_name[0] != '\0') {
        if (k93_srv_has_ctl(event_name, false)) return K93_SERVER_ERR_INVALID_ARG;
        if (k93_stream_write_all(res->stream, "event: ", 7u) != K93_STREAM_OK ||
            k93_stream_write_all(res->stream, event_name, strlen(event_name)) != K93_STREAM_OK ||
            k93_stream_write_all(res->stream, "\n", 1u) != K93_STREAM_OK) {
            return K93_SERVER_ERR_IO;
        }
    }
    if (event_id && event_id[0] != '\0') {
        if (k93_srv_has_ctl(event_id, false)) return K93_SERVER_ERR_INVALID_ARG;
        if (k93_stream_write_all(res->stream, "id: ", 4u) != K93_STREAM_OK ||
            k93_stream_write_all(res->stream, event_id, strlen(event_id)) != K93_STREAM_OK ||
            k93_stream_write_all(res->stream, "\n", 1u) != K93_STREAM_OK) {
            return K93_SERVER_ERR_IO;
        }
    }
    const char *p = data ? data : "";
    for (;;) {
        const char *eol = p;
        while (*eol != '\0' && *eol != '\n' && *eol != '\r') eol++;
        size_t llen = (size_t)(eol - p);
        if (k93_stream_write_all(res->stream, "data: ", 6u) != K93_STREAM_OK ||
            (llen > 0u && k93_stream_write_all(res->stream, p, llen) != K93_STREAM_OK) ||
            k93_stream_write_all(res->stream, "\n", 1u) != K93_STREAM_OK) {
            return K93_SERVER_ERR_IO;
        }
        if (*eol == '\0') break;
        if (*eol == '\r' && eol[1] == '\n') {
            p = eol + 2;
        } else {
            p = eol + 1;
        }
    }
    return (k93_stream_write_all(res->stream, "\n", 1u) == K93_STREAM_OK)
               ? K93_SERVER_OK
               : K93_SERVER_ERR_IO;
}

/* ---------------- Loopback TLS 1.3 Proxy Helper ---------------- */

typedef struct {
    K93ServerResponse *res;
    bool use_chunked;
    bool io_failed;
} k93_proxy_ctx_t;

static int k93_proxy_body_cb(const uint8_t *data, size_t len, void *user_ctx) {
    k93_proxy_ctx_t *pctx = (k93_proxy_ctx_t *)user_ctx;
    if (!pctx || len == 0u) return 0;
    int rc = pctx->use_chunked
                 ? k93_server_send_chunk(pctx->res, data, len)
                 : ((k93_stream_write_all(pctx->res->stream, data, len) == K93_STREAM_OK)
                        ? K93_SERVER_OK
                        : K93_SERVER_ERR_IO);
    if (rc != K93_SERVER_OK) {
        pctx->io_failed = true;
        return 1;
    }
    return 0;
}

int k93_server_proxy_to_tls(K93ServerResponse *res,
                            const K93ServerRequest *req,
                            const char *upstream_url,
                            const K93TLSStreamConfig *tls_cfg) {
    if (!res || !res->stream || !upstream_url) return K93_SERVER_ERR_INVALID_ARG;

    K93URL url;
    if (k93_url_parse(upstream_url, &url) != K93_HTTP_OK ||
        (strcmp(url.scheme, "http") != 0 && strcmp(url.scheme, "https") != 0)) {
        (void)k93_server_send_text(res, 502, "Invalid upstream URL");
        return K93_SERVER_ERR_INVALID_ARG;
    }

    K93TLSStreamConfig cfg;
    if (tls_cfg) {
        cfg = *tls_cfg;
        cfg.use_tls = url.is_tls;
    } else {
        k93_tls_config_init(&cfg, url.is_tls);
    }

    K93TLSStream *up = NULL;
    if (k93_stream_connect(url.host, url.port, &cfg, &up) != K93_STREAM_OK || !up) {
        (void)k93_server_send_text(res, 502, "Upstream connection failed");
        return K93_SERVER_ERR_IO;
    }

    const char *method = (req && req->method && req->method[0]) ? req->method : "GET";
    if (k93_srv_has_ctl(method, false)) {
        k93_stream_close(up);
        (void)k93_server_send_text(res, 400, "Invalid method");
        return K93_SERVER_ERR_INVALID_ARG;
    }
    bool is_head = (k93_srv_strcasecmp(method, "HEAD") == 0);

    char target[2100];
    int tlen = 0;
    if (url.query[0] != '\0') {
        tlen = snprintf(target, sizeof(target), "%s?%s", url.path, url.query);
    } else {
        tlen = snprintf(target, sizeof(target), "%s", url.path);
    }
    if (tlen <= 0 || (size_t)tlen >= sizeof(target)) {
        k93_stream_close(up);
        (void)k93_server_send_text(res, 502, "Upstream target too long");
        return K93_SERVER_ERR_INVALID_ARG;
    }

    char host_hdr[300];
    int hlen = 0;
    if (url.is_ipv6) {
        if (url.has_explicit_port) {
            hlen = snprintf(host_hdr, sizeof(host_hdr), "[%s]:%u", url.host, (unsigned int)url.port);
        } else {
            hlen = snprintf(host_hdr, sizeof(host_hdr), "[%s]", url.host);
        }
    } else if (url.has_explicit_port) {
        hlen = snprintf(host_hdr, sizeof(host_hdr), "%s:%u", url.host, (unsigned int)url.port);
    } else {
        hlen = snprintf(host_hdr, sizeof(host_hdr), "%s", url.host);
    }
    if (hlen <= 0 || (size_t)hlen >= sizeof(host_hdr)) {
        k93_stream_close(up);
        (void)k93_server_send_text(res, 502, "Upstream host too long");
        return K93_SERVER_ERR_INVALID_ARG;
    }

    const char *range_hdr = (req && req->http) ? k93_http_get_header(req->http, "Range") : NULL;
    if (range_hdr && k93_srv_has_ctl(range_hdr, true)) {
        range_hdr = NULL;
    }

    char req_buf[4096];
    int rpos = snprintf(req_buf, sizeof(req_buf),
                        "%s %s HTTP/1.1\r\n"
                        "Host: %s\r\n",
                        method, target, host_hdr);
    if (rpos <= 0 || (size_t)rpos >= sizeof(req_buf)) {
        k93_stream_close(up);
        (void)k93_server_send_text(res, 502, "Upstream request too large");
        return K93_SERVER_ERR_IO;
    }
    size_t rlen = (size_t)rpos;
    if (range_hdr && range_hdr[0] != '\0') {
        int n = snprintf(req_buf + rlen, sizeof(req_buf) - rlen, "Range: %s\r\n", range_hdr);
        if (n <= 0 || (size_t)n >= sizeof(req_buf) - rlen) {
            k93_stream_close(up);
            (void)k93_server_send_text(res, 502, "Upstream request too large");
            return K93_SERVER_ERR_IO;
        }
        rlen += (size_t)n;
    }
    if (req && req->body && req->body_len > 0u) {
        int n = snprintf(req_buf + rlen, sizeof(req_buf) - rlen,
                         "Content-Length: %lu\r\n", (unsigned long)req->body_len);
        if (n <= 0 || (size_t)n >= sizeof(req_buf) - rlen) {
            k93_stream_close(up);
            (void)k93_server_send_text(res, 502, "Upstream request too large");
            return K93_SERVER_ERR_IO;
        }
        rlen += (size_t)n;
    }
    {
        int n = snprintf(req_buf + rlen, sizeof(req_buf) - rlen, "Connection: close\r\n\r\n");
        if (n <= 0 || (size_t)n >= sizeof(req_buf) - rlen) {
            k93_stream_close(up);
            (void)k93_server_send_text(res, 502, "Upstream request too large");
            return K93_SERVER_ERR_IO;
        }
        rlen += (size_t)n;
    }

    if (k93_stream_write_all(up, req_buf, rlen) != K93_STREAM_OK ||
        (req && req->body && req->body_len > 0u &&
         k93_stream_write_all(up, req->body, req->body_len) != K93_STREAM_OK)) {
        k93_stream_close(up);
        (void)k93_server_send_text(res, 502, "Upstream write failed");
        return K93_SERVER_ERR_IO;
    }

    k93_proxy_ctx_t pctx;
    pctx.res = res;
    pctx.use_chunked = false;
    pctx.io_failed = false;

    K93HTTPParser hp;
    k93_http_parser_init(&hp, false, k93_proxy_body_cb, &pctx);
    k93_http_parser_set_limits(&hp, 32u * 1024u, 256u * 1024u * 1024u);
    if (is_head) {
        hp.forbid_body = true;
    }

    uint8_t rbuf[16384];
    bool sent_hdr = false;
    int prc = K93_HTTP_INCOMPLETE;

    while (prc == K93_HTTP_INCOMPLETE) {
        ssize_t got = k93_stream_read(up, rbuf, sizeof(rbuf));
        if (got == 0) {
            prc = k93_http_parser_finish_eof(&hp);
            break;
        }
        if (got < 0) {
            prc = K93_HTTP_ERR_SYNTAX;
            break;
        }

        size_t offset = 0u;
        while (offset < (size_t)got && prc == K93_HTTP_INCOMPLETE) {
            if (!sent_hdr) {
                /* Feed 1 byte at a time until headers complete so we send response headers
                 * to the local client BEFORE body callback fires! */
                size_t consumed = 0u;
                prc = k93_http_parser_feed(&hp, rbuf + offset, 1u, &consumed);
                offset += (consumed > 0u ? consumed : 1u);
                if (hp.msg.headers_complete) {
                    const char *ct = k93_http_get_header(&hp.msg, "Content-Type");
                    const char *cr = k93_http_get_header(&hp.msg, "Content-Range");
                    const char *ar = k93_http_get_header(&hp.msg, "Accept-Ranges");
                    if (!ct || ct[0] == '\0' || strlen(ct) > 256u || k93_srv_has_ctl(ct, true)) {
                        ct = "application/octet-stream";
                    }
                    char extra[512];
                    extra[0] = '\0';
                    size_t epos = 0u;
                    if (cr && !k93_srv_has_ctl(cr, true) && strlen(cr) < 200u) {
                        int en = snprintf(extra + epos, sizeof(extra) - epos,
                                          "Content-Range: %s\r\n", cr);
                        if (en > 0 && (size_t)en < sizeof(extra) - epos) epos += (size_t)en;
                    }
                    if (ar && !k93_srv_has_ctl(ar, true) && strlen(ar) < 128u) {
                        int en = snprintf(extra + epos, sizeof(extra) - epos,
                                          "Accept-Ranges: %s\r\n", ar);
                        if (en > 0 && (size_t)en < sizeof(extra) - epos) epos += (size_t)en;
                    }

                    bool no_body = is_head ||
                                   (hp.msg.status_code >= 100 && hp.msg.status_code < 200) ||
                                   hp.msg.status_code == 204 || hp.msg.status_code == 304;
                    if (no_body || (!hp.msg.is_chunked && hp.msg.content_length >= 0)) {
                        char hdr[1024];
                        int hn = 0;
                        if (no_body && hp.msg.content_length < 0) {
                            hn = snprintf(hdr, sizeof(hdr),
                                          "HTTP/1.1 %d %s\r\n"
                                          "Content-Type: %s\r\n"
                                          "Connection: close\r\n"
                                          "%s\r\n",
                                          hp.msg.status_code,
                                          k93_http_reason_phrase(hp.msg.status_code),
                                          ct,
                                          extra);
                        } else {
                            hn = snprintf(hdr, sizeof(hdr),
                                          "HTTP/1.1 %d %s\r\n"
                                          "Content-Type: %s\r\n"
                                          "Content-Length: %lld\r\n"
                                          "Connection: close\r\n"
                                          "%s\r\n",
                                          hp.msg.status_code,
                                          k93_http_reason_phrase(hp.msg.status_code),
                                          ct,
                                          (long long)hp.msg.content_length,
                                          extra);
                        }
                        if (hn <= 0 || (size_t)hn >= sizeof(hdr)) {
                            pctx.io_failed = true;
                            prc = K93_HTTP_ERR_ABORTED;
                            break;
                        }
                        res->headers_sent = true;
                        res->status_code = hp.msg.status_code;
                        if (k93_stream_write_all(res->stream, hdr, (size_t)hn) != K93_STREAM_OK) {
                            pctx.io_failed = true;
                            prc = K93_HTTP_ERR_ABORTED;
                            break;
                        }
                        pctx.use_chunked = false;
                    } else {
                        pctx.use_chunked = true;
                        if (k93_server_begin_chunked(res, hp.msg.status_code, ct, extra) != K93_SERVER_OK) {
                            pctx.io_failed = true;
                            prc = K93_HTTP_ERR_ABORTED;
                            break;
                        }
                    }
                    sent_hdr = true;
                }
            } else {
                size_t consumed = 0u;
                prc = k93_http_parser_feed(&hp, rbuf + offset, (size_t)got - offset, &consumed);
                offset += consumed;
                if (consumed == 0u) break;
            }
        }
    }

    if (sent_hdr && pctx.use_chunked && !pctx.io_failed) {
        (void)k93_server_end_chunked(res);
    } else if (!sent_hdr && !res->headers_sent) {
        (void)k93_server_send_text(res, 502, "Upstream response error");
    }

    k93_http_parser_free(&hp);
    k93_stream_close(up);
    return (prc == K93_HTTP_OK && !pctx.io_failed) ? K93_SERVER_OK : K93_SERVER_ERR_IO;
}

/* ---------------- Connection Worker & Accept Loop ---------------- */

typedef struct {
    K93LANServer *srv;
    int client_fd;
    char remote_ip[64];
} k93_conn_arg_t;

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t max_bytes;
    bool overflow;
} k93_req_body_acc_t;

static int k93_req_body_cb(const uint8_t *data, size_t len, void *user_ctx) {
    k93_req_body_acc_t *acc = (k93_req_body_acc_t *)user_ctx;
    if (!acc || len == 0u) return 0;
    if (len > acc->max_bytes || acc->len > acc->max_bytes - len) {
        acc->overflow = true;
        return 1;
    }
    size_t max_alloc = (acc->max_bytes < SIZE_MAX) ? (acc->max_bytes + 1u) : SIZE_MAX;
    size_t need = acc->len + len + 1u;
    if (need > acc->cap) {
        size_t new_cap = (acc->cap == 0u)
                             ? (need < 1024u ? 1024u : need)
                             : ((acc->cap > max_alloc / 2u) ? max_alloc : acc->cap * 2u);
        if (new_cap < need) new_cap = need;
        if (new_cap > max_alloc) new_cap = max_alloc;
        uint8_t *nb = (uint8_t *)realloc(acc->buf, new_cap);
        if (!nb) return 1;
        acc->buf = nb;
        acc->cap = new_cap;
    }
    memcpy(acc->buf + acc->len, data, len);
    acc->len += len;
    acc->buf[acc->len] = '\0';
    return 0;
}

static bool k93_check_bearer_auth(const K93LANServer *srv, const K93HTTPMessage *msg) {
    if (srv->bearer_token_len == 0u) return true;
    const char *auth = k93_http_get_header(msg, "Authorization");
    if (!auth) return false;
    if (k93_srv_strncasecmp(auth, "Bearer ", 7u) != 0) {
        return false;
    }
    const char *tok = auth + 7;
    if (strlen(tok) != srv->bearer_token_len) return false;
    return k93_ct_memcmp(tok, srv->bearer_token, srv->bearer_token_len) == 0;
}

static void k93_srv_track_fd_locked(K93LANServer *srv, int fd) {
    for (size_t i = 0u; i < K93_SERVER_MAX_CONNS; i++) {
        if (srv->client_fds[i] < 0) {
            srv->client_fds[i] = fd;
            return;
        }
    }
}

static void k93_srv_untrack_fd_locked(K93LANServer *srv, int fd) {
    for (size_t i = 0u; i < K93_SERVER_MAX_CONNS; i++) {
        if (srv->client_fds[i] == fd) {
            srv->client_fds[i] = -1;
            return;
        }
    }
}

static void *k93_conn_worker(void *arg) {
    k93_conn_arg_t *ca = (k93_conn_arg_t *)arg;
    K93LANServer *srv = ca->srv;
    int fd = ca->client_fd;
    char remote_ip[64];
    memcpy(remote_ip, ca->remote_ip, sizeof(remote_ip));
    free(ca);

    K93TLSStream *stream = NULL;
    if (k93_stream_attach_fd(fd, true, srv->conn_timeout_ms, &stream) != K93_STREAM_OK || !stream) {
        close(fd);
        goto done;
    }

    k93_req_body_acc_t body_acc;
    memset(&body_acc, 0, sizeof(body_acc));
    body_acc.max_bytes = srv->max_body_bytes;

    K93HTTPParser hp;
    k93_http_parser_init(&hp, true, k93_req_body_cb, &body_acc);
    k93_http_parser_set_limits(&hp, srv->max_header_bytes, srv->max_body_bytes);

    K93ServerResponse res;
    memset(&res, 0, sizeof(res));
    res.stream = stream;

    uint8_t rbuf[4096];
    uint8_t leftover[4096];
    size_t leftover_len = 0u;
    int prc = K93_HTTP_INCOMPLETE;
    uint64_t req_deadline = k93_srv_now_ms() + (uint64_t)srv->conn_timeout_ms;
    while (prc == K93_HTTP_INCOMPLETE) {
        if (k93_srv_now_ms() > req_deadline) {
            prc = K93_HTTP_ERR_SYNTAX;
            break;
        }
        ssize_t got = k93_stream_read(stream, rbuf, sizeof(rbuf));
        if (got <= 0) break;
        size_t consumed = 0u;
        prc = k93_http_parser_feed(&hp, rbuf, (size_t)got, &consumed);
        if (prc == K93_HTTP_OK && consumed < (size_t)got) {
            leftover_len = (size_t)got - consumed;
            memcpy(leftover, rbuf + consumed, leftover_len);
        }
    }

    if (prc == K93_HTTP_ERR_HEADER_TOO_BIG || prc == K93_HTTP_ERR_TOO_MANY_HDRS) {
        (void)k93_server_send_text(&res, 431, "Request headers too large");
        goto cleanup;
    }
    if (prc == K93_HTTP_ERR_BODY_TOO_BIG || body_acc.overflow) {
        (void)k93_server_send_text(&res, 413, "Request body too large");
        goto cleanup;
    }
    if (prc != K93_HTTP_OK) {
        (void)k93_server_send_text(&res, 400, "Malformed HTTP request");
        goto cleanup;
    }

    /* Split target into path + query and sanitize path strictly */
    K93ServerRequest req;
    memset(&req, 0, sizeof(req));
    req.method = hp.msg.method;
    req.raw_target = hp.msg.target;
    req.http = &hp.msg;
    req.body = body_acc.buf;
    req.body_len = body_acc.len;
    memcpy(req.remote_ip, remote_ip, sizeof(req.remote_ip));

    const char *hash = strchr(hp.msg.target, '#');
    size_t target_eff_len = hash ? (size_t)(hash - hp.msg.target) : strlen(hp.msg.target);
    const char *qmark = (const char *)memchr(hp.msg.target, '?', target_eff_len);
    char raw_path[1024];
    if (qmark) {
        size_t plen = (size_t)(qmark - hp.msg.target);
        if (plen >= sizeof(raw_path)) {
            (void)k93_server_send_text(&res, 400, "Path too long");
            goto cleanup;
        }
        memcpy(raw_path, hp.msg.target, plen);
        raw_path[plen] = '\0';
        size_t qlen = target_eff_len - plen - 1u;
        if (qlen >= sizeof(req.query)) qlen = sizeof(req.query) - 1u;
        memcpy(req.query, qmark + 1, qlen);
        req.query[qlen] = '\0';
    } else {
        if (target_eff_len >= sizeof(raw_path)) {
            (void)k93_server_send_text(&res, 400, "Path too long");
            goto cleanup;
        }
        memcpy(raw_path, hp.msg.target, target_eff_len);
        raw_path[target_eff_len] = '\0';
    }

    if (k93_url_sanitize_path(raw_path, req.path, sizeof(req.path)) != K93_SERVER_OK) {
        (void)k93_server_send_text(&res, 400, "Rejected invalid path");
        goto cleanup;
    }

    /* Optional Bearer authentication */
    if (!k93_check_bearer_auth(srv, &hp.msg)) {
        (void)k93_server_send_response(&res, 401, "text/plain; charset=utf-8",
                                       "WWW-Authenticate: Bearer\r\n",
                                       "Unauthorized", 12u);
        goto cleanup;
    }

    /* Check for WebSocket upgrade */
    const char *upg = k93_http_get_header(&hp.msg, "Upgrade");
    const char *conn = k93_http_get_header(&hp.msg, "Connection");
    const char *ws_key = k93_http_get_header(&hp.msg, "Sec-WebSocket-Key");
    bool is_ws_req = (k93_srv_strcasecmp(hp.msg.method, "GET") == 0 &&
                      k93_http_header_contains_token(upg, "websocket") &&
                      k93_http_header_contains_token(conn, "upgrade") &&
                      ws_key && ws_key[0] != '\0');

    K93ServerRoute matched;
    bool found = false;
    pthread_mutex_lock(&srv->mu);
    for (size_t i = 0u; i < srv->route_count; i++) {
        const K93ServerRoute *r = &srv->routes[i];
        if (r->is_ws != is_ws_req) continue;
        if (!is_ws_req && strcmp(r->method, "*") != 0 &&
            k93_srv_strcasecmp(r->method, hp.msg.method) != 0) {
            continue;
        }
        if (k93_route_pattern_matches(r->pattern, req.path)) {
            matched = *r;
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&srv->mu);

    if (!found) {
        (void)k93_server_send_text(&res, 404, "Not Found");
        goto cleanup;
    }

    if (is_ws_req) {
        K93WebSocket ws;
        if (k93_ws_accept(&ws, stream, false, ws_key, srv->max_body_bytes) == K93_WS_OK) {
            if (leftover_len == 0u || k93_ws_feed_initial_rx(&ws, leftover, leftover_len) == K93_WS_OK) {
                matched.ws_cb(&req, &ws, matched.user_ctx);
            }
            k93_ws_close(&ws);
        } else {
            (void)k93_server_send_text(&res, 400, "WebSocket handshake failed");
        }
    } else {
        matched.http_cb(&req, &res, matched.user_ctx);
        if (!res.headers_sent) {
            (void)k93_server_send_text(&res, 204, "");
        }
    }

cleanup:
    free(body_acc.buf);
    k93_http_parser_free(&hp);
    k93_stream_close(stream);

done:
    pthread_mutex_lock(&srv->mu);
    k93_srv_untrack_fd_locked(srv, fd);
    if (srv->active_conns > 0u) srv->active_conns--;
    if (srv->active_conns == 0u) {
        pthread_cond_broadcast(&srv->active_cond);
    }
    pthread_mutex_unlock(&srv->mu);
    return NULL;
}

static void *k93_server_accept_loop(void *arg) {
    K93LANServer *srv = (K93LANServer *)arg;
    for (;;) {
        struct pollfd pfds[2];
        pfds[0].fd = srv->listen_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = srv->stop_pipe[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        int pr = poll(pfds, 2, 250);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pfds[1].revents & POLLIN) {
            break;
        }

        pthread_mutex_lock(&srv->mu);
        bool keep_going = srv->running;
        pthread_mutex_unlock(&srv->mu);
        if (!keep_going) break;

        if (!(pfds[0].revents & POLLIN)) continue;

        struct sockaddr_in caddr;
        socklen_t clen = sizeof(caddr);
        int cfd = accept(srv->listen_fd, (struct sockaddr *)&caddr, &clen);
        if (cfd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK ||
                errno == ECONNABORTED || errno == EPROTO) {
                continue;
            }
            if (errno == EMFILE || errno == ENFILE) {
                /* Transient FD exhaustion: back off briefly instead of killing listener */
                (void)poll(&pfds[1], 1, 50);
                continue;
            }
            break;
        }
        k93_srv_set_cloexec(cfd);

        pthread_mutex_lock(&srv->mu);
        if (!srv->running || srv->active_conns >= K93_SERVER_MAX_CONNS) {
            pthread_mutex_unlock(&srv->mu);
            close(cfd);
            continue;
        }
        srv->active_conns++;
        k93_srv_track_fd_locked(srv, cfd);
        pthread_mutex_unlock(&srv->mu);

        k93_conn_arg_t *ca = (k93_conn_arg_t *)calloc(1u, sizeof(k93_conn_arg_t));
        if (!ca) {
            close(cfd);
            pthread_mutex_lock(&srv->mu);
            k93_srv_untrack_fd_locked(srv, cfd);
            srv->active_conns--;
            if (srv->active_conns == 0u) pthread_cond_broadcast(&srv->active_cond);
            pthread_mutex_unlock(&srv->mu);
            continue;
        }
        ca->srv = srv;
        ca->client_fd = cfd;
        if (!inet_ntop(AF_INET, &caddr.sin_addr, ca->remote_ip, sizeof(ca->remote_ip))) {
            snprintf(ca->remote_ip, sizeof(ca->remote_ip), "unknown");
        }

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        (void)pthread_attr_setstacksize(&attr, 256u * 1024u);

        pthread_t tid;
        if (pthread_create(&tid, &attr, k93_conn_worker, ca) != 0) {
            free(ca);
            close(cfd);
            pthread_mutex_lock(&srv->mu);
            k93_srv_untrack_fd_locked(srv, cfd);
            srv->active_conns--;
            if (srv->active_conns == 0u) pthread_cond_broadcast(&srv->active_cond);
            pthread_mutex_unlock(&srv->mu);
        }
        pthread_attr_destroy(&attr);
    }
    return NULL;
}

int k93_server_start(K93LANServer *srv) {
    if (!srv) return K93_SERVER_ERR_INVALID_ARG;

    pthread_mutex_lock(&srv->mu);
    if (srv->running || srv->thread_started) {
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_OK;
    }

    if (pipe(srv->stop_pipe) != 0) {
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_IO;
    }
    k93_srv_set_cloexec(srv->stop_pipe[0]);
    k93_srv_set_cloexec(srv->stop_pipe[1]);
    (void)fcntl(srv->stop_pipe[0], F_SETFL, O_NONBLOCK);
    (void)fcntl(srv->stop_pipe[1], F_SETFL, O_NONBLOCK);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        close(srv->stop_pipe[0]);
        close(srv->stop_pipe[1]);
        srv->stop_pipe[0] = srv->stop_pipe[1] = -1;
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_BIND;
    }
    k93_srv_set_cloexec(fd);

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(srv->cfg_port);
    if (strcmp(srv->bind_address, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, srv->bind_address, &addr.sin_addr) != 1) {
        close(fd);
        close(srv->stop_pipe[0]);
        close(srv->stop_pipe[1]);
        srv->stop_pipe[0] = srv->stop_pipe[1] = -1;
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_BIND;
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        close(srv->stop_pipe[0]);
        close(srv->stop_pipe[1]);
        srv->stop_pipe[0] = srv->stop_pipe[1] = -1;
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_BIND;
    }

    struct sockaddr_in bound;
    socklen_t blen = sizeof(bound);
    if (getsockname(fd, (struct sockaddr *)&bound, &blen) == 0) {
        srv->bound_port = ntohs(bound.sin_port);
    } else {
        srv->bound_port = srv->cfg_port;
    }

    if (listen(fd, 16) != 0) {
        close(fd);
        close(srv->stop_pipe[0]);
        close(srv->stop_pipe[1]);
        srv->stop_pipe[0] = srv->stop_pipe[1] = -1;
        srv->bound_port = 0u;
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_LISTEN;
    }

    srv->listen_fd = fd;
    srv->running = true;

    if (pthread_create(&srv->accept_thread, NULL, k93_server_accept_loop, srv) != 0) {
        srv->running = false;
        close(srv->listen_fd);
        srv->listen_fd = -1;
        close(srv->stop_pipe[0]);
        close(srv->stop_pipe[1]);
        srv->stop_pipe[0] = srv->stop_pipe[1] = -1;
        srv->bound_port = 0u;
        pthread_mutex_unlock(&srv->mu);
        return K93_SERVER_ERR_THREAD;
    }
    srv->thread_started = true;
    pthread_mutex_unlock(&srv->mu);
    return K93_SERVER_OK;
}

uint16_t k93_server_bound_port(const K93LANServer *srv) {
    if (!srv) return 0u;
    K93LANServer *msrv = (K93LANServer *)srv;
    pthread_mutex_lock(&msrv->mu);
    uint16_t p = msrv->bound_port;
    pthread_mutex_unlock(&msrv->mu);
    return p;
}

void k93_server_stop(K93LANServer *srv) {
    if (!srv) return;

    pthread_mutex_lock(&srv->mu);
    bool was_running = srv->running;
    srv->running = false;
    int wake_fd = srv->stop_pipe[1];
    bool need_join = srv->thread_started;
    srv->thread_started = false;
    pthread_t join_tid = srv->accept_thread;
    /* Wake any blocked SSE/WebSocket/HTTP client workers so stop never hangs */
    for (size_t i = 0u; i < K93_SERVER_MAX_CONNS; i++) {
        if (srv->client_fds[i] >= 0) {
            (void)shutdown(srv->client_fds[i], SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&srv->mu);

    if (was_running && wake_fd >= 0) {
        char b = 'x';
        ssize_t wr = write(wake_fd, &b, 1u);
        (void)wr;
    }

    if (need_join) {
        pthread_join(join_tid, NULL);
    }

    pthread_mutex_lock(&srv->mu);
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    if (srv->stop_pipe[0] >= 0) {
        close(srv->stop_pipe[0]);
        srv->stop_pipe[0] = -1;
    }
    if (srv->stop_pipe[1] >= 0) {
        close(srv->stop_pipe[1]);
        srv->stop_pipe[1] = -1;
    }

    /* Shut down any connection accepted just before accept_thread exited */
    for (size_t i = 0u; i < K93_SERVER_MAX_CONNS; i++) {
        if (srv->client_fds[i] >= 0) {
            (void)shutdown(srv->client_fds[i], SHUT_RDWR);
        }
    }

    /* Wait for any in-flight connection workers before returning */
    while (srv->active_conns > 0u) {
        pthread_cond_wait(&srv->active_cond, &srv->mu);
    }
    srv->bound_port = 0u;
    pthread_mutex_unlock(&srv->mu);
}

void k93_server_destroy(K93LANServer *srv) {
    if (!srv) return;
    k93_server_stop(srv);
    k93_srv_secure_zero(srv->bearer_token, sizeof(srv->bearer_token));
    pthread_cond_destroy(&srv->active_cond);
    pthread_mutex_destroy(&srv->mu);
    free(srv);
}
