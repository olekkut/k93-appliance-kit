#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "net/K93SSEParser.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static int k93_sse_ensure_buf(char **buf, size_t *cap, size_t need, size_t max_bytes) {
    if (need > max_bytes + 1u) return K93_SSE_ERR_TOO_LARGE;
    if (need <= *cap) return K93_SSE_OK;

    size_t new_cap = (*cap == 0u) ? 512u : *cap;
    while (new_cap < need) {
        if (new_cap > (max_bytes + 1u) / 2u) {
            new_cap = max_bytes + 1u;
            break;
        }
        new_cap *= 2u;
    }
    if (new_cap < need) new_cap = need;

    char *nb = (char *)realloc(*buf, new_cap);
    if (!nb) return K93_SSE_ERR_OOM;
    *buf = nb;
    *cap = new_cap;
    return K93_SSE_OK;
}

static void k93_sse_clear_event(K93SSEParser *p) {
    p->data_len = 0u;
    if (p->data_buf) p->data_buf[0] = '\0';
    p->has_data = false;
    p->event_name[0] = '\0';
    p->event_name_len = 0u;
    p->pending_retry_ms = -1;
    p->has_retry = false;
    p->has_event_field = false;
}

int k93_sse_init(K93SSEParser *p,
                 size_t max_event_bytes,
                 k93_sse_event_cb on_event,
                 void *user_ctx) {
    if (!p || !on_event) return K93_SSE_ERR_INVALID_ARG;
    memset(p, 0, sizeof(*p));
    if (max_event_bytes == 0u) {
        max_event_bytes = K93_SSE_DEFAULT_MAX_EVENT_BYTES;
    } else if (max_event_bytes > SIZE_MAX - 2u) {
        max_event_bytes = SIZE_MAX - 2u;
    }
    p->max_event_bytes = max_event_bytes;
    p->on_event = on_event;
    p->user_ctx = user_ctx;
    p->pending_retry_ms = -1;
    p->last_retry_ms = -1;
    return K93_SSE_OK;
}

void k93_sse_set_comment_cb(K93SSEParser *p, k93_sse_comment_cb on_comment) {
    if (!p) return;
    p->on_comment = on_comment;
}

void k93_sse_reset(K93SSEParser *p) {
    if (!p) return;
    p->line_len = 0u;
    p->last_was_cr = false;
    p->bom_checked = false;
    p->bom_len = 0u;
    p->last_id[0] = '\0';
    p->last_id_len = 0u;
    p->last_retry_ms = -1;
    k93_sse_clear_event(p);
}

void k93_sse_free(K93SSEParser *p) {
    if (!p) return;
    free(p->line_buf);
    free(p->data_buf);
    p->line_buf = NULL;
    p->line_cap = 0u;
    p->line_len = 0u;
    p->data_buf = NULL;
    p->data_cap = 0u;
    p->data_len = 0u;
}

const char *k93_sse_last_id(const K93SSEParser *p) {
    return (p && p->last_id_len > 0u) ? p->last_id : "";
}

int64_t k93_sse_retry_ms(const K93SSEParser *p) {
    return p ? p->last_retry_ms : -1;
}

static int k93_sse_dispatch(K93SSEParser *p) {
    /* Per WHATWG SSE spec: if no data lines were appended, reset event name & do not dispatch
     * unless retry was set (or wait: standard spec only dispatches when data buffer non-empty
     * or has_data is true; empty `data:` line sets has_data=true with data_len=0!). */
    if (!p->has_data) {
        k93_sse_clear_event(p);
        return K93_SSE_OK;
    }

    K93SSEEvent ev;
    if (p->event_name_len > 0u) {
        ev.event = p->event_name;
        ev.event_len = p->event_name_len;
    } else {
        ev.event = "message";
        ev.event_len = 7u;
    }
    ev.data = p->data_buf ? p->data_buf : "";
    ev.data_len = p->data_len;
    ev.id = p->last_id;
    ev.id_len = p->last_id_len;
    ev.retry_ms = p->has_retry ? p->pending_retry_ms : -1;

    int rc = p->on_event(&ev, p->user_ctx);
    k93_sse_clear_event(p);
    return (rc == 0) ? K93_SSE_OK : K93_SSE_ERR_ABORTED;
}

