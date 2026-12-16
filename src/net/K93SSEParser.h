#ifndef K93_SSE_PARSER_H
#define K93_SSE_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_SSE_DEFAULT_MAX_EVENT_BYTES (256u * 1024u)

typedef enum {
    K93_SSE_OK              = 0,
    K93_SSE_ERR_INVALID_ARG = -1,
    K93_SSE_ERR_TOO_LARGE   = -2,
    K93_SSE_ERR_OOM         = -3,
    K93_SSE_ERR_ABORTED     = -4
} K93SSEStatus;

typedef struct {
    const char *event;      /* Event type ("message" when omitted), NUL-terminated */
    size_t event_len;
    const char *data;       /* Concatenated data lines joined by '\n', NUL-terminated */
    size_t data_len;
    const char *id;         /* Last event ID (empty string if none), NUL-terminated */
    size_t id_len;
    int64_t retry_ms;       /* Reconnection time in ms, or -1 if not set on this event */
} K93SSEEvent;

/* Return 0 to continue parsing, non-zero to abort with K93_SSE_ERR_ABORTED. */
typedef int (*k93_sse_event_cb)(const K93SSEEvent *event, void *user_ctx);
typedef int (*k93_sse_comment_cb)(const char *comment, size_t len, void *user_ctx);

typedef struct K93SSEParser {
    size_t max_event_bytes;
    k93_sse_event_cb on_event;
    k93_sse_comment_cb on_comment;
    void *user_ctx;

    /* Current line scratch buffer */
    char *line_buf;
    size_t line_len;
    size_t line_cap;
    bool last_was_cr;
    bool bom_checked;
    uint8_t bom_buf[3];
    size_t bom_len;

    /* Event accumulator */
    char *data_buf;
    size_t data_len;
    size_t data_cap;
    bool has_data;

    char event_name[128];
    size_t event_name_len;

    char last_id[256];
    size_t last_id_len;

    int64_t pending_retry_ms;
    int64_t last_retry_ms;
    bool has_retry;
    bool has_event_field;
} K93SSEParser;

int k93_sse_init(K93SSEParser *p,
                 size_t max_event_bytes,
                 k93_sse_event_cb on_event,
                 void *user_ctx);

void k93_sse_set_comment_cb(K93SSEParser *p, k93_sse_comment_cb on_comment);

/* Feeds arbitrary chunks (even 1 byte at a time). Handles \r\n, \n, \r line endings. */
int k93_sse_feed(K93SSEParser *p, const uint8_t *data, size_t len);

/* Flushes any trailing line without newline (does not dispatch without blank line per WHATWG spec). */
int k93_sse_finish(K93SSEParser *p);

/* Resets parser state while keeping allocated buffers and last_id cleared. */
void k93_sse_reset(K93SSEParser *p);

/* Releases all internal buffers. */
void k93_sse_free(K93SSEParser *p);

/* Returns the parser's current last-event-id string (for Last-Event-ID reconnect header). */
const char *k93_sse_last_id(const K93SSEParser *p);

/* Returns the most recent retry interval in ms received via `retry:` (or -1 if none). */
int64_t k93_sse_retry_ms(const K93SSEParser *p);

#ifdef __cplusplus
}
#endif

#endif /* K93_SSE_PARSER_H */
