#ifndef K93_HTTP_PARSER_H
#define K93_HTTP_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_HTTP_MAX_HEADERS            64u
#define K93_HTTP_DEFAULT_MAX_HDR_BYTES  (16u * 1024u)
#define K93_HTTP_DEFAULT_MAX_BODY_BYTES (16u * 1024u * 1024u)
#define K93_HTTP_MAX_METHOD_LEN         16u
#define K93_HTTP_MAX_TARGET_LEN         2048u
#define K93_HTTP_MAX_REASON_LEN         64u

typedef enum {
    K93_HTTP_OK                  = 0,
    K93_HTTP_INCOMPLETE          = 1,
    K93_HTTP_ERR_INVALID_ARG     = -1,
    K93_HTTP_ERR_SYNTAX          = -2,
    K93_HTTP_ERR_HEADER_TOO_BIG  = -3,
    K93_HTTP_ERR_TOO_MANY_HDRS   = -4,
    K93_HTTP_ERR_BODY_TOO_BIG    = -5,
    K93_HTTP_ERR_CHUNK_OVERFLOW  = -6,
    K93_HTTP_ERR_CHUNK_SYNTAX    = -7,
    K93_HTTP_ERR_SMUGGLING       = -8,
    K93_HTTP_ERR_DECOMPRESS      = -9,
    K93_HTTP_ERR_BOMB_LIMIT      = -10,
    K93_HTTP_ERR_OOM             = -11,
    K93_HTTP_ERR_ABORTED         = -12
} K93HTTPStatus;

typedef struct {
    char *name;
    char *value;
} K93HTTPHeader;

typedef struct {
    bool is_request;
    int http_major;
    int http_minor;
    int status_code;
    char method[K93_HTTP_MAX_METHOD_LEN];
    char target[K93_HTTP_MAX_TARGET_LEN];
    char reason[K93_HTTP_MAX_REASON_LEN];
    K93HTTPHeader headers[K93_HTTP_MAX_HEADERS];
    size_t header_count;
    int64_t content_length;  /* -1 if no Content-Length header */
    bool is_chunked;
    bool keep_alive;
    bool headers_complete;
    bool message_complete;
} K93HTTPMessage;

/* Callback invoked with decoded body chunks (de-chunked when Transfer-Encoding: chunked).
 * Return 0 to continue, non-zero to abort with K93_HTTP_ERR_ABORTED. */
typedef int (*k93_http_body_cb)(const uint8_t *data, size_t len, void *user_ctx);

typedef struct K93HTTPParser {
    bool is_request;
    int state;
    size_t max_header_bytes;
    size_t max_body_bytes;
    uint8_t *hdr_buf;
    size_t hdr_len;
    size_t hdr_cap;
    size_t body_bytes_received;
    size_t chunk_remaining;
    char chunk_line[64];
    size_t chunk_line_len;
    size_t trailer_bytes;
    uint8_t trailer_prev_ch;
    bool expect_body_eof;
    bool forbid_body;
    k93_http_body_cb on_body;
    void *user_ctx;
    K93HTTPMessage msg;
} K93HTTPParser;

/* Streaming HTTP/1.1 parser lifecycle. */
void k93_http_parser_init(K93HTTPParser *p,
                          bool is_request,
                          k93_http_body_cb on_body,
                          void *user_ctx);
void k93_http_parser_set_limits(K93HTTPParser *p,
                                size_t max_header_bytes,
                                size_t max_body_bytes);
void k93_http_parser_reset(K93HTTPParser *p, bool is_request);
void k93_http_parser_free(K93HTTPParser *p);

/*
 * Feeds arbitrary byte slices into the HTTP parser.
 * Returns:
 *   K93_HTTP_OK (0)         when complete message (headers + body) has been parsed,
 *   K93_HTTP_INCOMPLETE (1) when more bytes are needed,
 *   negative K93HTTPStatus  on syntax/limit/overflow error.
 * If `out_consumed` is non-NULL, stores the number of bytes consumed from `data`.
 */
int k93_http_parser_feed(K93HTTPParser *p,
                         const uint8_t *data,
                         size_t len,
                         size_t *out_consumed);

/* Signals TCP EOF to finalize responses framed by connection-close (no CL / no chunked). */
int k93_http_parser_finish_eof(K93HTTPParser *p);