static int k93_sse_process_line(K93SSEParser *p) {
    size_t len = p->line_len;
    const char *line = p->line_buf ? p->line_buf : "";
    p->line_len = 0u;

    /* Empty line -> dispatch accumulated event */
    if (len == 0u) {
        return k93_sse_dispatch(p);
    }

    /* Comment line starting with ':' */
    if (line[0] == ':') {
        if (p->on_comment) {
            const char *c = line + 1;
            size_t clen = len - 1u;
            if (clen > 0u && c[0] == ' ') {
                c++;
                clen--;
            }
            if (p->on_comment(c, clen, p->user_ctx) != 0) {
                return K93_SSE_ERR_ABORTED;
            }
        }
        return K93_SSE_OK;
    }

    const char *colon = (const char *)memchr(line, ':', len);
    const char *field = line;
    size_t field_len = len;
    const char *val = "";
    size_t val_len = 0u;

    if (colon) {
        field_len = (size_t)(colon - line);
        val = colon + 1;
        val_len = len - field_len - 1u;
        /* Strip a single leading space after ':' per WHATWG SSE spec */
        if (val_len > 0u && val[0] == ' ') {
            val++;
            val_len--;
        }
    }

    if (field_len == 4u && memcmp(field, "data", 4u) == 0) {
        size_t sep = p->has_data ? 1u : 0u;
        if (val_len > p->max_event_bytes || p->data_len + sep > p->max_event_bytes - val_len) {
            return K93_SSE_ERR_TOO_LARGE;
        }
        int rc = k93_sse_ensure_buf(&p->data_buf, &p->data_cap,
                                    p->data_len + sep + val_len + 1u,
                                    p->max_event_bytes);
        if (rc != K93_SSE_OK) return rc;

        if (sep) {
            p->data_buf[p->data_len++] = '\n';
        }
        if (val_len > 0u) {
            memcpy(p->data_buf + p->data_len, val, val_len);
            p->data_len += val_len;
        }
        p->data_buf[p->data_len] = '\0';
        p->has_data = true;
    } else if (field_len == 5u && memcmp(field, "event", 5u) == 0) {
        size_t copy_len = val_len;
        if (copy_len >= sizeof(p->event_name)) copy_len = sizeof(p->event_name) - 1u;
        if (copy_len > 0u) memcpy(p->event_name, val, copy_len);
        p->event_name[copy_len] = '\0';
        p->event_name_len = copy_len;
        p->has_event_field = true;
    } else if (field_len == 2u && memcmp(field, "id", 2u) == 0) {
        /* WHATWG spec: ignore id field if it contains NUL */
        if (memchr(val, '\0', val_len) == NULL) {
            size_t copy_len = val_len;
            if (copy_len >= sizeof(p->last_id)) copy_len = sizeof(p->last_id) - 1u;
            if (copy_len > 0u) memcpy(p->last_id, val, copy_len);
            p->last_id[copy_len] = '\0';
            p->last_id_len = copy_len;
        }
    } else if (field_len == 5u && memcmp(field, "retry", 5u) == 0) {
        if (val_len > 0u) {
            int64_t ms = 0;
            bool ok = true;
            for (size_t i = 0u; i < val_len; i++) {
                if (val[i] < '0' || val[i] > '9') {
                    ok = false;
                    break;
                }
                int64_t d = (int64_t)(val[i] - '0');
                if (ms > (INT64_MAX - d) / 10) {
                    ok = false;
                    break;
                }
                ms = ms * 10 + d;
            }
            if (ok) {
                p->pending_retry_ms = ms;
                p->last_retry_ms = ms;
                p->has_retry = true;
            }
        }
    }
    /* Unknown fields are ignored per WHATWG SSE spec */
    return K93_SSE_OK;
}

static int k93_sse_feed_byte(K93SSEParser *p, uint8_t b) {
    if (b == '\n') {
        if (p->last_was_cr) {
            p->last_was_cr = false;
            return K93_SSE_OK;
        }
        return k93_sse_process_line(p);
    }
    if (b == '\r') {
        p->last_was_cr = true;
        return k93_sse_process_line(p);
    }
    p->last_was_cr = false;

    if (p->line_len >= p->max_event_bytes) {
        return K93_SSE_ERR_TOO_LARGE;
    }
    int rc = k93_sse_ensure_buf(&p->line_buf, &p->line_cap,
                                p->line_len + 2u,
                                p->max_event_bytes);
    if (rc != K93_SSE_OK) return rc;
    p->line_buf[p->line_len++] = (char)b;
    p->line_buf[p->line_len] = '\0';
    return K93_SSE_OK;
}

int k93_sse_feed(K93SSEParser *p, const uint8_t *data, size_t len) {
    if (!p || (!data && len > 0u)) return K93_SSE_ERR_INVALID_ARG;

    for (size_t i = 0u; i < len; i++) {
        uint8_t b = data[i];
        /* Strip optional UTF-8 BOM (EF BB BF) at very start of stream across arbitrary chunks */
        if (!p->bom_checked) {
            static const uint8_t bom[3] = {0xEFu, 0xBBu, 0xBFu};
            if (b == bom[p->bom_len]) {
                p->bom_buf[p->bom_len++] = b;
                if (p->bom_len == 3u) {
                    p->bom_checked = true;
                    p->bom_len = 0u;
                }
                continue;
            } else {
                p->bom_checked = true;
                for (size_t k = 0u; k < p->bom_len; k++) {
                    int rc = k93_sse_feed_byte(p, p->bom_buf[k]);
                    if (rc != K93_SSE_OK) return rc;
                }
                p->bom_len = 0u;
            }
        }

        int rc = k93_sse_feed_byte(p, b);
        if (rc != K93_SSE_OK) return rc;
    }
    return K93_SSE_OK;
}

int k93_sse_finish(K93SSEParser *p) {
    if (!p) return K93_SSE_ERR_INVALID_ARG;
    if (!p->bom_checked && p->bom_len > 0u) {
        p->bom_checked = true;
        for (size_t k = 0u; k < p->bom_len; k++) {
            int rc = k93_sse_feed_byte(p, p->bom_buf[k]);
            if (rc != K93_SSE_OK) return rc;
        }
        p->bom_len = 0u;
    }
    if (p->line_len > 0u) {
        int rc = k93_sse_process_line(p);
        if (rc != K93_SSE_OK) return rc;
    }
    /* Per WHATWG spec, an incomplete event without a terminating blank line is discarded on EOF. */
    k93_sse_clear_event(p);
    return K93_SSE_OK;
}
