#ifndef K93_JSON_H
#define K93_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "yyjson.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Safe DOM Helpers (over yyjson)
 * ========================================================================= */

/* Parse JSON buffer of exact length `len`. Returns NULL on error. Free with yyjson_doc_free(). */
yyjson_doc *k93_json_parse(const char *json, size_t len);

/* Parse NUL-terminated JSON string. Returns NULL on error. Free with yyjson_doc_free(). */
yyjson_doc *k93_json_parse_cstr(const char *json);

/* Safe typed property lookups on a JSON object (return `fallback` on NULL/missing/type mismatch). */
const char *k93_json_get_str(yyjson_val *obj, const char *key, const char *fallback);
int64_t     k93_json_get_i64(yyjson_val *obj, const char *key, int64_t fallback);
double      k93_json_get_double(yyjson_val *obj, const char *key, double fallback);
bool        k93_json_get_bool(yyjson_val *obj, const char *key, bool fallback);

/* Nested dot-path lookup (supports object keys and decimal array indices, e.g. "choices.0.text"). */
yyjson_val *k93_json_path_val(yyjson_val *root, const char *dot_path);
const char *k93_json_path_str(yyjson_val *root, const char *dot_path, const char *fallback);
int64_t     k93_json_path_i64(yyjson_val *root, const char *dot_path, int64_t fallback);
double      k93_json_path_double(yyjson_val *root, const char *dot_path, double fallback);
bool        k93_json_path_bool(yyjson_val *root, const char *dot_path, bool fallback);

/* =========================================================================
 * JSON-RPC 2.0 Codec (LSP, Moonraker, Home Assistant, MCP)
 * ========================================================================= */

typedef enum K93JSONRPCKind {
    K93_JSONRPC_INVALID         = 0,
    K93_JSONRPC_REQUEST         = 1,
    K93_JSONRPC_NOTIFICATION    = 2,
    K93_JSONRPC_RESPONSE_RESULT = 3,
    K93_JSONRPC_RESPONSE_ERROR  = 4
} K93JSONRPCKind;

typedef struct K93JSONRPCMessage {
    yyjson_doc    *doc;
    K93JSONRPCKind kind;
    int            has_id;
    int            id_is_string;
    int64_t        id_num;
    const char    *id_str;
    const char    *method;
    yyjson_val    *params;
    yyjson_val    *result;
    int64_t        error_code;
    const char    *error_message;
    yyjson_val    *error_data;
} K93JSONRPCMessage;

/*
 * Build a JSON-RPC 2.0 request string (caller must free()).
 * `params_json` may be NULL (omits "params") or a valid JSON object/array string.
 */
char *k93_jsonrpc_build_request(int64_t id,
                                const char *method,
                                const char *params_json,
                                size_t *out_len);

/*
 * Build a JSON-RPC 2.0 notification (request without "id", caller must free()).
 */
char *k93_jsonrpc_build_notification(const char *method,
                                     const char *params_json,
                                     size_t *out_len);

/*
 * Build a JSON-RPC 2.0 response string (caller must free()).
 * If `error_message != NULL`, builds an error response with `error_code` and `error_message`.
 * Otherwise builds a result response from `result_json` (if NULL, emits JSON `null`).
 */
char *k93_jsonrpc_build_response(int64_t id,
                                 const char *result_json,
                                 int error_code,
                                 const char *error_message,
                                 size_t *out_len);

/*
 * Parse a JSON-RPC 2.0 message. Returns 0 on valid message, -1 on parse or spec error.
 * Caller must release `out_msg` with k93_jsonrpc_message_free().
 */
int   k93_jsonrpc_parse_message(const char *json, size_t len, K93JSONRPCMessage *out_msg);
void  k93_jsonrpc_message_free(K93JSONRPCMessage *msg);

/* =========================================================================
 * Streaming NDJSON Line Splitter (Bounded RAM for TCP/Socket Streams)
 * ========================================================================= */

#define K93_NDJSON_DEFAULT_MAX_LINE (65536u)

typedef int (*K93NDJSONLineCallback)(const char *line, size_t len, void *ctx);

typedef struct K93NDJSONScanner {
    char    *buf;
    size_t   len;
    size_t   cap;
    size_t   max_line_bytes;
    int      skipping_oversized;
    uint64_t lines_emitted;
    uint64_t lines_dropped;
} K93NDJSONScanner;

/* Initialize scanner with strict per-line cap (0 uses K93_NDJSON_DEFAULT_MAX_LINE). */
int  k93_ndjson_init(K93NDJSONScanner *sc, size_t max_line_bytes);
void k93_ndjson_free(K93NDJSONScanner *sc);
void k93_ndjson_reset(K93NDJSONScanner *sc);

/*
 * Feed an arbitrary TCP chunk into the scanner. Emits each complete non-empty line
 * (stripped of trailing CR/LF, NUL-terminated) to `cb`.
 * Return codes:
 *   0 : chunk processed cleanly
 *   1 : callback returned non-zero to stop early
 *  -1 : invalid arguments or allocation failure
 *  -2 : one or more lines exceeded max_line_bytes and were safely discarded
 */
int  k93_ndjson_feed(K93NDJSONScanner *sc,
                     const char *chunk,
                     size_t chunk_len,
                     K93NDJSONLineCallback cb,
                     void *ctx);

/* Emit any remaining non-empty partial line buffered at EOF. */
int  k93_ndjson_flush(K93NDJSONScanner *sc, K93NDJSONLineCallback cb, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* K93_JSON_H */
