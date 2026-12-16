#ifndef K93_LAN_SERVER_H
#define K93_LAN_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net/K93HTTPParser.h"
#include "net/K93TLSStream.h"
#include "net/K93WebSocket.h"

#ifdef __cplusplus
extern "C" {
#endif

#define K93_SERVER_DEFAULT_MAX_HEADER_BYTES (16u * 1024u)
#define K93_SERVER_DEFAULT_MAX_BODY_BYTES   (4u * 1024u * 1024u)
#define K93_SERVER_DEFAULT_TIMEOUT_MS       15000u
#define K93_SERVER_MAX_ROUTES               64u

typedef enum {
    K93_SERVER_OK                = 0,
    K93_SERVER_ERR_INVALID_ARG   = -1,
    K93_SERVER_ERR_OOM           = -2,
    K93_SERVER_ERR_BIND          = -3,
    K93_SERVER_ERR_LISTEN        = -4,
    K93_SERVER_ERR_THREAD        = -5,
    K93_SERVER_ERR_ROUTES_FULL   = -6,
    K93_SERVER_ERR_PATH_REJECTED = -7,
    K93_SERVER_ERR_IO            = -8
} K93ServerStatus;

typedef struct K93LANServer K93LANServer;

typedef struct {
    const char *bind_address;     /* NULL or "0.0.0.0" or "127.0.0.1" */
    uint16_t port;                /* 0 = ephemeral OS-assigned port */
    size_t max_header_bytes;      /* Default 16 KB */
    size_t max_body_bytes;        /* Default 4 MB */
    uint32_t conn_timeout_ms;     /* Per-connection read/write timeout */
    const char *bearer_token;     /* Optional: requires "Authorization: Bearer <token>" */
} K93LANServerConfig;

typedef struct {
    const char *method;
    const char *raw_target;
    char path[1024];              /* Normalized & traversal-sanitized path */
    char query[1024];
    const K93HTTPMessage *http;
    const uint8_t *body;
    size_t body_len;
    char remote_ip[64];
} K93ServerRequest;

typedef struct {
    K93TLSStream *stream;
    bool headers_sent;
    bool chunked_active;
    bool sse_active;
    int status_code;
} K93ServerResponse;

/* HTTP route handler callback. */
typedef void (*k93_server_route_cb)(const K93ServerRequest *req,
                                    K93ServerResponse *res,
                                    void *user_ctx);

/* WebSocket route handler callback (called after HTTP 101 upgrade succeeds). */
typedef void (*k93_server_ws_cb)(const K93ServerRequest *req,
                                 K93WebSocket *ws,
                                 void *user_ctx);

/*
 * Strict URL path sanitizer & traversal normalizer:
 *   - Rejects NULL, empty, non-leading-slash paths, raw or encoded NUL bytes (%00),
 *     backslashes ('\', %5c/%5C), '..' segments (raw, single-encoded, or double-encoded
 *     such as %2e%2e or %252e%252e), and ASCII control characters (< 0x20 or 0x7F).
 *   - Collapses redundant '/' and '.' segments cleanly into `out_path`.
 * Returns K93_SERVER_OK (0) on valid sanitized path, or K93_SERVER_ERR_PATH_REJECTED.
 */
int k93_url_sanitize_path(const char *raw_path, char *out_path, size_t out_cap);

/* Initializes server config to hardened defaults (16 KB header cap, 4 MB body cap). */
void k93_server_config_init(K93LANServerConfig *cfg, uint16_t port);

/* Creates a server instance (does not bind/listen until k93_server_start). */
K93LANServer *k93_server_create(const K93LANServerConfig *cfg);

/*
 * Registers an HTTP route.
 * `method` may be NULL or "*" to match any method.
 * `pattern` supports exact matches (e.g. "/health") or trailing wildcard (e.g. "/api/..." with trailing '*').
 */
int k93_server_add_route(K93LANServer *srv,
                         const char *method,
                         const char *pattern,
                         k93_server_route_cb handler,
                         void *user_ctx);

/* Registers a WebSocket upgrade route (GET + Upgrade: websocket). */
int k93_server_add_ws_route(K93LANServer *srv,
                            const char *pattern,
                            k93_server_ws_cb handler,
                            void *user_ctx);

/* Binds socket, starts background accept thread, and records actual bound port. */
int k93_server_start(K93LANServer *srv);

/* Returns the actual bound TCP port (useful when cfg.port == 0), or 0 if not started. */
uint16_t k93_server_bound_port(const K93LANServer *srv);

/* Stops the server cleanly and joins the accept thread. */
void k93_server_stop(K93LANServer *srv);

/* Stops (if running) and frees all server resources. */
void k93_server_destroy(K93LANServer *srv);

/* Response helpers for route handlers. */
int k93_server_send_response(K93ServerResponse *res,
                             int status_code,
                             const char *content_type,
                             const char *extra_headers,
                             const void *body,
                             size_t body_len);

int k93_server_send_text(K93ServerResponse *res, int status_code, const char *text);
int k93_server_send_json(K93ServerResponse *res, int status_code, const char *json);

/* Chunked streaming response helpers. */
int k93_server_begin_chunked(K93ServerResponse *res,
                             int status_code,
                             const char *content_type,
                             const char *extra_headers);
int k93_server_send_chunk(K93ServerResponse *res, const void *data, size_t len);
int k93_server_end_chunked(K93ServerResponse *res);

/* Server-Sent Events streaming response helpers. */
int k93_server_begin_sse(K93ServerResponse *res, const char *extra_headers);
int k93_server_send_sse_event(K93ServerResponse *res,
                              const char *event_name,
                              const char *event_id,
                              const char *data);

/*
 * Loopback TLS 1.3 Proxy helper (e.g. local 127.0.0.1 HTTP for iOS 8 AVPlayer -> remote HTTPS).
 * Forwards method, Range header, and optional request body to `upstream_url` over K93TLSStream
 * and streams upstream status, headers (Content-Type, Content-Length, Content-Range, Accept-Ranges),
 * and payload back to the local client with bounded 16 KB chunks.
 */
int k93_server_proxy_to_tls(K93ServerResponse *res,
                            const K93ServerRequest *req,
                            const char *upstream_url,
                            const K93TLSStreamConfig *tls_cfg);

#ifdef __cplusplus
}
#endif

#endif /* K93_LAN_SERVER_H */
