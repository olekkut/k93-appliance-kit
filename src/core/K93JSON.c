#include "core/K93JSON.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Safe DOM Helpers (over yyjson)
 * ========================================================================= */

yyjson_doc *k93_json_parse(const char *json, size_t len) {
    if (!json || len == 0) {
        return NULL;
    }
    return yyjson_read(json, len, 0);
}

yyjson_doc *k93_json_parse_cstr(const char *json) {
    if (!json) {
        return NULL;
    }
    size_t len = strlen(json);
    if (len == 0) {
        return NULL;
    }
    return yyjson_read(json, len, 0);
}

static const char *k93_val_as_str(yyjson_val *v, const char *fallback) {
    if (!v || !yyjson_is_str(v)) {
        return fallback;
    }
    const char *s = yyjson_get_str(v);
    return s ? s : fallback;
}

static int64_t k93_val_as_i64(yyjson_val *v, int64_t fallback) {
    if (!v) {
        return fallback;
    }
    if (yyjson_is_sint(v)) {
        return yyjson_get_sint(v);
    }
    if (yyjson_is_uint(v)) {
        uint64_t u = yyjson_get_uint(v);
        if (u <= (uint64_t)INT64_MAX) {
            return (int64_t)u;
        }
    }
    return fallback;
}

static double k93_val_as_double(yyjson_val *v, double fallback) {
    if (!v || !yyjson_is_num(v)) {
        return fallback;
    }
    return yyjson_get_num(v);
}

static bool k93_val_as_bool(yyjson_val *v, bool fallback) {
    if (!v || !yyjson_is_bool(v)) {
        return fallback;
    }
    return yyjson_get_bool(v);
}

const char *k93_json_get_str(yyjson_val *obj, const char *key, const char *fallback) {
    if (!obj || !key || !yyjson_is_obj(obj)) {
        return fallback;
    }
    return k93_val_as_str(yyjson_obj_get(obj, key), fallback);
}

int64_t k93_json_get_i64(yyjson_val *obj, const char *key, int64_t fallback) {
    if (!obj || !key || !yyjson_is_obj(obj)) {
        return fallback;
    }
    return k93_val_as_i64(yyjson_obj_get(obj, key), fallback);
}

double k93_json_get_double(yyjson_val *obj, const char *key, double fallback) {
    if (!obj || !key || !yyjson_is_obj(obj)) {
        return fallback;
    }
    return k93_val_as_double(yyjson_obj_get(obj, key), fallback);
}

bool k93_json_get_bool(yyjson_val *obj, const char *key, bool fallback) {
    if (!obj || !key || !yyjson_is_obj(obj)) {
        return fallback;
    }
    return k93_val_as_bool(yyjson_obj_get(obj, key), fallback);
}

static int k93_parse_size_index(const char *seg, size_t seg_len, size_t *out_idx) {
    if (!seg || seg_len == 0 || !out_idx) {
        return 0;
    }
    size_t val = 0;
    for (size_t i = 0; i < seg_len; i++) {
        char c = seg[i];
        if (c < '0' || c > '9') {
            return 0;
        }
        size_t digit = (size_t)(c - '0');
        if (val > (SIZE_MAX - digit) / 10u) {
            return 0;
        }
        val = val * 10u + digit;
    }
    *out_idx = val;
    return 1;
}

yyjson_val *k93_json_path_val(yyjson_val *root, const char *dot_path) {
    if (!root || !dot_path || dot_path[0] == '\0') {
        return NULL;
    }

    yyjson_val *cur = root;
    const char *p = dot_path;

    while (*p != '\0') {
        const char *dot = strchr(p, '.');
        size_t seg_len = dot ? (size_t)(dot - p) : strlen(p);
        if (seg_len == 0) {
            return NULL;
        }

        if (yyjson_is_obj(cur)) {
            cur = yyjson_obj_getn(cur, p, seg_len);
        } else if (yyjson_is_arr(cur)) {
            size_t idx = 0;
            if (!k93_parse_size_index(p, seg_len, &idx)) {
                return NULL;
            }
            cur = yyjson_arr_get(cur, idx);
        } else {
            return NULL;
        }

        if (!cur) {
            return NULL;
        }

        if (!dot) {
            break;
        }
        p = dot + 1;
        if (*p == '\0') {
            /* Trailing dot is invalid. */
            return NULL;
        }
    }

    return cur;
}