/* Case-insensitive header lookup on a parsed K93HTTPMessage. Returns NULL if absent. */
const char *k93_http_get_header(const K93HTTPMessage *msg, const char *name);

/* Case-insensitive substring check helper (e.g. checking Content-Encoding or Connection). */
bool k93_http_header_contains_token(const char *header_val, const char *token);

/* HTTP Byte Range parser (e.g. "bytes=0-1023", "bytes=500-", "bytes=-512"). */
typedef struct {
    int64_t start;
    int64_t end;
    bool valid;
} K93HTTPRange;

int k93_http_parse_range(const char *range_header,
                         int64_t total_size,
                         K93HTTPRange *out_range);

/* URL parser & percent-codec. */
typedef struct {
    char scheme[16];
    char userinfo[128];
    char host[256];
    uint16_t port;
    char path[1024];
    char query[1024];
    char fragment[256];
    bool is_tls;
    bool is_ipv6;
    bool has_explicit_port;
} K93URL;

int k93_url_parse(const char *url_str, K93URL *out_url);

/* Returns encoded/decoded length (excluding NUL), or -1 if out_cap is too small or invalid. */
int k93_url_encode(const char *in, size_t in_len, char *out, size_t out_cap);
int k93_url_decode(const char *in, size_t in_len, char *out, size_t out_cap, bool plus_as_space);

/*
 * Transparent gzip (RFC 1952) and deflate/zlib decompression via miniz,
 * enforcing a strict `max_out_bytes` output ceiling against zip bombs.
 * Allocates `*out` (with 1 trailing NUL byte for convenience); caller calls free(*out).
 */
int k93_http_decompress_gzip(const uint8_t *in,
                             size_t in_len,
                             size_t max_out_bytes,
                             uint8_t **out,
                             size_t *out_len);

int k93_http_decompress_deflate(const uint8_t *in,
                                size_t in_len,
                                bool zlib_wrapped,
                                size_t max_out_bytes,
                                uint8_t **out,
                                size_t *out_len);

/* Streaming multipart/form-data parser (bounds-checked, zero unbounded RAM growth). */
typedef int (*k93_mp_part_begin_cb)(const char *name,
                                    const char *filename,
                                    const char *content_type,
                                    void *user_ctx);
typedef int (*k93_mp_part_data_cb)(const uint8_t *data, size_t len, void *user_ctx);
typedef int (*k93_mp_part_end_cb)(void *user_ctx);

typedef struct K93MultipartParser {
    char boundary[128];
    size_t boundary_len;
    int state;
    uint8_t *buf;
    size_t buf_len;
    size_t buf_cap;
    size_t max_hdr_bytes;
    char part_name[128];
    char part_filename[256];
    char part_content_type[128];
    bool in_part;
    bool finished;
    k93_mp_part_begin_cb on_begin;
    k93_mp_part_data_cb on_data;
    k93_mp_part_end_cb on_end;
    void *user_ctx;
} K93MultipartParser;

/* Extracts boundary parameter from Content-Type header (e.g. multipart/form-data; boundary=...). */
int k93_multipart_extract_boundary(const char *content_type,
                                   char *out_boundary,
                                   size_t out_cap);

int k93_multipart_init(K93MultipartParser *mp,
                       const char *boundary,
                       k93_mp_part_begin_cb on_begin,
                       k93_mp_part_data_cb on_data,
                       k93_mp_part_end_cb on_end,
                       void *user_ctx);
int k93_multipart_feed(K93MultipartParser *mp, const uint8_t *data, size_t len);
int k93_multipart_finish(K93MultipartParser *mp);
void k93_multipart_free(K93MultipartParser *mp);

/* HTTP Authorization: Basic and RFC 7616/2617 Digest builders. */
int k93_http_build_basic_auth(const char *username,
                              const char *password,
                              char *out,
                              size_t out_cap);

typedef struct {
    char realm[128];
    char nonce[128];
    char opaque[128];
    char qop[32];
    char algorithm[32];
    bool stale;
} K93DigestChallenge;

int k93_http_parse_digest_challenge(const char *www_authenticate,
                                    K93DigestChallenge *out_challenge);

int k93_http_build_digest_auth(const K93DigestChallenge *challenge,
                               const char *method,
                               const char *uri,
                               const char *username,
                               const char *password,
                               const char *cnonce,
                               uint32_t nc,
                               char *out,
                               size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* K93_HTTP_PARSER_H */