const char *k93_json_path_str(yyjson_val *root, const char *dot_path, const char *fallback) {
    return k93_val_as_str(k93_json_path_val(root, dot_path), fallback);
}

int64_t k93_json_path_i64(yyjson_val *root, const char *dot_path, int64_t fallback) {
    return k93_val_as_i64(k93_json_path_val(root, dot_path), fallback);
}

double k93_json_path_double(yyjson_val *root, const char *dot_path, double fallback) {
    return k93_val_as_double(k93_json_path_val(root, dot_path), fallback);
}

bool k93_json_path_bool(yyjson_val *root, const char *dot_path, bool fallback) {
    return k93_val_as_bool(k93_json_path_val(root, dot_path), fallback);
}

/* =========================================================================
 * JSON-RPC 2.0 Codec
 * ========================================================================= */

static char *k93_jsonrpc_build_req_impl(int has_id,
                                        int64_t id,
                                        const char *method,
                                        const char *params_json,
                                        size_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }
    if (!method || method[0] == '\0') {
        return NULL;
    }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        return NULL;
    }

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    if (!root) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }
    yyjson_mut_doc_set_root(doc, root);

    if (!yyjson_mut_obj_add_str(doc, root, "jsonrpc", "2.0") ||
        !yyjson_mut_obj_add_str(doc, root, "method", method)) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }

    if (has_id) {
        if (!yyjson_mut_obj_add_sint(doc, root, "id", id)) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
    }

    if (params_json && params_json[0] != '\0') {
        yyjson_doc *pdoc = yyjson_read(params_json, strlen(params_json), 0);
        if (!pdoc) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
        yyjson_val *proot = yyjson_doc_get_root(pdoc);
        if (!proot || (!yyjson_is_obj(proot) && !yyjson_is_arr(proot))) {
            yyjson_doc_free(pdoc);
            yyjson_mut_doc_free(doc);
            return NULL;
        }
        yyjson_mut_val *pcopy = yyjson_val_mut_copy(doc, proot);
        yyjson_doc_free(pdoc);
        if (!pcopy || !yyjson_mut_obj_add_val(doc, root, "params", pcopy)) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
    }

    size_t len = 0;
    char *out = yyjson_mut_write(doc, 0, &len);
    yyjson_mut_doc_free(doc);
    if (out && out_len) {
        *out_len = len;
    }
    return out;
}

char *k93_jsonrpc_build_request(int64_t id,
                                const char *method,
                                const char *params_json,
                                size_t *out_len) {
    return k93_jsonrpc_build_req_impl(1, id, method, params_json, out_len);
}

char *k93_jsonrpc_build_notification(const char *method,
                                     const char *params_json,
                                     size_t *out_len) {
    return k93_jsonrpc_build_req_impl(0, 0, method, params_json, out_len);
}

char *k93_jsonrpc_build_response(int64_t id,
                                 const char *result_json,
                                 int error_code,
                                 const char *error_message,
                                 size_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        return NULL;
    }
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    if (!root) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }
    yyjson_mut_doc_set_root(doc, root);

    if (!yyjson_mut_obj_add_str(doc, root, "jsonrpc", "2.0") ||
        !yyjson_mut_obj_add_sint(doc, root, "id", id)) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }

    if (error_message != NULL) {
        yyjson_mut_val *err_obj = yyjson_mut_obj(doc);
        if (!err_obj ||
            !yyjson_mut_obj_add_sint(doc, err_obj, "code", (int64_t)error_code) ||
            !yyjson_mut_obj_add_str(doc, err_obj, "message", error_message) ||
            !yyjson_mut_obj_add_val(doc, root, "error", err_obj)) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
    } else if (result_json && result_json[0] != '\0') {
        yyjson_doc *rdoc = yyjson_read(result_json, strlen(result_json), 0);
        if (!rdoc) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
        yyjson_val *rroot = yyjson_doc_get_root(rdoc);
        yyjson_mut_val *rcopy = rroot ? yyjson_val_mut_copy(doc, rroot) : NULL;
        yyjson_doc_free(rdoc);
        if (!rcopy || !yyjson_mut_obj_add_val(doc, root, "result", rcopy)) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
    } else {
        if (!yyjson_mut_obj_add_null(doc, root, "result")) {
            yyjson_mut_doc_free(doc);
            return NULL;
        }
    }

    size_t len = 0;
    char *out = yyjson_mut_write(doc, 0, &len);
    yyjson_mut_doc_free(doc);
    if (out && out_len) {
        *out_len = len;
    }
    return out;
}

int k93_jsonrpc_parse_message(const char *json, size_t len, K93JSONRPCMessage *out_msg) {
    if (!json || len == 0 || !out_msg) {
        return -1;
    }
    memset(out_msg, 0, sizeof(*out_msg));

    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) {
        return -1;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return -1;
    }

    const char *ver = k93_json_get_str(root, "jsonrpc", NULL);
    if (!ver || strcmp(ver, "2.0") != 0) {
        yyjson_doc_free(doc);
        return -1;
    }

    yyjson_val *id_val = yyjson_obj_get(root, "id");
    if (id_val) {
        if (yyjson_is_str(id_val)) {
            out_msg->has_id = 1;
            out_msg->id_is_string = 1;
            out_msg->id_str = yyjson_get_str(id_val);
        } else if (yyjson_is_sint(id_val)) {
            out_msg->has_id = 1;
            out_msg->id_is_string = 0;
            out_msg->id_num = yyjson_get_sint(id_val);
        } else if (yyjson_is_uint(id_val)) {
            uint64_t u = yyjson_get_uint(id_val);
            if (u > (uint64_t)INT64_MAX) {
                yyjson_doc_free(doc);
                memset(out_msg, 0, sizeof(*out_msg));
                return -1;
            }
            out_msg->has_id = 1;
            out_msg->id_is_string = 0;
            out_msg->id_num = (int64_t)u;
        } else if (yyjson_is_null(id_val)) {
            out_msg->has_id = 0;
        } else {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
    }

    yyjson_val *method_val = yyjson_obj_get(root, "method");
    yyjson_val *result_val = yyjson_obj_get(root, "result");
    yyjson_val *error_val = yyjson_obj_get(root, "error");

    if (method_val) {
        if (!yyjson_is_str(method_val) || result_val || error_val) {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        const char *m = yyjson_get_str(method_val);
        if (!m || m[0] == '\0') {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        yyjson_val *params_val = yyjson_obj_get(root, "params");
        if (params_val && !yyjson_is_obj(params_val) && !yyjson_is_arr(params_val)) {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        out_msg->method = m;
        out_msg->params = params_val;
        out_msg->kind = out_msg->has_id ? K93_JSONRPC_REQUEST : K93_JSONRPC_NOTIFICATION;
    } else if (error_val) {
        if (result_val || !yyjson_is_obj(error_val)) {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        yyjson_val *code_val = yyjson_obj_get(error_val, "code");
        yyjson_val *msg_val = yyjson_obj_get(error_val, "message");
        if (!code_val || (!yyjson_is_sint(code_val) && !yyjson_is_uint(code_val)) ||
            !msg_val || !yyjson_is_str(msg_val)) {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        if (yyjson_is_uint(code_val) && yyjson_get_uint(code_val) > (uint64_t)INT64_MAX) {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        out_msg->error_code = k93_val_as_i64(code_val, 0);
        out_msg->error_message = yyjson_get_str(msg_val);
        out_msg->error_data = yyjson_obj_get(error_val, "data");
        out_msg->kind = K93_JSONRPC_RESPONSE_ERROR;
    } else if (result_val) {
        if (!id_val) {
            yyjson_doc_free(doc);
            memset(out_msg, 0, sizeof(*out_msg));
            return -1;
        }
        out_msg->result = result_val;
        out_msg->kind = K93_JSONRPC_RESPONSE_RESULT;
    } else {
        yyjson_doc_free(doc);
        memset(out_msg, 0, sizeof(*out_msg));
        return -1;
    }

    out_msg->doc = doc;
    return 0;
}

void k93_jsonrpc_message_free(K93JSONRPCMessage *msg) {
    if (!msg) {
        return;
    }
    if (msg->doc) {
        yyjson_doc_free(msg->doc);
    }
    memset(msg, 0, sizeof(*msg));
}

/* =========================================================================
 * Streaming NDJSON Line Splitter
 * ========================================================================= */

int k93_ndjson_init(K93NDJSONScanner *sc, size_t max_line_bytes) {
    if (!sc) {
        return -1;
    }
    memset(sc, 0, sizeof(*sc));
    if (max_line_bytes == 0) {
        max_line_bytes = K93_NDJSON_DEFAULT_MAX_LINE;
    }
    if (max_line_bytes > SIZE_MAX - 2u) {
        return -1;
    }
    sc->max_line_bytes = max_line_bytes;
    return 0;
}

void k93_ndjson_free(K93NDJSONScanner *sc) {
    if (!sc) {
        return;
    }
    free(sc->buf);
    memset(sc, 0, sizeof(*sc));
}

void k93_ndjson_reset(K93NDJSONScanner *sc) {
    if (!sc) {
        return;
    }
    sc->len = 0;
    sc->skipping_oversized = 0;
}

static int k93_ndjson_ensure_cap(K93NDJSONScanner *sc, size_t needed) {
    if (needed <= sc->cap) {
        return 0;
    }
    size_t max_alloc = sc->max_line_bytes + 1u;
    if (needed > max_alloc) {
        return -1;
    }
    size_t new_cap = (sc->cap > 0) ? sc->cap : 256u;
    while (new_cap < needed) {
        if (new_cap > max_alloc / 2u) {
            new_cap = max_alloc;
            break;
        }
        new_cap *= 2u;
    }
    char *grown = (char *)realloc(sc->buf, new_cap);
    if (!grown) {
        return -1;
    }
    sc->buf = grown;
    sc->cap = new_cap;
    return 0;
}

static int k93_ndjson_is_blank(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c != ' ' && c != '\t' && c != '\r') {
            return 0;
        }
    }
    return 1;
}

int k93_ndjson_feed(K93NDJSONScanner *sc,
                    const char *chunk,
                    size_t chunk_len,
                    K93NDJSONLineCallback cb,
                    void *ctx) {
    if (!sc || !cb || sc->max_line_bytes == 0) {
        return -1;
    }
    if (chunk_len == 0) {
        return 0;
    }
    if (!chunk) {
        return -1;
    }

    int saw_overflow = 0;
    const char *p = chunk;
    size_t rem = chunk_len;

    while (rem > 0) {
        if (sc->skipping_oversized) {
            const char *nl = (const char *)memchr(p, '\n', rem);
            if (!nl) {
                return -2;
            }
            size_t adv = (size_t)(nl - p) + 1u;
            p += adv;
            rem -= adv;
            sc->skipping_oversized = 0;
            sc->len = 0;
            saw_overflow = 1;
            continue;
        }

        const char *nl = (const char *)memchr(p, '\n', rem);
        size_t seg_len = nl ? (size_t)(nl - p) : rem;
        size_t copy_len = seg_len;
        if (nl && copy_len > 0 && p[copy_len - 1u] == '\r') {
            copy_len--;
        }

        if (copy_len > sc->max_line_bytes - sc->len) {
            sc->len = 0;
            sc->lines_dropped++;
            saw_overflow = 1;
            if (nl) {
                size_t adv = seg_len + 1u;
                p += adv;
                rem -= adv;
                sc->skipping_oversized = 0;
                continue;
            }
            sc->skipping_oversized = 1;
            return -2;
        }

        if (copy_len > 0 || nl) {
            if (k93_ndjson_ensure_cap(sc, sc->len + copy_len + 1u) != 0) {
                return -1;
            }
            if (copy_len > 0) {
                memcpy(sc->buf + sc->len, p, copy_len);
                sc->len += copy_len;
            }
        }

        if (!nl) {
            break;
        }

        while (sc->len > 0 && sc->buf[sc->len - 1u] == '\r') {
            sc->len--;
        }
        sc->buf[sc->len] = '\0';

        size_t line_len = sc->len;
        sc->len = 0;

        size_t adv = seg_len + 1u;
        p += adv;
        rem -= adv;

        if (!k93_ndjson_is_blank(sc->buf, line_len)) {
            sc->lines_emitted++;
            if (cb(sc->buf, line_len, ctx) != 0) {
                return 1;
            }
        }
    }

    return saw_overflow ? -2 : 0;
}

int k93_ndjson_flush(K93NDJSONScanner *sc, K93NDJSONLineCallback cb, void *ctx) {
    if (!sc || !cb) {
        return -1;
    }
    if (sc->skipping_oversized) {
        sc->skipping_oversized = 0;
        sc->len = 0;
        return -2;
    }
    if (sc->len == 0 || !sc->buf) {
        return 0;
    }

    while (sc->len > 0 && sc->buf[sc->len - 1u] == '\r') {
        sc->len--;
    }
    sc->buf[sc->len] = '\0';

    size_t line_len = sc->len;
    sc->len = 0;

    if (!k93_ndjson_is_blank(sc->buf, line_len)) {
        sc->lines_emitted++;
        if (cb(sc->buf, line_len, ctx) != 0) {
            return 1;
        }
    }
    return 0;
}
