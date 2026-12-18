/*
 * K93TelemetryCore.c
 * K93ApplianceKit v2.0.0 - Pure-C99 Deep Postmortem Telemetry & Flight Recorder Core
 *
 * Strictly pure C99 + POSIX (compiles under clang & gcc -std=c99 -Wall -Wextra -Werror,
 * zero UIKit/Foundation/Apple headers, zero clock_gettime/os_unfair_lock).
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "core/K93TelemetryCore.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define K93_TEL_MAX_REGISTERED_SECRETS 16u
#define K93_TEL_MAX_SECRET_LEN         128u
#define K93_TEL_MAX_JSON_DEPTH         16
#define K93_TEL_MAX_EXPORT_BYTES       (8u * 1024u * 1024u)
#define K93_TEL_MAX_DISK_SCAN          256u
#define K93_TEL_CRASH_SIGNALS_COUNT    5u

/* =========================================================================
 * Internal Data Structures
 * ========================================================================= */

struct K93TelemetryCore {
    pthread_mutex_t mu;

    char     base_dir[384];
    char     telemetry_dir[448];
    char     app_name[64];
    char     app_version[32];

    bool     enable_disk_log;
    bool     fsync_on_error;
    uint32_t max_sessions;
    uint64_t max_total_bytes;
    uint64_t max_session_bytes;

    /* Bounded in-memory structured event ring buffer */
    K93TelemetryEvent *ring;
    uint32_t           ring_cap;
    uint32_t           ring_head;   /* index of oldest valid event */
    uint32_t           ring_count;  /* number of valid events in ring */
    uint64_t           next_seq;
    uint64_t           total_events;
    uint64_t           dropped_ring_events;

    /* Session & Postmortem Counters */
    char              session_id[64];
    char              session_path[512];
    char              last_base_id[48];
    unsigned int      last_base_suffix;
    int               session_fd;
    uint64_t          active_file_bytes;
    uint64_t          cached_disk_bytes;
    uint32_t          cached_disk_sessions;
    uint64_t          session_start_ms;
    uint64_t          last_event_ms;

    uint64_t          error_count;
    uint64_t          warn_count;
    uint64_t          memory_warning_count;
    uint64_t          crash_breadcrumb_count;
    uint64_t          dropped_frames_total;
    uint64_t          keyframe_requests_total;

    bool              has_last_error;
    K93TelemetryEvent last_error_event;

    K93TelemetryHistogram histograms[K93_TELEMETRY_METRIC_COUNT];

    bool              has_recovered_crash;
    char              recovered_crash_summary[256];
    char              last_state[64];

    /* Runtime ephemeral secret scrubbing table (zeroized on clear/destroy) */
    char              secrets[K93_TEL_MAX_REGISTERED_SECRETS][K93_TEL_MAX_SECRET_LEN];
    size_t            secret_lens[K93_TEL_MAX_REGISTERED_SECRETS];
    size_t            secret_count;

    /* Optional event observer (invoked outside mutex) */
    k93_telemetry_observer_cb observer_cb;
    void                     *observer_ctx;
};

typedef struct K93StrBuf {
    char  *data;
    size_t len;
    size_t cap;
    size_t limit;
    bool   failed;
} K93StrBuf;

/* Async-signal-safe global crash breadcrumb context (double-buffered for tear-free reads) */
static const int k93_crash_signals[K93_TEL_CRASH_SIGNALS_COUNT] = {
    SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE
};

typedef struct K93SigMetadata {
    char breadcrumb_path[512];
    char session_id[64];
    char app_name[64];
    char app_version[32];
    char last_state[64];
} K93SigMetadata;

static pthread_mutex_t          g_sig_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t    g_sig_installed = 0;
static volatile sig_atomic_t    g_in_signal_handler = 0;
static volatile sig_atomic_t    g_sig_active_slot = 0;
static struct sigaction         g_prev_sigactions[K93_TEL_CRASH_SIGNALS_COUNT];
static K93SigMetadata           g_sig_meta[2];
static unsigned long            g_export_tmp_seq = 0UL;

/* =========================================================================
 * Low-Level Portable Utilities
 * ========================================================================= */

static void k93_tel_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) {
        *p++ = 0u;
    }
}

static uint64_t k93_tel_now_ms(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) {
        return 0u;
    }
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)(tv.tv_usec / 1000);
}

static void k93_tel_copy_str(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) n = dst_cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int k93_tel_tolower(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
    return c;
}

static bool k93_tel_eq_ci_n(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    if (alen != blen) return false;
    for (size_t i = 0u; i < alen; i++) {
        if (k93_tel_tolower((unsigned char)a[i]) != k93_tel_tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool k93_tel_contains_ci_n(const char *hay, size_t hay_len, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0u) return true;
    if (!hay || hay_len < nlen) return false;
    for (size_t i = 0u; i + nlen <= hay_len; i++) {
        size_t j = 0u;
        while (j < nlen &&
               k93_tel_tolower((unsigned char)hay[i + j]) == k93_tel_tolower((unsigned char)needle[j])) {
            j++;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool k93_tel_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return false;
    return k93_tel_contains_ci_n(hay, strlen(hay), needle);
}

static bool k93_tel_is_finite(double v) {
    return isfinite(v) ? true : false;
}

static int k93_tel_write_all_fd(int fd, const void *buf, size_t len) {
    if (fd < 0) return -1;
    const uint8_t *p = (const uint8_t *)buf;
    size_t rem = len;
    while (rem > 0u) {
        ssize_t w = write(fd, p, rem);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        p += (size_t)w;
        rem -= (size_t)w;
    }
    return 0;
}

static int k93_tel_mkdir_p(const char *dir_path) {
    if (!dir_path || dir_path[0] == '\0') return -1;
    char tmp[512];
    size_t len = strlen(dir_path);
    if (len >= sizeof(tmp)) return -1;
    memcpy(tmp, dir_path, len + 1u);
    while (len > 1u && tmp[len - 1u] == '/') {
        tmp[--len] = '\0';
    }
    for (size_t i = 1u; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static void k93_tel_format_iso8601_ms(uint64_t ts_ms, char *out, size_t out_cap) {
    time_t secs = (time_t)(ts_ms / 1000u);
    unsigned int ms = (unsigned int)(ts_ms % 1000u);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
    if (gmtime_r(&secs, &tm_utc) == NULL) {
        k93_tel_copy_str(out, out_cap, "1970-01-01T00:00:00.000Z");
        return;
    }
    (void)snprintf(out, out_cap, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                   (unsigned int)((tm_utc.tm_year + 1900) & 0xFFFF),
                   (unsigned int)((tm_utc.tm_mon + 1) & 0xFF),
                   (unsigned int)(tm_utc.tm_mday & 0xFF),
                   (unsigned int)(tm_utc.tm_hour & 0xFF),
                   (unsigned int)(tm_utc.tm_min & 0xFF),
                   (unsigned int)(tm_utc.tm_sec & 0xFF),
                   ms % 1000u);
}

/* =========================================================================
 * Dynamic String Builder (Bounded Heap Buffer)
 * ========================================================================= */

static void k93_sb_init(K93StrBuf *sb, size_t initial_cap, size_t limit) {
    memset(sb, 0, sizeof(*sb));
    sb->limit = (limit > 0u) ? limit : K93_TEL_MAX_EXPORT_BYTES;
    if (initial_cap < 64u) initial_cap = 64u;
    if (initial_cap > sb->limit) initial_cap = sb->limit;
    sb->data = (char *)malloc(initial_cap);
    if (!sb->data) {
        sb->failed = true;
        return;
    }
    sb->cap = initial_cap;
    sb->len = 0u;
    sb->data[0] = '\0';
}

static void k93_sb_free(K93StrBuf *sb) {
    if (!sb) return;
    free(sb->data);
    sb->data = NULL;
    sb->len = 0u;
    sb->cap = 0u;
}

static bool k93_sb_reserve(K93StrBuf *sb, size_t extra) {
    if (sb->failed) return false;
    if (sb->limit == 0u || extra >= sb->limit || sb->len > (sb->limit - 1u) - extra) {
        sb->failed = true;
        return false;
    }
    size_t needed = sb->len + extra + 1u;
    if (needed <= sb->cap) return true;
    size_t next_cap = sb->cap ? sb->cap : 256u;
    while (next_cap < needed) {
        if (next_cap > sb->limit / 2u) {
            next_cap = sb->limit;
            break;
        }
        next_cap *= 2u;
    }
    if (next_cap < needed) next_cap = needed;
    char *grown = (char *)realloc(sb->data, next_cap);
    if (!grown) {
        sb->failed = true;
        return false;
    }
    sb->data = grown;
    sb->cap = next_cap;
    return true;
}

static void k93_sb_append_n(K93StrBuf *sb, const char *s, size_t n) {
    if (!s || n == 0u || sb->failed) return;
    if (!k93_sb_reserve(sb, n)) return;
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void k93_sb_append(K93StrBuf *sb, const char *s) {
    if (!s) return;
    k93_sb_append_n(sb, s, strlen(s));
}

static void k93_sb_append_ch(K93StrBuf *sb, char c) {
    if (sb->failed) return;
    if (!k93_sb_reserve(sb, 1u)) return;
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

static void k93_sb_append_json_str_n(K93StrBuf *sb, const char *s, size_t n) {
    k93_sb_append_ch(sb, '"');
    for (size_t i = 0u; i < n && !sb->failed; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  k93_sb_append_n(sb, "\\\"", 2u); break;
            case '\\': k93_sb_append_n(sb, "\\\\", 2u); break;
            case '\b': k93_sb_append_n(sb, "\\b", 2u);  break;
            case '\f': k93_sb_append_n(sb, "\\f", 2u);  break;
            case '\n': k93_sb_append_n(sb, "\\n", 2u);  break;
            case '\r': k93_sb_append_n(sb, "\\r", 2u);  break;
            case '\t': k93_sb_append_n(sb, "\\t", 2u);  break;
            default:
                if (c < 0x20u) {
                    char esc[8];
                    int en = snprintf(esc, sizeof(esc), "\\u%04x", (unsigned int)c);
                    if (en > 0) k93_sb_append_n(sb, esc, (size_t)en);
                } else {
                    k93_sb_append_ch(sb, (char)c);
                }
                break;
        }
    }
    k93_sb_append_ch(sb, '"');
}

static void k93_sb_append_json_str(K93StrBuf *sb, const char *s) {
    if (!s) {
        k93_sb_append_n(sb, "\"\"", 2u);
        return;
    }
    k93_sb_append_json_str_n(sb, s, strlen(s));
}

static void k93_sb_append_snprintf_buf(K93StrBuf *sb, const char *buf, size_t cap, int n) {
    if (n <= 0 || cap == 0u) return;
    size_t actual = ((size_t)n >= cap) ? (cap - 1u) : (size_t)n;
    k93_sb_append_n(sb, buf, actual);
}

static void k93_sb_append_double(K93StrBuf *sb, double v) {
    char num[64];
    if (!k93_tel_is_finite(v)) {
        k93_sb_append_n(sb, "0", 1u);
        return;
    }
    int n = (fabs(v) < 1e15)
        ? snprintf(num, sizeof(num), "%.3f", v)
        : snprintf(num, sizeof(num), "%.6g", v);
    k93_sb_append_snprintf_buf(sb, num, sizeof(num), n);
}

/* =========================================================================
 * Enum Name Helpers
 * ========================================================================= */

const char *k93_telemetry_level_name(K93TelemetryLevel level) {
    switch (level) {
        case K93_TELEMETRY_LEVEL_DEBUG: return "DEBUG";
        case K93_TELEMETRY_LEVEL_INFO:  return "INFO";
        case K93_TELEMETRY_LEVEL_WARN:  return "WARN";
        case K93_TELEMETRY_LEVEL_ERROR: return "ERROR";
        case K93_TELEMETRY_LEVEL_FATAL: return "FATAL";
        default:                        return "INFO";
    }
}

const char *k93_telemetry_category_name(K93TelemetryCategory category) {
    switch (category) {
        case K93_TELEMETRY_CAT_LIFECYCLE: return "lifecycle";
        case K93_TELEMETRY_CAT_STATE:     return "state";
        case K93_TELEMETRY_CAT_NETWORK:   return "network";
        case K93_TELEMETRY_CAT_AUTH:      return "auth";
        case K93_TELEMETRY_CAT_PROTOCOL:  return "protocol";
        case K93_TELEMETRY_CAT_PERF:      return "perf";
        case K93_TELEMETRY_CAT_MEMORY:    return "memory";
        case K93_TELEMETRY_CAT_CRASH:     return "crash";
        case K93_TELEMETRY_CAT_UI:        return "ui";
        case K93_TELEMETRY_CAT_CUSTOM:    return "custom";
        default:                          return "custom";
    }
}

const char *k93_telemetry_metric_name(K93TelemetryMetricKind metric) {
    switch (metric) {
        case K93_TELEMETRY_METRIC_FPS:       return "fps";
        case K93_TELEMETRY_METRIC_RTT_MS:    return "rtt_ms";
        case K93_TELEMETRY_METRIC_DECODE_MS: return "decode_ms";
        case K93_TELEMETRY_METRIC_UPLOAD_MS: return "upload_ms";
        case K93_TELEMETRY_METRIC_MBPS:      return "mbps";
        case K93_TELEMETRY_METRIC_RSS_MB:    return "rss_mb";
        default:                             return "unknown";
    }
}

/* =========================================================================
 * Automatic Secret Redaction Engine
 * ========================================================================= */

bool k93_telemetry_key_is_sensitive(const char *key, size_t key_len) {
    if (!key || key_len == 0u) return false;

    /* Explicit non-secret telemetry metadata allowlist */
    static const char * const k_safe_keys[] = {
        "keyframe",
        "keyframes",
        "keyframe_requests",
        "keyframe_requests_total",
        "keyframe_requests_delta",
        "keyframe_count",
        "keyframe_interval",
        "keyboard",
        "keycode",
        "key_code",
        "hotkey",
        "key_event",
        "auth_method",
        "auth_type",
        "auth_scheme",
        "auth_mode",
        "auth_result",
        "auth_status",
        "auth_stage",
        "auth_error",
        "auth_ms"
    };
    for (size_t i = 0u; i < sizeof(k_safe_keys) / sizeof(k_safe_keys[0]); i++) {
        if (k93_tel_eq_ci_n(key, key_len, k_safe_keys[i])) {
            return false;
        }
    }

    /* Sensitive field substrings (case-insensitive) */
    static const char * const k_sensitive_substrings[] = {
        "password",
        "passwd",
        "passphrase",
        "token",
        "secret",
        "auth",
        "bearer",
        "cookie",
        "credential",
        "key"
    };
    for (size_t i = 0u; i < sizeof(k_sensitive_substrings) / sizeof(k_sensitive_substrings[0]); i++) {
        if (k93_tel_contains_ci_n(key, key_len, k_sensitive_substrings[i])) {
            return true;
        }
    }

    /* Exact or delimited short secret names (avoid false matches like ping_ms) */
    if (k93_tel_eq_ci_n(key, key_len, "pwd") ||
        k93_tel_eq_ci_n(key, key_len, "pin") ||
        k93_tel_eq_ci_n(key, key_len, "pincode") ||
        k93_tel_eq_ci_n(key, key_len, "pin_code") ||
        k93_tel_eq_ci_n(key, key_len, "pair_pin")) {
        return true;
    }
    if (key_len >= 4u) {
        if (k93_tel_contains_ci_n(key, key_len, "_pwd") ||
            k93_tel_contains_ci_n(key, key_len, "pwd_") ||
            k93_tel_contains_ci_n(key, key_len, "_pin") ||
            k93_tel_contains_ci_n(key, key_len, "pin_")) {
            return true;
        }
    }
    return false;
}

static void k93_out_append_n(char *dst, size_t dst_cap, size_t *pos, const char *s, size_t n) {
    if (!dst || dst_cap == 0u || !pos) return;
    if (*pos >= dst_cap - 1u) return;
    size_t avail = (dst_cap - 1u) - *pos;
    if (n > avail) n = avail;
    if (n > 0u) {
        memcpy(dst + *pos, s, n);
        *pos += n;
    }
    dst[*pos] = '\0';
}

static void k93_out_append_ch(char *dst, size_t dst_cap, size_t *pos, char c) {
    if (!dst || dst_cap == 0u || !pos) return;
    if (*pos >= dst_cap - 1u) return;
    dst[(*pos)++] = c;
    dst[*pos] = '\0';
}

static bool k93_is_ident_char(unsigned char c) {
    return (isalnum(c) || c == '_' || c == '-' || c == '.');
}

static bool k93_is_word_boundary_prev(const char *src, size_t i) {
    if (i == 0u) return true;
    unsigned char prev = (unsigned char)src[i - 1u];
    return !k93_is_ident_char(prev);
}

static bool k93_is_val_delim(unsigned char c) {
    return (c == '\0' || c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '&' || c == ';' || c == ',' || c == '"' || c == '\'' ||
            c == ')' || c == ']' || c == '}');
}

static bool k93_starts_ci(const char *s, size_t rem, const char *prefix) {
    size_t plen = strlen(prefix);
    if (rem < plen) return false;
    for (size_t i = 0u; i < plen; i++) {
        if (k93_tel_tolower((unsigned char)s[i]) != k93_tel_tolower((unsigned char)prefix[i])) {
            return false;
        }
    }
    return true;
}

size_t k93_telemetry_redact_text(const char *src, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0u) return 0u;
    dst[0] = '\0';
    if (!src) return 0u;

    size_t slen = strlen(src);
    size_t pos = 0u;
    size_t i = 0u;
    static const char k_redacted[] = "[REDACTED]";
    static const char k_redacted_pk[] = "[REDACTED_PRIVATE_KEY]";

    while (i < slen && pos < dst_cap - 1u) {
        /* 1. PEM private key block detection (split literal avoids static secret-scanner false positive) */
        if (src[i] == '-' && (slen - i) >= 11u && memcmp(src + i, "-----BEGIN ", 11u) == 0) {
            const char *line_end = strstr(src + i, "-----");
            const char *hdr_end = line_end ? strstr(line_end + 5, "-----") : NULL;
            if (hdr_end) {
                size_t hdr_len = (size_t)(hdr_end - (src + i)) + 5u;
                if (k93_tel_contains_ci_n(src + i, hdr_len, "PRIVATE KEY")) {
                    const char *end_marker = strstr(src + i + hdr_len, "-----END ");
                    if (end_marker) {
                        const char *tail = strstr(end_marker + 9, "-----");
                        i = tail ? (size_t)((tail + 5) - src) : slen;
                    } else {
                        i = slen;
                    }
                    k93_out_append_n(dst, dst_cap, &pos, k_redacted_pk, sizeof(k_redacted_pk) - 1u);
                    continue;
                }
            }
        }

        /* 2. URL embedded credentials: scheme://user:pass@host -> scheme://[REDACTED]@host */
        if (src[i] == ':' && (i + 2u) < slen && src[i + 1u] == '/' && src[i + 2u] == '/') {
            k93_out_append_n(dst, dst_cap, &pos, "://", 3u);
            i += 3u;
            size_t scan = i;
            size_t at_pos = 0u;
            while (scan < slen) {
                unsigned char c = (unsigned char)src[scan];
                if (c == '@') {
                    at_pos = scan;
                    break;
                }
                if (c == '/' || c == '?' || c == '#' || c <= 0x20u || c == '"' || c == '\'') {
                    break;
                }
                scan++;
            }
            if (at_pos > i) {
                k93_out_append_n(dst, dst_cap, &pos, k_redacted, sizeof(k_redacted) - 1u);
                k93_out_append_ch(dst, dst_cap, &pos, '@');
                i = at_pos + 1u;
            }
            continue;
        }

        /* 3. Auth schemes: "Bearer <tok>", "Basic <b64>", "Digest <...>" */
        if (k93_is_word_boundary_prev(src, i)) {
            size_t rem = slen - i;
            size_t scheme_len = 0u;
            if (k93_starts_ci(src + i, rem, "bearer "))      scheme_len = 6u;
            else if (k93_starts_ci(src + i, rem, "basic "))  scheme_len = 5u;
            else if (k93_starts_ci(src + i, rem, "digest ")) scheme_len = 6u;

            if (scheme_len > 0u) {
                k93_out_append_n(dst, dst_cap, &pos, src + i, scheme_len);
                i += scheme_len;
                while (i < slen && (src[i] == ' ' || src[i] == '\t')) {
                    k93_out_append_ch(dst, dst_cap, &pos, src[i]);
                    i++;
                }
                while (i < slen && !k93_is_val_delim((unsigned char)src[i])) {
                    i++;
                }
                k93_out_append_n(dst, dst_cap, &pos, k_redacted, sizeof(k_redacted) - 1u);
                continue;
            }
        }

        /* 4. Sensitive key=value or key: value pairs (including quoted keys like "password": "...") */
        if (k93_is_word_boundary_prev(src, i) && isalpha((unsigned char)src[i])) {
            size_t kstart = i;
            size_t kend = i;
            while (kend < slen && k93_is_ident_char((unsigned char)src[kend])) {
                kend++;
            }
            size_t klen = kend - kstart;
            size_t sep = kend;
            if (kstart > 0u && sep < slen &&
                ((src[kstart - 1u] == '"' && src[sep] == '"') ||
                 (src[kstart - 1u] == '\'' && src[sep] == '\''))) {
                sep++;
            }
            while (sep < slen && (src[sep] == ' ' || src[sep] == '\t')) {
                sep++;
            }
            if (klen > 0u && sep < slen && (src[sep] == '=' || src[sep] == ':') &&
                k93_telemetry_key_is_sensitive(src + kstart, klen)) {
                char sep_ch = src[sep];
                /* Copy key and separator plus any spaces immediately after separator */
                size_t val_start = sep + 1u;
                while (val_start < slen && (src[val_start] == ' ' || src[val_start] == '\t')) {
                    val_start++;
                }
                k93_out_append_n(dst, dst_cap, &pos, src + kstart, val_start - kstart);
                i = val_start;

                if (i < slen && (src[i] == '"' || src[i] == '\'')) {
                    char q = src[i++];
                    k93_out_append_ch(dst, dst_cap, &pos, q);
                    while (i < slen && src[i] != q) {
                        if (src[i] == '\\' && i + 1u < slen) {
                            i += 2u;
                        } else {
                            i++;
                        }
                    }
                    k93_out_append_n(dst, dst_cap, &pos, k_redacted, sizeof(k_redacted) - 1u);
                    if (i < slen && src[i] == q) {
                        k93_out_append_ch(dst, dst_cap, &pos, q);
                        i++;
                    }
                } else {
                    bool is_header_line = (sep_ch == ':') &&
                        (k93_tel_contains_ci_n(src + kstart, klen, "authorization") ||
                         k93_tel_contains_ci_n(src + kstart, klen, "cookie"));
                    if (is_header_line) {
                        while (i < slen && src[i] != '\r' && src[i] != '\n' && src[i] != '"') {
                            i++;
                        }
                    } else {
                        /* If value begins with "Bearer ", "Basic ", or "Digest ", consume scheme + token */
                        size_t rem_v = slen - i;
                        size_t sch = 0u;
                        if (k93_starts_ci(src + i, rem_v, "bearer "))      sch = 6u;
                        else if (k93_starts_ci(src + i, rem_v, "basic "))  sch = 5u;
                        else if (k93_starts_ci(src + i, rem_v, "digest ")) sch = 6u;
                        if (sch > 0u) {
                            i += sch;
                            while (i < slen && (src[i] == ' ' || src[i] == '\t')) i++;
                        }
                        while (i < slen && !k93_is_val_delim((unsigned char)src[i])) {
                            i++;
                        }
                    }
                    k93_out_append_n(dst, dst_cap, &pos, k_redacted, sizeof(k_redacted) - 1u);
                }
                continue;
            }
        }

        k93_out_append_ch(dst, dst_cap, &pos, src[i++]);
    }

    return pos;
}

static size_t k93_scrub_registered_secrets_locked(const K93TelemetryCore *core,
                                                  const char *src,
                                                  char *dst,
                                                  size_t dst_cap) {
    if (!dst || dst_cap == 0u) return 0u;
    dst[0] = '\0';
    if (!src) return 0u;
    if (!core || core->secret_count == 0u) {
        k93_tel_copy_str(dst, dst_cap, src);
        return strlen(dst);
    }

    static const char k_redacted[] = "[REDACTED]";
    size_t slen = strlen(src);
    size_t pos = 0u;
    size_t i = 0u;
    while (i < slen && pos < dst_cap - 1u) {
        size_t matched_len = 0u;
        for (size_t s = 0u; s < core->secret_count; s++) {
            size_t mlen = core->secret_lens[s];
            if (mlen > 0u && mlen <= (slen - i) && memcmp(src + i, core->secrets[s], mlen) == 0) {
                if (mlen > matched_len) matched_len = mlen;
            }
        }
        if (matched_len > 0u) {
            k93_out_append_n(dst, dst_cap, &pos, k_redacted, sizeof(k_redacted) - 1u);
            i += matched_len;
        } else {
            k93_out_append_ch(dst, dst_cap, &pos, src[i++]);
        }
    }
    return pos;
}

size_t k93_telemetry_redact_text_for_core(K93TelemetryCore *core,
                                          const char *src,
                                          char *dst,
                                          size_t dst_cap) {
    if (!dst || dst_cap == 0u) return 0u;
    dst[0] = '\0';
    if (!src) return 0u;

    char stack_tmp[1024];
    size_t tmp_cap = (dst_cap > sizeof(stack_tmp)) ? dst_cap : sizeof(stack_tmp);
    if (tmp_cap > 65536u) tmp_cap = 65536u;
    char *tmp = (tmp_cap <= sizeof(stack_tmp)) ? stack_tmp : (char *)malloc(tmp_cap);
    if (!tmp) {
        tmp = stack_tmp;
        tmp_cap = sizeof(stack_tmp);
    }

    k93_telemetry_redact_text(src, tmp, tmp_cap);
    size_t n = 0u;
    if (!core) {
        k93_tel_copy_str(dst, dst_cap, tmp);
        n = strlen(dst);
    } else {
        pthread_mutex_lock(&core->mu);
        n = k93_scrub_registered_secrets_locked(core, tmp, dst, dst_cap);
        pthread_mutex_unlock(&core->mu);
    }
    k93_tel_secure_zero(tmp, tmp_cap);
    if (tmp != stack_tmp) {
        free(tmp);
    }
    return n;
}

/* ---- Strict Recursive-Descent JSON Redactor ---- */

typedef struct K93JSONRedactor {
    const char             *src;
    size_t                  len;
    size_t                  idx;
    K93StrBuf               out;
    const K93TelemetryCore *core; /* optional, already locked when non-NULL */
    bool                    error;
} K93JSONRedactor;

static void k93_jr_skip_ws(K93JSONRedactor *r) {
    while (r->idx < r->len) {
        unsigned char c = (unsigned char)r->src[r->idx];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            r->idx++;
        } else {
            break;
        }
    }
}

static bool k93_jr_parse_string_raw(K93JSONRedactor *r, char *out_unesc, size_t cap, size_t *out_len) {
    if (r->idx >= r->len || r->src[r->idx] != '"') {
        r->error = true;
        return false;
    }
    r->idx++;
    size_t pos = 0u;
    while (r->idx < r->len) {
        char c = r->src[r->idx++];
        if (c == '"') {
            if (out_unesc && cap > 0u) out_unesc[pos] = '\0';
            if (out_len) *out_len = pos;
            return true;
        }
        if (c == '\\') {
            if (r->idx >= r->len) {
                r->error = true;
                return false;
            }
            char esc = r->src[r->idx++];
            char decoded = esc;
            switch (esc) {
                case '"':  decoded = '"';  break;
                case '\\': decoded = '\\'; break;
                case '/':  decoded = '/';  break;
                case 'b':  decoded = '\b'; break;
                case 'f':  decoded = '\f'; break;
                case 'n':  decoded = '\n'; break;
                case 'r':  decoded = '\r'; break;
                case 't':  decoded = '\t'; break;
                case 'u':
                    if (r->idx + 4u > r->len) {
                        r->error = true;
                        return false;
                    }
                    /* Preserve ASCII subset for \u00XX, else emit '?' */
                    {
                        unsigned int val = 0u;
                        for (int h = 0; h < 4; h++) {
                            char hc = r->src[r->idx++];
                            val <<= 4;
                            if (hc >= '0' && hc <= '9') val |= (unsigned int)(hc - '0');
                            else if (hc >= 'a' && hc <= 'f') val |= (unsigned int)(hc - 'a' + 10);
                            else if (hc >= 'A' && hc <= 'F') val |= (unsigned int)(hc - 'A' + 10);
                            else {
                                r->error = true;
                                return false;
                            }
                        }
                        decoded = (val >= 0x20u && val < 0x7Fu) ? (char)val : '?';
                    }
                    break;
                default:
                    r->error = true;
                    return false;
            }
            if (out_unesc && cap > 0u && pos < cap - 1u) {
                out_unesc[pos++] = decoded;
            }
        } else {
            if ((unsigned char)c < 0x20u) {
                r->error = true;
                return false;
            }
            if (out_unesc && cap > 0u && pos < cap - 1u) {
                out_unesc[pos++] = c;
            }
        }
    }
    r->error = true;
    return false;
}

static bool k93_jr_walk_value(K93JSONRedactor *r, bool redact_value, int depth);

static bool k93_jr_walk_object(K93JSONRedactor *r, bool redact_all, int depth) {
    if (depth > K93_TEL_MAX_JSON_DEPTH || r->idx >= r->len || r->src[r->idx] != '{') {
        r->error = true;
        return false;
    }
    r->idx++;
    if (!redact_all) k93_sb_append_ch(&r->out, '{');
    k93_jr_skip_ws(r);
    if (r->idx < r->len && r->src[r->idx] == '}') {
        r->idx++;
        if (!redact_all) k93_sb_append_ch(&r->out, '}');
        return true;
    }

    bool first = true;
    while (r->idx < r->len && !r->error) {
        k93_jr_skip_ws(r);
        char key[128];
        size_t klen = 0u;
        if (!k93_jr_parse_string_raw(r, key, sizeof(key), &klen)) return false;

        k93_jr_skip_ws(r);
        if (r->idx >= r->len || r->src[r->idx] != ':') {
            r->error = true;
            return false;
        }
        r->idx++;
        k93_jr_skip_ws(r);

        bool sensitive = redact_all || k93_telemetry_key_is_sensitive(key, klen);
        if (!redact_all) {
            if (!first) k93_sb_append_ch(&r->out, ',');
            k93_sb_append_json_str_n(&r->out, key, klen);
            k93_sb_append_ch(&r->out, ':');
        }
        first = false;

        if (!redact_all && sensitive) {
            /* Consume full value without emitting it, then emit "[REDACTED]" */
            if (!k93_jr_walk_value(r, true, depth + 1)) return false;
            k93_sb_append(&r->out, "\"[REDACTED]\"");
        } else {
            if (!k93_jr_walk_value(r, redact_all, depth + 1)) return false;
        }

        k93_jr_skip_ws(r);
        if (r->idx < r->len && r->src[r->idx] == ',') {
            r->idx++;
            continue;
        }
        if (r->idx < r->len && r->src[r->idx] == '}') {
            r->idx++;
            if (!redact_all) k93_sb_append_ch(&r->out, '}');
            return true;
        }
        r->error = true;
        return false;
    }
    r->error = true;
    return false;
}

static bool k93_jr_walk_array(K93JSONRedactor *r, bool redact_all, int depth) {
    if (depth > K93_TEL_MAX_JSON_DEPTH || r->idx >= r->len || r->src[r->idx] != '[') {
        r->error = true;
        return false;
    }
    r->idx++;
    if (!redact_all) k93_sb_append_ch(&r->out, '[');
    k93_jr_skip_ws(r);
    if (r->idx < r->len && r->src[r->idx] == ']') {
        r->idx++;
        if (!redact_all) k93_sb_append_ch(&r->out, ']');
        return true;
    }
    bool first = true;
    while (r->idx < r->len && !r->error) {
        k93_jr_skip_ws(r);
        if (!redact_all && !first) k93_sb_append_ch(&r->out, ',');
        first = false;
        if (!k93_jr_walk_value(r, redact_all, depth + 1)) return false;
        k93_jr_skip_ws(r);
        if (r->idx < r->len && r->src[r->idx] == ',') {
            r->idx++;
            continue;
        }
        if (r->idx < r->len && r->src[r->idx] == ']') {
            r->idx++;
            if (!redact_all) k93_sb_append_ch(&r->out, ']');
            return true;
        }
        r->error = true;
        return false;
    }
    r->error = true;
    return false;
}

static bool k93_jr_walk_value(K93JSONRedactor *r, bool redact_all, int depth) {
    if (depth > K93_TEL_MAX_JSON_DEPTH) {
        r->error = true;
        return false;
    }
    k93_jr_skip_ws(r);
    if (r->idx >= r->len) {
        r->error = true;
        return false;
    }
    char c = r->src[r->idx];
    if (c == '{') return k93_jr_walk_object(r, redact_all, depth);
    if (c == '[') return k93_jr_walk_array(r, redact_all, depth);
    if (c == '"') {
        char val[512];
        size_t vlen = 0u;
        if (!k93_jr_parse_string_raw(r, val, sizeof(val), &vlen)) {
            k93_tel_secure_zero(val, sizeof(val));
            return false;
        }
        if (!redact_all) {
            char red1[512];
            char red2[512];
            k93_telemetry_redact_text(val, red1, sizeof(red1));
            if (r->core && r->core->secret_count > 0u) {
                k93_scrub_registered_secrets_locked(r->core, red1, red2, sizeof(red2));
                k93_sb_append_json_str(&r->out, red2);
                k93_tel_secure_zero(red2, sizeof(red2));
            } else {
                k93_sb_append_json_str(&r->out, red1);
            }
            k93_tel_secure_zero(red1, sizeof(red1));
        }
        k93_tel_secure_zero(val, sizeof(val));
        return true;
    }
    if (c == 't' && (r->len - r->idx) >= 4u && memcmp(r->src + r->idx, "true", 4u) == 0) {
        r->idx += 4u;
        if (!redact_all) k93_sb_append_n(&r->out, "true", 4u);
        return true;
    }
    if (c == 'f' && (r->len - r->idx) >= 5u && memcmp(r->src + r->idx, "false", 5u) == 0) {
        r->idx += 5u;
        if (!redact_all) k93_sb_append_n(&r->out, "false", 5u);
        return true;
    }
    if (c == 'n' && (r->len - r->idx) >= 4u && memcmp(r->src + r->idx, "null", 4u) == 0) {
        r->idx += 4u;
        if (!redact_all) k93_sb_append_n(&r->out, "null", 4u);
        return true;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        size_t start = r->idx;
        if (r->src[r->idx] == '-') r->idx++;
        if (r->idx >= r->len || !isdigit((unsigned char)r->src[r->idx])) {
            r->error = true;
            return false;
        }
        while (r->idx < r->len && isdigit((unsigned char)r->src[r->idx])) r->idx++;
        if (r->idx < r->len && r->src[r->idx] == '.') {
            r->idx++;
            if (r->idx >= r->len || !isdigit((unsigned char)r->src[r->idx])) {
                r->error = true;
                return false;
            }
            while (r->idx < r->len && isdigit((unsigned char)r->src[r->idx])) r->idx++;
        }
        if (r->idx < r->len && (r->src[r->idx] == 'e' || r->src[r->idx] == 'E')) {
            r->idx++;
            if (r->idx < r->len && (r->src[r->idx] == '+' || r->src[r->idx] == '-')) r->idx++;
            if (r->idx >= r->len || !isdigit((unsigned char)r->src[r->idx])) {
                r->error = true;
                return false;
            }
            while (r->idx < r->len && isdigit((unsigned char)r->src[r->idx])) r->idx++;
        }
        if (!redact_all) {
            k93_sb_append_n(&r->out, r->src + start, r->idx - start);
        }
        return true;
    }
    r->error = true;
    return false;
}

static size_t k93_redact_json_internal(const K93TelemetryCore *core_locked,
                                       const char *src_json,
                                       char *dst,
                                       size_t dst_cap) {
    if (!dst || dst_cap == 0u) return 0u;
    dst[0] = '\0';
    if (!src_json || src_json[0] == '\0') return 0u;

    K93JSONRedactor r;
    memset(&r, 0, sizeof(r));
    r.src = src_json;
    r.len = strlen(src_json);
    r.idx = 0u;
    r.core = core_locked;
    k93_sb_init(&r.out, r.len + 64u, dst_cap + 1024u);

    k93_jr_skip_ws(&r);
    bool ok = false;
    if (r.idx < r.len && r.src[r.idx] == '{') {
        ok = k93_jr_walk_object(&r, false, 0);
        if (ok) {
            k93_jr_skip_ws(&r);
            if (r.idx != r.len) ok = false;
        }
    }

    if (ok && !r.error && !r.out.failed && r.out.data && r.out.len < dst_cap) {
        memcpy(dst, r.out.data, r.out.len + 1u);
        size_t final_len = r.out.len;
        k93_sb_free(&r.out);
        return final_len;
    }
    k93_sb_free(&r.out);

    /* Fallback: wrap redacted text as valid {"raw":"..."} JSON object */
    char red1[384];
    char red2[384];
    k93_telemetry_redact_text(src_json, red1, sizeof(red1));
    const char *final_raw = red1;
    if (core_locked && core_locked->secret_count > 0u) {
        k93_scrub_registered_secrets_locked(core_locked, red1, red2, sizeof(red2));
        final_raw = red2;
    }
    K93StrBuf fb;
    k93_sb_init(&fb, dst_cap, dst_cap + 256u);
    k93_sb_append(&fb, "{\"raw\":");
    k93_sb_append_json_str(&fb, final_raw);
    k93_sb_append_ch(&fb, '}');
    k93_tel_secure_zero(red1, sizeof(red1));
    k93_tel_secure_zero(red2, sizeof(red2));
    if (!fb.failed && fb.data) {
        if (fb.len < dst_cap) {
            memcpy(dst, fb.data, fb.len + 1u);
            size_t fl = fb.len;
            k93_sb_free(&fb);
            return fl;
        }
        /* Truncate safely into valid JSON if dst_cap is very small */
        k93_tel_copy_str(dst, dst_cap, "{}");
    } else {
        k93_tel_copy_str(dst, dst_cap, "{}");
    }
    k93_sb_free(&fb);
    return strlen(dst);
}

size_t k93_telemetry_redact_json(const char *src_json, char *dst, size_t dst_cap) {
    return k93_redact_json_internal(NULL, src_json, dst, dst_cap);
}

int k93_telemetry_register_secret(K93TelemetryCore *core, const char *secret) {
    if (!core || !secret) return -1;
    size_t slen = strlen(secret);
    if (slen < 4u) return 0; /* Ignore trivially short strings that would corrupt normal words */
    if (slen >= K93_TEL_MAX_SECRET_LEN) slen = K93_TEL_MAX_SECRET_LEN - 1u;

    pthread_mutex_lock(&core->mu);
    for (size_t i = 0u; i < core->secret_count; i++) {
        if (core->secret_lens[i] == slen && memcmp(core->secrets[i], secret, slen) == 0) {
            pthread_mutex_unlock(&core->mu);
            return 0;
        }
    }
    if (core->secret_count >= K93_TEL_MAX_REGISTERED_SECRETS) {
        /* Evict oldest secret cleanly */
        k93_tel_secure_zero(core->secrets[0], sizeof(core->secrets[0]));
        memmove(core->secrets[0], core->secrets[1],
                (K93_TEL_MAX_REGISTERED_SECRETS - 1u) * sizeof(core->secrets[0]));
        memmove(&core->secret_lens[0], &core->secret_lens[1],
                (K93_TEL_MAX_REGISTERED_SECRETS - 1u) * sizeof(core->secret_lens[0]));
        core->secret_count = K93_TEL_MAX_REGISTERED_SECRETS - 1u;
    }
    size_t slot = core->secret_count++;
    memcpy(core->secrets[slot], secret, slen);
    core->secrets[slot][slen] = '\0';
    core->secret_lens[slot] = slen;
    pthread_mutex_unlock(&core->mu);
    return 0;
}

void k93_telemetry_clear_secrets(K93TelemetryCore *core) {
    if (!core) return;
    pthread_mutex_lock(&core->mu);
    k93_tel_secure_zero(core->secrets, sizeof(core->secrets));
    memset(core->secret_lens, 0, sizeof(core->secret_lens));
    core->secret_count = 0u;
    pthread_mutex_unlock(&core->mu);
}

/* =========================================================================
 * Performance Histograms (Exact p50 / p95 / p99 Math)
 * ========================================================================= */

void k93_telemetry_hist_init(K93TelemetryHistogram *hist) {
    if (!hist) return;
    memset(hist, 0, sizeof(*hist));
}

void k93_telemetry_hist_add(K93TelemetryHistogram *hist, double value) {
    if (!hist || !k93_tel_is_finite(value)) return;
    hist->samples[hist->head] = value;
    hist->head = (hist->head + 1u) % K93_TELEMETRY_HIST_MAX_SAMPLES;
    if (hist->count < K93_TELEMETRY_HIST_MAX_SAMPLES) {
        hist->count++;
    }
    hist->total_samples++;
    hist->last_val = value;
}

static int k93_cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    if (da < db) return -1;
    if (da > db) return 1;
    return 0;
}

static double k93_percentile_sorted(const double *sorted, uint32_t n, double p) {
    if (n == 0u) return 0.0;
    if (n == 1u) return sorted[0];
    if (p <= 0.0) return sorted[0];
    if (p >= 1.0) return sorted[n - 1u];
    double rank = p * (double)(n - 1u);
    uint32_t lo = (uint32_t)rank;
    uint32_t hi = (lo + 1u < n) ? (lo + 1u) : lo;
    double frac = rank - (double)lo;
    return sorted[lo] + frac * (sorted[hi] - sorted[lo]);
}

void k93_telemetry_hist_stats(const K93TelemetryHistogram *hist,
                              K93TelemetryHistStats *out_stats) {
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!hist || hist->count == 0u) return;

    uint32_t n = hist->count;
    if (n > K93_TELEMETRY_HIST_MAX_SAMPLES) n = K93_TELEMETRY_HIST_MAX_SAMPLES;
    double sorted[K93_TELEMETRY_HIST_MAX_SAMPLES];
    double sum = 0.0;
    for (uint32_t i = 0u; i < n; i++) {
        sorted[i] = hist->samples[i];
        sum += sorted[i];
    }
    qsort(sorted, (size_t)n, sizeof(double), k93_cmp_double);

    out_stats->total_samples = hist->total_samples;
    out_stats->window_count = n;
    out_stats->min_val = sorted[0];
    out_stats->max_val = sorted[n - 1u];
    out_stats->mean_val = sum / (double)n;
    out_stats->p50 = k93_percentile_sorted(sorted, n, 0.50);
    out_stats->p95 = k93_percentile_sorted(sorted, n, 0.95);
    out_stats->p99 = k93_percentile_sorted(sorted, n, 0.99);
    out_stats->last_val = hist->last_val;
}

void k93_telemetry_perf_snapshot_init(K93TelemetryPerfSnapshot *snap) {
    if (!snap) return;
    snap->fps = -1.0;
    snap->rtt_ms = -1.0;
    snap->decode_ms = -1.0;
    snap->upload_ms = -1.0;
    snap->mbps = -1.0;
    snap->rss_mb = -1.0;
    snap->dropped_frames_delta = 0u;
    snap->keyframe_requests_delta = 0u;
}

/* =========================================================================
 * Disk Session Scanning, Rotation & Strict Quota Pruning
 * ========================================================================= */

static bool k93_is_session_jsonl_name(const char *name) {
    if (!name) return false;
    size_t n = strlen(name);
    if (n < 15u || n >= 96u) return false;
    if (memcmp(name, "session_", 8u) != 0) return false;
    if (memcmp(name + n - 6u, ".jsonl", 6u) != 0) return false;
    for (size_t i = 8u; i < n - 6u; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '_' || c == '-')) return false;
    }
    return true;
}

static int k93_cmp_session_oldest_first(const void *a, const void *b) {
    const K93TelemetrySessionInfo *sa = (const K93TelemetrySessionInfo *)a;
    const K93TelemetrySessionInfo *sb = (const K93TelemetrySessionInfo *)b;
    if (sa->mtime_epoch < sb->mtime_epoch) return -1;
    if (sa->mtime_epoch > sb->mtime_epoch) return 1;
    return strcmp(sa->session_id, sb->session_id);
}

static int k93_cmp_session_newest_first(const void *a, const void *b) {
    return -k93_cmp_session_oldest_first(a, b);
}

static size_t k93_scan_sessions_locked(const K93TelemetryCore *core,
                                       K93TelemetrySessionInfo *out_list,
                                       size_t cap,
                                       uint64_t *out_total_bytes) {
    if (out_total_bytes) *out_total_bytes = 0u;
    if (!core || !core->enable_disk_log || core->telemetry_dir[0] == '\0') return 0u;

    DIR *dir = opendir(core->telemetry_dir);
    if (!dir) return 0u;

    size_t total_count = 0u;
    size_t written = 0u;
    uint64_t total = 0u;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (!k93_is_session_jsonl_name(ent->d_name)) continue;

        char full[512];
        int pn = snprintf(full, sizeof(full), "%s/%s", core->telemetry_dir, ent->d_name);
        if (pn <= 0 || (size_t)pn >= sizeof(full)) continue;

        struct stat st;
        if (lstat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        uint64_t fsize = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
        total += fsize;
        total_count++;

        if (out_list && written < cap) {
            K93TelemetrySessionInfo *info = &out_list[written];
            memset(info, 0, sizeof(*info));
            k93_tel_copy_str(info->filename, sizeof(info->filename), ent->d_name);
            size_t id_len = strlen(ent->d_name) - 6u; /* strip ".jsonl" */
            if (id_len >= sizeof(info->session_id)) id_len = sizeof(info->session_id) - 1u;
            memcpy(info->session_id, ent->d_name, id_len);
            info->session_id[id_len] = '\0';
            k93_tel_copy_str(info->path, sizeof(info->path), full);
            info->size_bytes = fsize;
            info->mtime_epoch = (st.st_mtime > 0) ? (uint64_t)st.st_mtime : 0u;
            info->is_active = (core->session_id[0] != '\0' &&
                               strcmp(info->session_id, core->session_id) == 0);
            written++;
        }
    }
    closedir(dir);
    if (out_total_bytes) *out_total_bytes = total;
    return out_list ? written : total_count;
}

static void k93_prune_disk_locked(K93TelemetryCore *core) {
    if (!core || !core->enable_disk_log || core->telemetry_dir[0] == '\0') return;

    K93TelemetrySessionInfo *list = (K93TelemetrySessionInfo *)calloc(
        K93_TEL_MAX_DISK_SCAN, sizeof(K93TelemetrySessionInfo));
    if (!list) return;
    uint64_t total_bytes = 0u;
    size_t count = k93_scan_sessions_locked(core, list, K93_TEL_MAX_DISK_SCAN, &total_bytes);
    if (count == 0u) {
        free(list);
        core->cached_disk_bytes = 0u;
        core->cached_disk_sessions = 0u;
        return;
    }

    qsort(list, count, sizeof(list[0]), k93_cmp_session_oldest_first);

    size_t remaining = count;
    for (size_t i = 0u; i < count; i++) {
        if (remaining <= core->max_sessions && total_bytes <= core->max_total_bytes) {
            break;
        }
        if (list[i].is_active) {
            continue;
        }
        if (unlink(list[i].path) == 0) {
            if (total_bytes >= list[i].size_bytes) {
                total_bytes -= list[i].size_bytes;
            } else {
                total_bytes = 0u;
            }
            if (remaining > 0u) remaining--;
        }
    }
    free(list);
    core->cached_disk_bytes = total_bytes;
    core->cached_disk_sessions = (uint32_t)remaining;
}

static void k93_sync_sig_metadata_locked(const K93TelemetryCore *core) {
    if (!core) return;
    pthread_mutex_lock(&g_sig_mu);
    if (g_sig_installed) {
        int cur = (g_sig_active_slot == 0) ? 0 : 1;
        int next = 1 - cur;
        g_sig_meta[next] = g_sig_meta[cur];
        k93_tel_copy_str(g_sig_meta[next].session_id, sizeof(g_sig_meta[next].session_id), core->session_id);
        k93_tel_copy_str(g_sig_meta[next].app_name, sizeof(g_sig_meta[next].app_name), core->app_name);
        k93_tel_copy_str(g_sig_meta[next].app_version, sizeof(g_sig_meta[next].app_version), core->app_version);
        k93_tel_copy_str(g_sig_meta[next].last_state, sizeof(g_sig_meta[next].last_state), core->last_state);
        __sync_synchronize();
        g_sig_active_slot = next;
    }
    pthread_mutex_unlock(&g_sig_mu);
}

static int k93_open_new_session_file_locked(K93TelemetryCore *core) {
    if (!core) return -1;

    uint64_t now_ms = k93_tel_now_ms();
    time_t secs = (time_t)(now_ms / 1000u);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
    (void)gmtime_r(&secs, &tm_utc);

    char base_id[80];
    (void)snprintf(base_id, sizeof(base_id), "session_%04u%02u%02u_%02u%02u%02u",
                   (unsigned int)((tm_utc.tm_year + 1900) & 0xFFFF),
                   (unsigned int)((tm_utc.tm_mon + 1) & 0xFF),
                   (unsigned int)(tm_utc.tm_mday & 0xFF),
                   (unsigned int)(tm_utc.tm_hour & 0xFF),
                   (unsigned int)(tm_utc.tm_min & 0xFF),
                   (unsigned int)(tm_utc.tm_sec & 0xFF));

    if (!core->enable_disk_log || core->telemetry_dir[0] == '\0') {
        k93_tel_copy_str(core->session_id, sizeof(core->session_id), base_id);
        core->session_path[0] = '\0';
        core->session_fd = -1;
        core->active_file_bytes = 0u;
        core->session_start_ms = now_ms;
        k93_sync_sig_metadata_locked(core);
        return 0;
    }

    if (k93_tel_mkdir_p(core->telemetry_dir) != 0) {
        return -1;
    }

    if (core->session_fd >= 0) {
        (void)fsync(core->session_fd);
        close(core->session_fd);
        core->session_fd = -1;
    }

    char cand_id[96];
    char cand_path[640];
    int fd = -1;
    unsigned int start_suffix = 0u;
    if (strcmp(base_id, core->last_base_id) == 0) {
        start_suffix = core->last_base_suffix + 1u;
    } else {
        k93_tel_copy_str(core->last_base_id, sizeof(core->last_base_id), base_id);
        core->last_base_suffix = 0u;
    }
    unsigned int chosen_suffix = start_suffix;
    for (unsigned int suffix = start_suffix; suffix < 10000u; suffix++) {
        if (suffix == 0u) {
            k93_tel_copy_str(cand_id, sizeof(cand_id), base_id);
        } else {
            (void)snprintf(cand_id, sizeof(cand_id), "%.44s_%04u", base_id, suffix % 10000u);
        }
        int pn = snprintf(cand_path, sizeof(cand_path), "%s/%s.jsonl", core->telemetry_dir, cand_id);
        if (pn <= 0 || (size_t)pn >= sizeof(core->session_path)) return -1;

        fd = open(cand_path, O_CREAT | O_EXCL | O_WRONLY | O_APPEND, 0600);
        if (fd >= 0) {
            chosen_suffix = suffix;
            break;
        }
        if (errno != EEXIST) return -1;
    }
    if (fd < 0) return -1;
    core->last_base_suffix = chosen_suffix;

#ifdef FD_CLOEXEC
    {
        int fl = fcntl(fd, F_GETFD, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
    }
#endif

    core->session_fd = fd;
    core->active_file_bytes = 0u;
    core->session_start_ms = now_ms;
    k93_tel_copy_str(core->session_id, sizeof(core->session_id), cand_id);
    k93_tel_copy_str(core->session_path, sizeof(core->session_path), cand_path);

    k93_prune_disk_locked(core);
    k93_sync_sig_metadata_locked(core);
    return 0;
}

/* =========================================================================
 * Event Serialization (Strict Single-Line JSONL)
 * ========================================================================= */

static void k93_append_event_json(K93StrBuf *sb,
                                  const K93TelemetryEvent *ev,
                                  const char *session_id,
                                  const char *app_name) {
    char iso[80];
    k93_tel_format_iso8601_ms(ev->timestamp_ms, iso, sizeof(iso));

    char head[256];
    int hn = snprintf(head, sizeof(head),
                      "{\"seq\":%llu,\"ts\":\"%s\",\"ts_ms\":%llu,\"level\":\"%s\",\"cat\":\"%s\"",
                      (unsigned long long)ev->seq,
                      iso,
                      (unsigned long long)ev->timestamp_ms,
                      k93_telemetry_level_name(ev->level),
                      k93_telemetry_category_name(ev->category));
    k93_sb_append_snprintf_buf(sb, head, sizeof(head), hn);

    if (app_name && app_name[0] != '\0') {
        k93_sb_append(sb, ",\"app\":");
        k93_sb_append_json_str(sb, app_name);
    }
    if (session_id && session_id[0] != '\0') {
        k93_sb_append(sb, ",\"session_id\":");
        k93_sb_append_json_str(sb, session_id);
    }
    k93_sb_append(sb, ",\"sub\":");
    k93_sb_append_json_str(sb, ev->subsystem);
    k93_sb_append(sb, ",\"event\":");
    k93_sb_append_json_str(sb, ev->event_name);

    if (ev->error_code != 0) {
        char ebuf[48];
        int en = snprintf(ebuf, sizeof(ebuf), ",\"err\":%d", (int)ev->error_code);
        k93_sb_append_snprintf_buf(sb, ebuf, sizeof(ebuf), en);
    }
    if (ev->sys_errno != 0) {
        char ebuf[48];
        int en = snprintf(ebuf, sizeof(ebuf), ",\"errno\":%d", (int)ev->sys_errno);
        k93_sb_append_snprintf_buf(sb, ebuf, sizeof(ebuf), en);
    }
    if (ev->duration_ms >= 0.0 && k93_tel_is_finite(ev->duration_ms)) {
        k93_sb_append(sb, ",\"dur_ms\":");
        k93_sb_append_double(sb, ev->duration_ms);
    }
    if (ev->message[0] != '\0') {
        k93_sb_append(sb, ",\"msg\":");
        k93_sb_append_json_str(sb, ev->message);
    }
    if (ev->fields_json[0] != '\0') {
        k93_sb_append(sb, ",\"fields\":");
        k93_sb_append(sb, ev->fields_json);
    }
    k93_sb_append_ch(sb, '}');
}

static void k93_append_hist_json(K93StrBuf *sb, const K93TelemetryHistStats *st) {
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "{\"total\":%llu,\"count\":%u,\"min\":",
                     (unsigned long long)st->total_samples,
                     (unsigned int)st->window_count);
    k93_sb_append_snprintf_buf(sb, buf, sizeof(buf), n);
    k93_sb_append_double(sb, st->min_val);
    k93_sb_append(sb, ",\"max\":");
    k93_sb_append_double(sb, st->max_val);
    k93_sb_append(sb, ",\"mean\":");
    k93_sb_append_double(sb, st->mean_val);
    k93_sb_append(sb, ",\"p50\":");
    k93_sb_append_double(sb, st->p50);
    k93_sb_append(sb, ",\"p95\":");
    k93_sb_append_double(sb, st->p95);
    k93_sb_append(sb, ",\"p99\":");
    k93_sb_append_double(sb, st->p99);
    k93_sb_append(sb, ",\"last\":");
    k93_sb_append_double(sb, st->last_val);
    k93_sb_append_ch(sb, '}');
}

static void k93_append_summary_json(K93StrBuf *sb, const K93TelemetryPostmortemSummary *sum) {
    k93_sb_append(sb, "{\"app\":");
    k93_sb_append_json_str(sb, sum->app_name);
    k93_sb_append(sb, ",\"version\":");
    k93_sb_append_json_str(sb, sum->app_version);
    k93_sb_append(sb, ",\"session_id\":");
    k93_sb_append_json_str(sb, sum->session_id);

    char nums[768];
    int nn = snprintf(nums, sizeof(nums),
                      ",\"session_start_ms\":%llu,\"last_event_ms\":%llu,\"duration_ms\":%llu"
                      ",\"total_events\":%llu,\"ring_count\":%u,\"ring_capacity\":%u"
                      ",\"dropped_ring_events\":%llu,\"error_count\":%llu,\"warn_count\":%llu"
                      ",\"memory_warning_count\":%llu,\"crash_breadcrumb_count\":%llu"
                      ",\"dropped_frames_total\":%llu,\"keyframe_requests_total\":%llu"
                      ",\"disk_session_count\":%u,\"disk_total_bytes\":%llu"
                      ",\"has_recovered_crash\":%s",
                      (unsigned long long)sum->session_start_ms,
                      (unsigned long long)sum->last_event_ms,
                      (unsigned long long)sum->duration_ms,
                      (unsigned long long)sum->total_events,
                      (unsigned int)sum->ring_count,
                      (unsigned int)sum->ring_capacity,
                      (unsigned long long)sum->dropped_ring_events,
                      (unsigned long long)sum->error_count,
                      (unsigned long long)sum->warn_count,
                      (unsigned long long)sum->memory_warning_count,
                      (unsigned long long)sum->crash_breadcrumb_count,
                      (unsigned long long)sum->dropped_frames_total,
                      (unsigned long long)sum->keyframe_requests_total,
                      (unsigned int)sum->disk_session_count,
                      (unsigned long long)sum->disk_total_bytes,
                      sum->has_recovered_crash ? "true" : "false");
    k93_sb_append_snprintf_buf(sb, nums, sizeof(nums), nn);

    k93_sb_append(sb, ",\"recovered_crash\":");
    k93_sb_append_json_str(sb, sum->recovered_crash_summary);

    k93_sb_append(sb, ",\"last_error\":");
    if (sum->has_last_error) {
        k93_append_event_json(sb, &sum->last_error_event, sum->session_id, sum->app_name);
    } else {
        k93_sb_append(sb, "null");
    }

    k93_sb_append(sb, ",\"metrics\":{");
    for (int m = 0; m < (int)K93_TELEMETRY_METRIC_COUNT; m++) {
        if (m > 0) k93_sb_append_ch(sb, ',');
        k93_sb_append_json_str(sb, k93_telemetry_metric_name((K93TelemetryMetricKind)m));
        k93_sb_append_ch(sb, ':');
        k93_append_hist_json(sb, &sum->metrics[m]);
    }
    k93_sb_append(sb, "}}");
}

static void k93_write_event_to_disk_locked(K93TelemetryCore *core,
                                           const K93TelemetryEvent *ev) {
    if (!core || !core->enable_disk_log) return;
    if (core->session_fd < 0) {
        if (k93_open_new_session_file_locked(core) != 0) return;
    }

    K93StrBuf line;
    k93_sb_init(&line, 512u, 4096u);
    k93_append_event_json(&line, ev, core->session_id, core->app_name);
    k93_sb_append_ch(&line, '\n');

    if (!line.failed && line.data && line.len > 0u) {
        if (core->active_file_bytes > 0u &&
            core->active_file_bytes + (uint64_t)line.len > core->max_session_bytes) {
            if (k93_open_new_session_file_locked(core) == 0) {
                /* Re-serialize with the newly rotated session_id so JSONL matches filename */
                k93_sb_free(&line);
                k93_sb_init(&line, 512u, 4096u);
                k93_append_event_json(&line, ev, core->session_id, core->app_name);
                k93_sb_append_ch(&line, '\n');
            }
        }
        if (!line.failed && line.data && line.len > 0u && core->session_fd >= 0) {
            if (k93_tel_write_all_fd(core->session_fd, line.data, line.len) == 0) {
                core->active_file_bytes += (uint64_t)line.len;
                core->cached_disk_bytes += (uint64_t)line.len;
                if (core->fsync_on_error && ev->level >= K93_TELEMETRY_LEVEL_ERROR) {
                    (void)fsync(core->session_fd);
                }
                if (core->cached_disk_bytes > core->max_total_bytes ||
                    core->cached_disk_sessions > core->max_sessions) {
                    k93_prune_disk_locked(core);
                }
            }
        }
    }
    k93_sb_free(&line);
}

/* =========================================================================
 * Core Lifecycle & Configuration
 * ========================================================================= */

void k93_telemetry_config_init(K93TelemetryConfig *cfg,
                               const char *base_dir,
                               const char *app_name,
                               const char *app_version) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->base_dir = base_dir;
    cfg->app_name = (app_name && app_name[0] != '\0') ? app_name : "K93App";
    cfg->app_version = (app_version && app_version[0] != '\0') ? app_version : "2.0.0";
    cfg->ring_capacity = K93_TELEMETRY_DEFAULT_RING_CAPACITY;
    cfg->max_sessions = K93_TELEMETRY_DEFAULT_MAX_SESSIONS;
    cfg->max_total_bytes = K93_TELEMETRY_DEFAULT_MAX_TOTAL_BYTES;
    cfg->max_session_bytes = 0u; /* Auto-derived from max_total_bytes & max_sessions */
    cfg->enable_disk_log = (base_dir != NULL && base_dir[0] != '\0');
    cfg->append_subdir = true;
    cfg->recover_crash_breadcrumb = true;
    cfg->fsync_on_error = true;
}

K93TelemetryCore *k93_telemetry_create(const K93TelemetryConfig *cfg) {
    K93TelemetryConfig def_cfg;
    if (!cfg) {
        k93_telemetry_config_init(&def_cfg, NULL, "K93App", "2.0.0");
        cfg = &def_cfg;
    }

    K93TelemetryCore *core = (K93TelemetryCore *)calloc(1u, sizeof(K93TelemetryCore));
    if (!core) return NULL;

    if (pthread_mutex_init(&core->mu, NULL) != 0) {
        free(core);
        return NULL;
    }

    uint32_t rcap = cfg->ring_capacity;
    if (rcap == 0u) rcap = K93_TELEMETRY_DEFAULT_RING_CAPACITY;
    if (rcap < K93_TELEMETRY_MIN_RING_CAPACITY) rcap = K93_TELEMETRY_MIN_RING_CAPACITY;
    if (rcap > K93_TELEMETRY_MAX_RING_CAPACITY) rcap = K93_TELEMETRY_MAX_RING_CAPACITY;

    core->ring = (K93TelemetryEvent *)calloc((size_t)rcap, sizeof(K93TelemetryEvent));
    if (!core->ring) {
        pthread_mutex_destroy(&core->mu);
        free(core);
        return NULL;
    }
    core->ring_cap = rcap;
    core->session_fd = -1;
    core->next_seq = 1u;

    k93_tel_copy_str(core->app_name, sizeof(core->app_name),
                     (cfg->app_name && cfg->app_name[0] != '\0') ? cfg->app_name : "K93App");
    k93_tel_copy_str(core->app_version, sizeof(core->app_version),
                     (cfg->app_version && cfg->app_version[0] != '\0') ? cfg->app_version : "2.0.0");
    k93_tel_copy_str(core->last_state, sizeof(core->last_state), "init");

    core->max_sessions = (cfg->max_sessions > 0u) ? cfg->max_sessions : K93_TELEMETRY_DEFAULT_MAX_SESSIONS;
    core->max_total_bytes = (cfg->max_total_bytes >= 2048u)
        ? cfg->max_total_bytes
        : K93_TELEMETRY_DEFAULT_MAX_TOTAL_BYTES;

    if (cfg->max_session_bytes > 0u) {
        core->max_session_bytes = cfg->max_session_bytes;
    } else {
        uint64_t div = (core->max_sessions >= 2u) ? (uint64_t)core->max_sessions : 2u;
        core->max_session_bytes = core->max_total_bytes / div;
    }
    if (core->max_session_bytes < 1024u) {
        core->max_session_bytes = 1024u;
    }
    if (core->max_sessions >= 2u && core->max_session_bytes > core->max_total_bytes / 2u) {
        core->max_session_bytes = core->max_total_bytes / 2u;
    }
    if (core->max_session_bytes > core->max_total_bytes) {
        core->max_session_bytes = core->max_total_bytes;
    }

    core->fsync_on_error = cfg->fsync_on_error;
    core->enable_disk_log = (cfg->enable_disk_log && cfg->base_dir && cfg->base_dir[0] != '\0');

    if (core->enable_disk_log) {
        k93_tel_copy_str(core->base_dir, sizeof(core->base_dir), cfg->base_dir);
        size_t blen = strlen(core->base_dir);
        while (blen > 1u && core->base_dir[blen - 1u] == '/') {
            core->base_dir[--blen] = '\0';
        }
        bool already_has_subdir = false;
        size_t sub_len = strlen(K93_TELEMETRY_SUBDIR_NAME);
        if (blen >= sub_len && strcmp(core->base_dir + blen - sub_len, K93_TELEMETRY_SUBDIR_NAME) == 0 &&
            (blen == sub_len || core->base_dir[blen - sub_len - 1u] == '/')) {
            already_has_subdir = true;
        }
        if (cfg->append_subdir && !already_has_subdir) {
            (void)snprintf(core->telemetry_dir, sizeof(core->telemetry_dir),
                           "%s/%s", core->base_dir, K93_TELEMETRY_SUBDIR_NAME);
        } else {
            k93_tel_copy_str(core->telemetry_dir, sizeof(core->telemetry_dir), core->base_dir);
        }
    }

    for (int m = 0; m < (int)K93_TELEMETRY_METRIC_COUNT; m++) {
        k93_telemetry_hist_init(&core->histograms[m]);
    }

    pthread_mutex_lock(&core->mu);
    (void)k93_open_new_session_file_locked(core);
    pthread_mutex_unlock(&core->mu);

    K93StrBuf start_sb;
    k93_sb_init(&start_sb, 192u, 384u);
    k93_sb_append(&start_sb, "{\"version\":");
    k93_sb_append_json_str(&start_sb, core->app_version);
    {
        char tail[160];
        int tn = snprintf(tail, sizeof(tail),
                          ",\"ring_cap\":%u,\"max_sessions\":%u,\"max_total_bytes\":%llu}",
                          (unsigned int)core->ring_cap,
                          (unsigned int)core->max_sessions,
                          (unsigned long long)core->max_total_bytes);
        k93_sb_append_snprintf_buf(&start_sb, tail, sizeof(tail), tn);
    }
    (void)k93_telemetry_log(core,
                            K93_TELEMETRY_LEVEL_INFO,
                            K93_TELEMETRY_CAT_LIFECYCLE,
                            "telemetry",
                            "session_start",
                            0,
                            0,
                            -1.0,
                            "Telemetry flight recorder session started",
                            (!start_sb.failed && start_sb.data) ? start_sb.data : NULL);
    k93_sb_free(&start_sb);

    if (cfg->recover_crash_breadcrumb && core->enable_disk_log) {
        (void)k93_telemetry_recover_crash_breadcrumb(core, NULL, 0u);
    }

    return core;
}

void k93_telemetry_destroy(K93TelemetryCore *core) {
    if (!core) return;

    pthread_mutex_lock(&core->mu);
    if (core->session_fd >= 0) {
        (void)fsync(core->session_fd);
        close(core->session_fd);
        core->session_fd = -1;
    }
    k93_tel_secure_zero(core->secrets, sizeof(core->secrets));
    free(core->ring);
    core->ring = NULL;
    pthread_mutex_unlock(&core->mu);

    pthread_mutex_destroy(&core->mu);
    free(core);
}

int k93_telemetry_flush(K93TelemetryCore *core) {
    if (!core) return -1;
    pthread_mutex_lock(&core->mu);
    int rc = 0;
    if (core->session_fd >= 0) {
        if (fsync(core->session_fd) != 0) {
            rc = -1;
        }
    }
    pthread_mutex_unlock(&core->mu);
    return rc;
}

int k93_telemetry_rotate_session(K93TelemetryCore *core, const char *reason) {
    if (!core) return -1;
    pthread_mutex_lock(&core->mu);
    int rc = k93_open_new_session_file_locked(core);
    pthread_mutex_unlock(&core->mu);

    if (rc == 0) {
        (void)k93_telemetry_log(core,
                                K93_TELEMETRY_LEVEL_INFO,
                                K93_TELEMETRY_CAT_LIFECYCLE,
                                "telemetry",
                                "session_rotated",
                                0,
                                0,
                                -1.0,
                                (reason && reason[0] != '\0') ? reason : "Rotated telemetry session",
                                NULL);
    }
    return rc;
}

void k93_telemetry_set_observer(K93TelemetryCore *core,
                                k93_telemetry_observer_cb cb,
                                void *user_ctx) {
    if (!core) return;
    pthread_mutex_lock(&core->mu);
    core->observer_cb = cb;
    core->observer_ctx = user_ctx;
    pthread_mutex_unlock(&core->mu);
}

void k93_telemetry_set_last_state(K93TelemetryCore *core, const char *state_str) {
    if (!core || !state_str) return;
    char redacted[64];
    k93_telemetry_redact_text(state_str, redacted, sizeof(redacted));
    pthread_mutex_lock(&core->mu);
    k93_scrub_registered_secrets_locked(core, redacted, core->last_state, sizeof(core->last_state));
    k93_sync_sig_metadata_locked(core);
    pthread_mutex_unlock(&core->mu);
    k93_tel_secure_zero(redacted, sizeof(redacted));
}

/* =========================================================================
 * Structured Event Logging
 * ========================================================================= */

uint64_t k93_telemetry_log(K93TelemetryCore *core,
                           K93TelemetryLevel level,
                           K93TelemetryCategory category,
                           const char *subsystem,
                           const char *event_name,
                           int32_t error_code,
                           int32_t sys_errno,
                           double duration_ms,
                           const char *message,
                           const char *fields_json) {
    if (!core) return 0u;

    K93TelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ms = k93_tel_now_ms();
    ev.level = level;
    ev.category = category;
    ev.error_code = error_code;
    ev.sys_errno = sys_errno;
    ev.duration_ms = k93_tel_is_finite(duration_ms) ? duration_ms : -1.0;

    k93_tel_copy_str(ev.subsystem, sizeof(ev.subsystem),
                     (subsystem && subsystem[0] != '\0') ? subsystem : "app");
    k93_tel_copy_str(ev.event_name, sizeof(ev.event_name),
                     (event_name && event_name[0] != '\0') ? event_name : "event");

    char red_msg[sizeof(ev.message)];
    if (message && message[0] != '\0') {
        k93_telemetry_redact_text(message, red_msg, sizeof(red_msg));
    } else {
        red_msg[0] = '\0';
    }

    k93_telemetry_observer_cb obs_cb = NULL;
    void *obs_ctx = NULL;

    pthread_mutex_lock(&core->mu);

    if (red_msg[0] != '\0') {
        k93_scrub_registered_secrets_locked(core, red_msg, ev.message, sizeof(ev.message));
        k93_tel_secure_zero(red_msg, sizeof(red_msg));
    }
    if (fields_json && fields_json[0] != '\0') {
        (void)k93_redact_json_internal(core, fields_json, ev.fields_json, sizeof(ev.fields_json));
    }

    ev.seq = core->next_seq++;
    core->total_events++;
    core->last_event_ms = ev.timestamp_ms;

    if (level >= K93_TELEMETRY_LEVEL_ERROR) {
        core->error_count++;
        core->has_last_error = true;
        core->last_error_event = ev;
    } else if (level == K93_TELEMETRY_LEVEL_WARN) {
        core->warn_count++;
    }
    if (category == K93_TELEMETRY_CAT_MEMORY) {
        core->memory_warning_count++;
    }
    if (category == K93_TELEMETRY_CAT_CRASH) {
        core->crash_breadcrumb_count++;
    }

    /* Ring insertion with oldest-event eviction */
    if (core->ring && core->ring_cap > 0u) {
        if (core->ring_count < core->ring_cap) {
            uint32_t tail = (core->ring_head + core->ring_count) % core->ring_cap;
            core->ring[tail] = ev;
            core->ring_count++;
        } else {
            core->ring[core->ring_head] = ev;
            core->ring_head = (core->ring_head + 1u) % core->ring_cap;
            core->dropped_ring_events++;
        }
    }

    k93_write_event_to_disk_locked(core, &ev);

    obs_cb = core->observer_cb;
    obs_ctx = core->observer_ctx;
    pthread_mutex_unlock(&core->mu);

    if (obs_cb) {
        obs_cb(&ev, obs_ctx);
    }
    return ev.seq;
}

uint64_t k93_telemetry_log_state(K93TelemetryCore *core,
                                 const char *subsystem,
                                 const char *from_state,
                                 const char *to_state,
                                 const char *reason) {
    if (!core) return 0u;
    const char *from_s = (from_state && from_state[0] != '\0') ? from_state : "unknown";
    const char *to_s = (to_state && to_state[0] != '\0') ? to_state : "unknown";
    k93_telemetry_set_last_state(core, to_s);

    K93StrBuf fb;
    k93_sb_init(&fb, 192u, 512u);
    k93_sb_append(&fb, "{\"from\":");
    k93_sb_append_json_str(&fb, from_s);
    k93_sb_append(&fb, ",\"to\":");
    k93_sb_append_json_str(&fb, to_s);
    if (reason && reason[0] != '\0') {
        k93_sb_append(&fb, ",\"reason\":");
        k93_sb_append_json_str(&fb, reason);
    }
    k93_sb_append_ch(&fb, '}');

    char msg[192];
    if (reason && reason[0] != '\0') {
        (void)snprintf(msg, sizeof(msg), "%s -> %s (%s)", from_s, to_s, reason);
    } else {
        (void)snprintf(msg, sizeof(msg), "%s -> %s", from_s, to_s);
    }

    uint64_t seq = k93_telemetry_log(core,
                                     K93_TELEMETRY_LEVEL_INFO,
                                     K93_TELEMETRY_CAT_STATE,
                                     subsystem ? subsystem : "state",
                                     "state_transition",
                                     0,
                                     0,
                                     -1.0,
                                     msg,
                                     (!fb.failed && fb.data) ? fb.data : NULL);
    k93_sb_free(&fb);
    return seq;
}

uint64_t k93_telemetry_log_net_stage(K93TelemetryCore *core,
                                     const char *subsystem,
                                     const char *stage,
                                     const char *host,
                                     uint16_t port,
                                     double duration_ms,
                                     int32_t error_code,
                                     int32_t sys_errno,
                                     const char *detail) {
    if (!core) return 0u;
    const char *stg = (stage && stage[0] != '\0') ? stage : "connect";
    K93TelemetryLevel lvl = (error_code != 0 || sys_errno != 0)
        ? K93_TELEMETRY_LEVEL_ERROR
        : K93_TELEMETRY_LEVEL_INFO;

    K93StrBuf fb;
    k93_sb_init(&fb, 256u, 512u);
    k93_sb_append(&fb, "{\"stage\":");
    k93_sb_append_json_str(&fb, stg);
    if (host && host[0] != '\0') {
        k93_sb_append(&fb, ",\"host\":");
        k93_sb_append_json_str(&fb, host);
    }
    if (port > 0u) {
        char pbuf[32];
        int pn = snprintf(pbuf, sizeof(pbuf), ",\"port\":%u", (unsigned int)port);
        k93_sb_append_snprintf_buf(&fb, pbuf, sizeof(pbuf), pn);
    }
    k93_sb_append_ch(&fb, '}');

    char ev_name[64];
    (void)snprintf(ev_name, sizeof(ev_name), "net_%s", stg);

    uint64_t seq = k93_telemetry_log(core,
                                     lvl,
                                     K93_TELEMETRY_CAT_NETWORK,
                                     subsystem ? subsystem : "net",
                                     ev_name,
                                     error_code,
                                     sys_errno,
                                     duration_ms,
                                     detail,
                                     (!fb.failed && fb.data) ? fb.data : NULL);
    k93_sb_free(&fb);
    return seq;
}

uint64_t k93_telemetry_log_memory_pressure(K93TelemetryCore *core,
                                           int32_t tier,
                                           uint64_t current_rss_bytes,
                                           uint64_t peak_rss_bytes,
                                           uint64_t budget_bytes) {
    if (!core) return 0u;
    double cur_mb = (double)current_rss_bytes / (1024.0 * 1024.0);
    double peak_mb = (double)peak_rss_bytes / (1024.0 * 1024.0);
    double budget_mb = (double)budget_bytes / (1024.0 * 1024.0);

    if (current_rss_bytes > 0u) {
        k93_telemetry_record_metric(core, K93_TELEMETRY_METRIC_RSS_MB, cur_mb);
    }

    K93TelemetryLevel lvl = (tier >= 3 || (budget_bytes > 0u && current_rss_bytes > budget_bytes))
        ? K93_TELEMETRY_LEVEL_ERROR
        : K93_TELEMETRY_LEVEL_WARN;

    char fields[256];
    (void)snprintf(fields, sizeof(fields),
                   "{\"tier\":%d,\"rss_mb\":%.2f,\"peak_rss_mb\":%.2f,\"budget_mb\":%.2f}",
                   (int)tier, cur_mb, peak_mb, budget_mb);

    char msg[192];
    (void)snprintf(msg, sizeof(msg),
                   "Memory pressure tier %d: RSS %.2f MB (peak %.2f MB, budget %.2f MB)",
                   (int)tier, cur_mb, peak_mb, budget_mb);

    return k93_telemetry_log(core,
                             lvl,
                             K93_TELEMETRY_CAT_MEMORY,
                             "memory",
                             "memory_pressure",
                             tier,
                             0,
                             -1.0,
                             msg,
                             fields);
}

void k93_telemetry_record_metric(K93TelemetryCore *core,
                                 K93TelemetryMetricKind metric,
                                 double value) {
    if (!core || metric < 0 || metric >= K93_TELEMETRY_METRIC_COUNT) return;
    if (!k93_tel_is_finite(value)) return;
    pthread_mutex_lock(&core->mu);
    k93_telemetry_hist_add(&core->histograms[metric], value);
    pthread_mutex_unlock(&core->mu);
}

uint64_t k93_telemetry_record_perf_snapshot(K93TelemetryCore *core,
                                            const char *subsystem,
                                            const K93TelemetryPerfSnapshot *snap,
                                            const char *extra_fields_json) {
    if (!core || !snap) return 0u;

    K93TelemetryHistStats stats[K93_TELEMETRY_METRIC_COUNT];
    uint64_t dropped_total = 0u;
    uint64_t kf_total = 0u;

    pthread_mutex_lock(&core->mu);
    if (snap->fps >= 0.0 && k93_tel_is_finite(snap->fps)) {
        k93_telemetry_hist_add(&core->histograms[K93_TELEMETRY_METRIC_FPS], snap->fps);
    }
    if (snap->rtt_ms >= 0.0 && k93_tel_is_finite(snap->rtt_ms)) {
        k93_telemetry_hist_add(&core->histograms[K93_TELEMETRY_METRIC_RTT_MS], snap->rtt_ms);
    }
    if (snap->decode_ms >= 0.0 && k93_tel_is_finite(snap->decode_ms)) {
        k93_telemetry_hist_add(&core->histograms[K93_TELEMETRY_METRIC_DECODE_MS], snap->decode_ms);
    }
    if (snap->upload_ms >= 0.0 && k93_tel_is_finite(snap->upload_ms)) {
        k93_telemetry_hist_add(&core->histograms[K93_TELEMETRY_METRIC_UPLOAD_MS], snap->upload_ms);
    }
    if (snap->mbps >= 0.0 && k93_tel_is_finite(snap->mbps)) {
        k93_telemetry_hist_add(&core->histograms[K93_TELEMETRY_METRIC_MBPS], snap->mbps);
    }
    if (snap->rss_mb >= 0.0 && k93_tel_is_finite(snap->rss_mb)) {
        k93_telemetry_hist_add(&core->histograms[K93_TELEMETRY_METRIC_RSS_MB], snap->rss_mb);
    }
    core->dropped_frames_total += snap->dropped_frames_delta;
    core->keyframe_requests_total += snap->keyframe_requests_delta;
    dropped_total = core->dropped_frames_total;
    kf_total = core->keyframe_requests_total;

    for (int m = 0; m < (int)K93_TELEMETRY_METRIC_COUNT; m++) {
        k93_telemetry_hist_stats(&core->histograms[m], &stats[m]);
    }
    pthread_mutex_unlock(&core->mu);

    K93StrBuf fb;
    k93_sb_init(&fb, 384u, 512u);
    k93_sb_append_ch(&fb, '{');
    bool first = true;
    double vals[K93_TELEMETRY_METRIC_COUNT] = {
        snap->fps, snap->rtt_ms, snap->decode_ms, snap->upload_ms, snap->mbps, snap->rss_mb
    };
    for (int m = 0; m < (int)K93_TELEMETRY_METRIC_COUNT; m++) {
        if (vals[m] >= 0.0 && k93_tel_is_finite(vals[m])) {
            if (!first) k93_sb_append_ch(&fb, ',');
            first = false;
            k93_sb_append_json_str(&fb, k93_telemetry_metric_name((K93TelemetryMetricKind)m));
            k93_sb_append_ch(&fb, ':');
            k93_sb_append_double(&fb, vals[m]);
        }
    }
    if (!first) k93_sb_append_ch(&fb, ',');
    {
        char cbuf[256];
        int cn = snprintf(cbuf, sizeof(cbuf),
                          "\"dropped_frames\":%llu,\"keyframe_requests\":%llu"
                          ",\"rtt_p95\":%.2f,\"fps_p50\":%.2f,\"rss_p95\":%.2f",
                          (unsigned long long)dropped_total,
                          (unsigned long long)kf_total,
                          k93_tel_is_finite(stats[K93_TELEMETRY_METRIC_RTT_MS].p95) ? stats[K93_TELEMETRY_METRIC_RTT_MS].p95 : 0.0,
                          k93_tel_is_finite(stats[K93_TELEMETRY_METRIC_FPS].p50) ? stats[K93_TELEMETRY_METRIC_FPS].p50 : 0.0,
                          k93_tel_is_finite(stats[K93_TELEMETRY_METRIC_RSS_MB].p95) ? stats[K93_TELEMETRY_METRIC_RSS_MB].p95 : 0.0);
        k93_sb_append_snprintf_buf(&fb, cbuf, sizeof(cbuf), cn);
    }
    if (extra_fields_json && extra_fields_json[0] != '\0') {
        char red_extra[256];
        k93_telemetry_redact_json(extra_fields_json, red_extra, sizeof(red_extra));
        k93_sb_append(&fb, ",\"extra\":");
        k93_sb_append(&fb, red_extra);
    }
    k93_sb_append_ch(&fb, '}');

    char msg[224];
    (void)snprintf(msg, sizeof(msg),
                   "fps=%.1f rtt=%.1fms dec=%.1fms up=%.1fms mbps=%.2f rss=%.2fMB drop=%llu kf=%llu",
                   (snap->fps >= 0.0) ? snap->fps : stats[K93_TELEMETRY_METRIC_FPS].last_val,
                   (snap->rtt_ms >= 0.0) ? snap->rtt_ms : stats[K93_TELEMETRY_METRIC_RTT_MS].last_val,
                   (snap->decode_ms >= 0.0) ? snap->decode_ms : stats[K93_TELEMETRY_METRIC_DECODE_MS].last_val,
                   (snap->upload_ms >= 0.0) ? snap->upload_ms : stats[K93_TELEMETRY_METRIC_UPLOAD_MS].last_val,
                   (snap->mbps >= 0.0) ? snap->mbps : stats[K93_TELEMETRY_METRIC_MBPS].last_val,
                   (snap->rss_mb >= 0.0) ? snap->rss_mb : stats[K93_TELEMETRY_METRIC_RSS_MB].last_val,
                   (unsigned long long)dropped_total,
                   (unsigned long long)kf_total);

    uint64_t seq = k93_telemetry_log(core,
                                     K93_TELEMETRY_LEVEL_INFO,
                                     K93_TELEMETRY_CAT_PERF,
                                     subsystem ? subsystem : "perf",
                                     "perf_snapshot",
                                     0,
                                     0,
                                     -1.0,
                                     msg,
                                     (!fb.failed && fb.data) ? fb.data : NULL);
    k93_sb_free(&fb);
    return seq;
}

/* =========================================================================
 * Ring Query, Postmortem Summary & Session Management
 * ========================================================================= */

static bool k93_event_matches_filter(const K93TelemetryEvent *ev,
                                     bool errors_only,
                                     const char *search_substr) {
    if (errors_only && ev->level < K93_TELEMETRY_LEVEL_ERROR) {
        return false;
    }
    if (!search_substr || search_substr[0] == '\0') {
        return true;
    }
    if (k93_tel_contains_ci(ev->subsystem, search_substr)) return true;
    if (k93_tel_contains_ci(ev->event_name, search_substr)) return true;
    if (k93_tel_contains_ci(ev->message, search_substr)) return true;
    if (k93_tel_contains_ci(ev->fields_json, search_substr)) return true;
    if (k93_tel_contains_ci(k93_telemetry_level_name(ev->level), search_substr)) return true;
    if (k93_tel_contains_ci(k93_telemetry_category_name(ev->category), search_substr)) return true;
    return false;
}

size_t k93_telemetry_read_events(K93TelemetryCore *core,
                                 K93TelemetryEvent *out_events,
                                 size_t max_events,
                                 bool errors_only,
                                 const char *search_substr) {
    if (!core || !out_events || max_events == 0u) return 0u;

    pthread_mutex_lock(&core->mu);
    if (!core->ring || core->ring_count == 0u) {
        pthread_mutex_unlock(&core->mu);
        return 0u;
    }

    /* Count matching events, then copy the newest `max_events` matches in chronological order. */
    size_t match_total = 0u;
    for (uint32_t i = 0u; i < core->ring_count; i++) {
        uint32_t idx = (core->ring_head + i) % core->ring_cap;
        if (k93_event_matches_filter(&core->ring[idx], errors_only, search_substr)) {
            match_total++;
        }
    }

    size_t skip = (match_total > max_events) ? (match_total - max_events) : 0u;
    size_t written = 0u;
    size_t seen = 0u;
    for (uint32_t i = 0u; i < core->ring_count && written < max_events; i++) {
        uint32_t idx = (core->ring_head + i) % core->ring_cap;
        if (k93_event_matches_filter(&core->ring[idx], errors_only, search_substr)) {
            if (seen >= skip) {
                out_events[written++] = core->ring[idx];
            }
            seen++;
        }
    }
    pthread_mutex_unlock(&core->mu);
    return written;
}

int k93_telemetry_get_summary(K93TelemetryCore *core,
                              K93TelemetryPostmortemSummary *out_summary) {
    if (!core || !out_summary) return -1;
    memset(out_summary, 0, sizeof(*out_summary));

    pthread_mutex_lock(&core->mu);
    k93_tel_copy_str(out_summary->app_name, sizeof(out_summary->app_name), core->app_name);
    k93_tel_copy_str(out_summary->app_version, sizeof(out_summary->app_version), core->app_version);
    k93_tel_copy_str(out_summary->session_id, sizeof(out_summary->session_id), core->session_id);
    k93_tel_copy_str(out_summary->session_path, sizeof(out_summary->session_path), core->session_path);

    out_summary->session_start_ms = core->session_start_ms;
    out_summary->last_event_ms = core->last_event_ms;
    uint64_t now_ms = k93_tel_now_ms();
    uint64_t ref_end = (now_ms >= core->session_start_ms) ? now_ms : core->last_event_ms;
    out_summary->duration_ms = (ref_end >= core->session_start_ms) ? (ref_end - core->session_start_ms) : 0u;

    out_summary->total_events = core->total_events;
    out_summary->ring_count = core->ring_count;
    out_summary->ring_capacity = core->ring_cap;
    out_summary->dropped_ring_events = core->dropped_ring_events;
    out_summary->error_count = core->error_count;
    out_summary->warn_count = core->warn_count;
    out_summary->memory_warning_count = core->memory_warning_count;
    out_summary->crash_breadcrumb_count = core->crash_breadcrumb_count;
    out_summary->dropped_frames_total = core->dropped_frames_total;
    out_summary->keyframe_requests_total = core->keyframe_requests_total;

    out_summary->has_last_error = core->has_last_error;
    if (core->has_last_error) {
        out_summary->last_error_event = core->last_error_event;
    }

    for (int m = 0; m < (int)K93_TELEMETRY_METRIC_COUNT; m++) {
        k93_telemetry_hist_stats(&core->histograms[m], &out_summary->metrics[m]);
    }

    out_summary->has_recovered_crash = core->has_recovered_crash;
    k93_tel_copy_str(out_summary->recovered_crash_summary,
                     sizeof(out_summary->recovered_crash_summary),
                     core->recovered_crash_summary);

    uint64_t disk_bytes = 0u;
    size_t disk_cnt = k93_scan_sessions_locked(core, NULL, 0u, &disk_bytes);
    out_summary->disk_session_count = (uint32_t)disk_cnt;
    out_summary->disk_total_bytes = disk_bytes;

    pthread_mutex_unlock(&core->mu);
    return 0;
}

size_t k93_telemetry_list_sessions(K93TelemetryCore *core,
                                   K93TelemetrySessionInfo *out_sessions,
                                   size_t max_sessions) {
    if (!core || !out_sessions || max_sessions == 0u) return 0u;

    K93TelemetrySessionInfo *all = (K93TelemetrySessionInfo *)calloc(
        K93_TEL_MAX_DISK_SCAN, sizeof(K93TelemetrySessionInfo));
    if (!all) return 0u;

    pthread_mutex_lock(&core->mu);
    size_t n = k93_scan_sessions_locked(core, all, K93_TEL_MAX_DISK_SCAN, NULL);
    pthread_mutex_unlock(&core->mu);

    if (n == 0u) {
        free(all);
        return 0u;
    }
    qsort(all, n, sizeof(all[0]), k93_cmp_session_newest_first);
    size_t copy_n = (n < max_sessions) ? n : max_sessions;
    memcpy(out_sessions, all, copy_n * sizeof(all[0]));
    free(all);
    return copy_n;
}

int k93_telemetry_get_dir(const K93TelemetryCore *core, char *out_buf, size_t out_cap) {
    if (!core || !out_buf || out_cap == 0u) return -1;
    k93_tel_copy_str(out_buf, out_cap, core->telemetry_dir);
    return 0;
}

int k93_telemetry_get_active_session_id(const K93TelemetryCore *core, char *out_buf, size_t out_cap) {
    if (!core || !out_buf || out_cap == 0u) return -1;
    pthread_mutex_lock(&((K93TelemetryCore *)core)->mu);
    k93_tel_copy_str(out_buf, out_cap, core->session_id);
    pthread_mutex_unlock(&((K93TelemetryCore *)core)->mu);
    return 0;
}

int k93_telemetry_get_active_session_path(const K93TelemetryCore *core, char *out_buf, size_t out_cap) {
    if (!core || !out_buf || out_cap == 0u) return -1;
    pthread_mutex_lock(&((K93TelemetryCore *)core)->mu);
    k93_tel_copy_str(out_buf, out_cap, core->session_path);
    pthread_mutex_unlock(&((K93TelemetryCore *)core)->mu);
    return 0;
}

int k93_telemetry_clear_sessions(K93TelemetryCore *core) {
    if (!core) return -1;
    pthread_mutex_lock(&core->mu);
    if (core->session_fd >= 0) {
        (void)fsync(core->session_fd);
        close(core->session_fd);
        core->session_fd = -1;
    }

    K93TelemetrySessionInfo *all = (K93TelemetrySessionInfo *)calloc(
        K93_TEL_MAX_DISK_SCAN, sizeof(K93TelemetrySessionInfo));
    if (all) {
        size_t n = k93_scan_sessions_locked(core, all, K93_TEL_MAX_DISK_SCAN, NULL);
        for (size_t i = 0u; i < n; i++) {
            (void)unlink(all[i].path);
        }
        free(all);
    }

    core->ring_head = 0u;
    core->ring_count = 0u;
    core->error_count = 0u;
    core->warn_count = 0u;
    core->memory_warning_count = 0u;
    core->has_last_error = false;
    memset(&core->last_error_event, 0, sizeof(core->last_error_event));

    int rc = k93_open_new_session_file_locked(core);
    pthread_mutex_unlock(&core->mu);

    if (rc == 0) {
        (void)k93_telemetry_log(core,
                                K93_TELEMETRY_LEVEL_INFO,
                                K93_TELEMETRY_CAT_LIFECYCLE,
                                "telemetry",
                                "sessions_cleared",
                                0,
                                0,
                                -1.0,
                                "Cleared telemetry sessions and started fresh session",
                                NULL);
    }
    return rc;
}

/* =========================================================================
 * Async-Signal-Safe POSIX Signal & Exception Breadcrumbs
 * ========================================================================= */

static void k93_sig_append_n(char *buf, size_t cap, size_t *pos, const char *s, size_t n) {
    if (!buf || cap == 0u || !pos || *pos >= cap - 1u || !s) return;
    size_t avail = (cap - 1u) - *pos;
    if (n > avail) n = avail;
    for (size_t i = 0u; i < n; i++) {
        buf[(*pos)++] = s[i];
    }
    buf[*pos] = '\0';
}

static void k93_sig_append_str(char *buf, size_t cap, size_t *pos, const char *s) {
    if (!s) return;
    size_t len = 0u;
    while (s[len] != '\0') len++;
    k93_sig_append_n(buf, cap, pos, s, len);
}

static void k93_sig_append_json_safe(char *buf, size_t cap, size_t *pos, const char *s) {
    if (cap < 2u) return;
    k93_sig_append_n(buf, cap, pos, "\"", 1u);
    if (s) {
        for (size_t i = 0u; s[i] != '\0' && *pos < cap - 2u; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '"' || c == '\\' || c < 0x20u || c >= 0x7Fu) {
                k93_sig_append_n(buf, cap, pos, "_", 1u);
            } else {
                char ch = (char)c;
                k93_sig_append_n(buf, cap, pos, &ch, 1u);
            }
        }
    }
    k93_sig_append_n(buf, cap, pos, "\"", 1u);
}

static void k93_sig_append_i64(char *buf, size_t cap, size_t *pos, int64_t val) {
    char tmp[32];
    size_t n = 0u;
    uint64_t u = 0u;
    if (val < 0) {
        k93_sig_append_n(buf, cap, pos, "-", 1u);
        u = (uint64_t)(-(val + 1)) + 1u;
    } else {
        u = (uint64_t)val;
    }
    if (u == 0u) {
        tmp[n++] = '0';
    } else {
        while (u > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (u % 10u));
            u /= 10u;
        }
    }
    while (n > 0u) {
        k93_sig_append_n(buf, cap, pos, &tmp[--n], 1u);
    }
}

static void k93_sig_append_hex(char *buf, size_t cap, size_t *pos, uintptr_t val) {
    static const char hex[] = "0123456789abcdef";
    k93_sig_append_n(buf, cap, pos, "\"0x", 3u);
    char tmp[24];
    size_t n = 0u;
    if (val == 0u) {
        tmp[n++] = '0';
    } else {
        while (val > 0u && n < sizeof(tmp)) {
            tmp[n++] = hex[val & 0xFu];
            val >>= 4;
        }
    }
    while (n > 0u) {
        k93_sig_append_n(buf, cap, pos, &tmp[--n], 1u);
    }
    k93_sig_append_n(buf, cap, pos, "\"", 1u);
}

static const char *k93_sig_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGBUS:  return "SIGBUS";
        case SIGABRT: return "SIGABRT";
        case SIGILL:  return "SIGILL";
        case SIGFPE:  return "SIGFPE";
        default:      return "SIGNAL";
    }
}

int k93_telemetry_write_signal_breadcrumb_now(const char *breadcrumb_path,
                                              int sig,
                                              int si_code,
                                              uintptr_t fault_addr,
                                              const char *session_id,
                                              const char *app_name,
                                              const char *app_version,
                                              const char *last_state) {
    if (!breadcrumb_path || breadcrumb_path[0] == '\0') return -1;

    /* Strictly async-signal-safe: stack buffer + raw POSIX open/write/fsync/close only. */
    char buf[512];
    size_t pos = 0u;
    buf[0] = '\0';

    k93_sig_append_str(buf, sizeof(buf), &pos, "{\"kind\":\"signal\",\"signal\":");
    k93_sig_append_i64(buf, sizeof(buf), &pos, (int64_t)sig);
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"signal_name\":");
    k93_sig_append_json_safe(buf, sizeof(buf), &pos, k93_sig_name(sig));
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"si_code\":");
    k93_sig_append_i64(buf, sizeof(buf), &pos, (int64_t)si_code);
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"fault_addr\":");
    k93_sig_append_hex(buf, sizeof(buf), &pos, fault_addr);
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"session_id\":");
    k93_sig_append_json_safe(buf, sizeof(buf), &pos, session_id ? session_id : "");
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"app\":");
    k93_sig_append_json_safe(buf, sizeof(buf), &pos, app_name ? app_name : "");
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"version\":");
    k93_sig_append_json_safe(buf, sizeof(buf), &pos, app_version ? app_version : "");
    k93_sig_append_str(buf, sizeof(buf), &pos, ",\"last_state\":");
    k93_sig_append_json_safe(buf, sizeof(buf), &pos, last_state ? last_state : "");
    k93_sig_append_str(buf, sizeof(buf), &pos, "}\n");

    int fd = open(breadcrumb_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;

    size_t written = 0u;
    while (written < pos) {
        ssize_t w = write(fd, buf + written, pos - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (w == 0) break;
        written += (size_t)w;
    }
    (void)fsync(fd);
    close(fd);
    return (written == pos) ? 0 : -1;
}

static void k93_telemetry_posix_signal_handler(int sig, siginfo_t *info, void *ucontext) {
    (void)ucontext;
    if (__sync_lock_test_and_set(&g_in_signal_handler, 1) == 0) {
        int slot = (g_sig_active_slot == 0) ? 0 : 1;
        const K93SigMetadata *meta = &g_sig_meta[slot];
        int code = info ? info->si_code : 0;
        uintptr_t addr = info ? (uintptr_t)info->si_addr : 0u;
        (void)k93_telemetry_write_signal_breadcrumb_now(meta->breadcrumb_path,
                                                        sig,
                                                        code,
                                                        addr,
                                                        meta->session_id,
                                                        meta->app_name,
                                                        meta->app_version,
                                                        meta->last_state);
    }

    /* Restore prior action and re-raise so OS crash reporter still captures a full report. */
    bool restored = false;
    for (size_t i = 0u; i < K93_TEL_CRASH_SIGNALS_COUNT; i++) {
        if (k93_crash_signals[i] == sig) {
            (void)sigaction(sig, &g_prev_sigactions[i], NULL);
            restored = true;
            break;
        }
    }
    if (!restored) {
        struct sigaction dfl;
        unsigned char *dp = (unsigned char *)&dfl;
        for (size_t b = 0u; b < sizeof(dfl); b++) {
            dp[b] = 0u;
        }
        dfl.sa_handler = SIG_DFL;
        (void)sigemptyset(&dfl.sa_mask);
        dfl.sa_flags = 0;
        (void)sigaction(sig, &dfl, NULL);
    }
    /* Unblock sig before re-raising so synchronous delivery reaches prior/default action immediately. */
    sigset_t unblock_set;
    (void)sigemptyset(&unblock_set);
    (void)sigaddset(&unblock_set, sig);
    (void)sigprocmask(SIG_UNBLOCK, &unblock_set, NULL);
    (void)raise(sig);
}

int k93_telemetry_install_signal_handlers(K93TelemetryCore *core) {
    if (!core || !core->enable_disk_log || core->telemetry_dir[0] == '\0') return -1;

    char bc_path[512];
    int pn = snprintf(bc_path, sizeof(bc_path), "%s/%s",
                      core->telemetry_dir, K93_TELEMETRY_CRASH_BREADCRUMB_FILE);
    if (pn <= 0 || (size_t)pn >= sizeof(bc_path)) return -1;

    pthread_mutex_lock(&core->mu);
    pthread_mutex_lock(&g_sig_mu);
    int cur = (g_sig_active_slot == 0) ? 0 : 1;
    int next = 1 - cur;
    memset(&g_sig_meta[next], 0, sizeof(g_sig_meta[next]));
    k93_tel_copy_str(g_sig_meta[next].breadcrumb_path, sizeof(g_sig_meta[next].breadcrumb_path), bc_path);
    k93_tel_copy_str(g_sig_meta[next].session_id, sizeof(g_sig_meta[next].session_id), core->session_id);
    k93_tel_copy_str(g_sig_meta[next].app_name, sizeof(g_sig_meta[next].app_name), core->app_name);
    k93_tel_copy_str(g_sig_meta[next].app_version, sizeof(g_sig_meta[next].app_version), core->app_version);
    k93_tel_copy_str(g_sig_meta[next].last_state, sizeof(g_sig_meta[next].last_state), core->last_state);
    __sync_synchronize();
    g_sig_active_slot = next;

    if (!g_sig_installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = k93_telemetry_posix_signal_handler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_SIGINFO;

        for (size_t i = 0u; i < K93_TEL_CRASH_SIGNALS_COUNT; i++) {
            (void)sigaction(k93_crash_signals[i], &sa, &g_prev_sigactions[i]);
        }
        g_sig_installed = 1;
        g_in_signal_handler = 0;
    }
    pthread_mutex_unlock(&g_sig_mu);
    pthread_mutex_unlock(&core->mu);
    return 0;
}

void k93_telemetry_uninstall_signal_handlers(void) {
    pthread_mutex_lock(&g_sig_mu);
    if (g_sig_installed) {
        for (size_t i = 0u; i < K93_TEL_CRASH_SIGNALS_COUNT; i++) {
            (void)sigaction(k93_crash_signals[i], &g_prev_sigactions[i], NULL);
        }
        g_sig_installed = 0;
        g_in_signal_handler = 0;
    }
    pthread_mutex_unlock(&g_sig_mu);
}

int k93_telemetry_write_exception_breadcrumb(K93TelemetryCore *core,
                                             const char *exc_name,
                                             const char *exc_reason,
                                             const char *stack_summary) {
    if (!core) return -1;

    char red_name[96];
    char red_reason[256];
    char red_stack[384];
    k93_telemetry_redact_text_for_core(core, exc_name ? exc_name : "NSException", red_name, sizeof(red_name));
    k93_telemetry_redact_text_for_core(core, exc_reason ? exc_reason : "", red_reason, sizeof(red_reason));
    k93_telemetry_redact_text_for_core(core, stack_summary ? stack_summary : "", red_stack, sizeof(red_stack));

    char sid[64];
    char tdir[448];
    char app[64];
    char ver[32];
    char state[64];
    pthread_mutex_lock(&core->mu);
    k93_tel_copy_str(sid, sizeof(sid), core->session_id);
    k93_tel_copy_str(tdir, sizeof(tdir), core->telemetry_dir);
    k93_tel_copy_str(app, sizeof(app), core->app_name);
    k93_tel_copy_str(ver, sizeof(ver), core->app_version);
    k93_tel_copy_str(state, sizeof(state), core->last_state);
    pthread_mutex_unlock(&core->mu);

    K93StrBuf sb;
    k93_sb_init(&sb, 512u, 2048u);
    k93_sb_append(&sb, "{\"kind\":\"exception\",\"name\":");
    k93_sb_append_json_str(&sb, red_name);
    k93_sb_append(&sb, ",\"reason\":");
    k93_sb_append_json_str(&sb, red_reason);
    k93_sb_append(&sb, ",\"stack\":");
    k93_sb_append_json_str(&sb, red_stack);
    k93_sb_append(&sb, ",\"session_id\":");
    k93_sb_append_json_str(&sb, sid);
    k93_sb_append(&sb, ",\"app\":");
    k93_sb_append_json_str(&sb, app);
    k93_sb_append(&sb, ",\"version\":");
    k93_sb_append_json_str(&sb, ver);
    k93_sb_append(&sb, ",\"last_state\":");
    k93_sb_append_json_str(&sb, state);
    k93_sb_append(&sb, "}\n");

    int rc = 0;
    if (tdir[0] != '\0' && !sb.failed && sb.data) {
        char bc_path[512];
        int pn = snprintf(bc_path, sizeof(bc_path), "%s/%s", tdir, K93_TELEMETRY_CRASH_BREADCRUMB_FILE);
        if (pn > 0 && (size_t)pn < sizeof(bc_path)) {
            int fd = open(bc_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd >= 0) {
                if (k93_tel_write_all_fd(fd, sb.data, sb.len) != 0) rc = -1;
                (void)fsync(fd);
                close(fd);
            } else {
                rc = -1;
            }
        }
    }

    char msg[256];
    (void)snprintf(msg, sizeof(msg), "Uncaught exception %.64s: %.160s", red_name, red_reason);
    (void)k93_telemetry_log(core,
                            K93_TELEMETRY_LEVEL_FATAL,
                            K93_TELEMETRY_CAT_CRASH,
                            "crash",
                            "uncaught_exception",
                            -1,
                            0,
                            -1.0,
                            msg,
                            (!sb.failed && sb.data) ? sb.data : NULL);
    (void)k93_telemetry_flush(core);
    k93_sb_free(&sb);
    return rc;
}

bool k93_telemetry_recover_crash_breadcrumb(K93TelemetryCore *core,
                                            char *out_summary,
                                            size_t out_cap) {
    if (out_summary && out_cap > 0u) out_summary[0] = '\0';
    if (!core || !core->enable_disk_log || core->telemetry_dir[0] == '\0') return false;

    char bc_path[512];
    int pn = snprintf(bc_path, sizeof(bc_path), "%s/%s",
                      core->telemetry_dir, K93_TELEMETRY_CRASH_BREADCRUMB_FILE);
    if (pn <= 0 || (size_t)pn >= sizeof(bc_path)) return false;

    int open_flags = O_RDONLY;
#ifdef O_NOFOLLOW
    open_flags |= O_NOFOLLOW;
#endif
    int fd = open(bc_path, open_flags);
    if (fd < 0) return false;

    char raw[2048];
    ssize_t n = read(fd, raw, sizeof(raw) - 1u);
    close(fd);
    (void)unlink(bc_path);

    if (n <= 0) {
        k93_tel_secure_zero(raw, sizeof(raw));
        return false;
    }
    raw[n] = '\0';
    while (n > 0 && (raw[n - 1] == '\n' || raw[n - 1] == '\r')) {
        raw[--n] = '\0';
    }

    char redacted_json[512];
    k93_telemetry_redact_json(raw, redacted_json, sizeof(redacted_json));

    char summary[256];
    k93_telemetry_redact_text(raw, summary, sizeof(summary));
    k93_tel_secure_zero(raw, sizeof(raw));

    pthread_mutex_lock(&core->mu);
    core->has_recovered_crash = true;
    k93_tel_copy_str(core->recovered_crash_summary, sizeof(core->recovered_crash_summary), summary);
    pthread_mutex_unlock(&core->mu);

    if (out_summary && out_cap > 0u) {
        k93_tel_copy_str(out_summary, out_cap, summary);
    }

    (void)k93_telemetry_log(core,
                            K93_TELEMETRY_LEVEL_FATAL,
                            K93_TELEMETRY_CAT_CRASH,
                            "crash",
                            "previous_crash_recovered",
                            -1,
                            0,
                            -1.0,
                            summary,
                            redacted_json);
    return true;
}

/* =========================================================================
 * Export Bundle & Read-Only LAN HTTP Payload Builders
 * ========================================================================= */

static int k93_read_file_bounded(const char *path,
                                 size_t max_bytes,
                                 char **out_buf,
                                 size_t *out_len) {
    if (!path || !out_buf) return -1;
    *out_buf = NULL;
    if (out_len) *out_len = 0u;

    int open_flags = O_RDONLY;
#ifdef O_NOFOLLOW
    open_flags |= O_NOFOLLOW;
#endif
    int fd = open(path, open_flags);
    if (fd < 0) return -2;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -2;
    }
    uint64_t fsz = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
    size_t to_read = (fsz > (uint64_t)max_bytes) ? max_bytes : (size_t)fsz;

    char *buf = (char *)malloc(to_read + 1u);
    if (!buf) {
        close(fd);
        return -3;
    }
    size_t got = 0u;
    while (got < to_read) {
        ssize_t r = read(fd, buf + got, to_read - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return -3;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = '\0';
    *out_buf = buf;
    if (out_len) *out_len = got;
    return 0;
}

static bool k93_session_id_is_valid(const char *sid) {
    if (!sid || sid[0] == '\0' || sid[0] == '.') return false;
    size_t n = strlen(sid);
    if (n > 80u) return false;
    for (size_t i = 0u; i < n; i++) {
        unsigned char c = (unsigned char)sid[i];
        if (c == '/' || c == '\\') return false;
        if (c == '.' && i + 1u < n && sid[i + 1u] == '.') return false;
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

static int k93_build_bundle_jsonl(K93TelemetryCore *core,
                                  char **out_buf,
                                  size_t *out_len) {
    if (!core || !out_buf) return -1;
    *out_buf = NULL;
    if (out_len) *out_len = 0u;

    (void)k93_telemetry_flush(core);

    K93TelemetryPostmortemSummary sum;
    if (k93_telemetry_get_summary(core, &sum) != 0) return -3;

    K93StrBuf sb;
    k93_sb_init(&sb, 4096u, K93_TEL_MAX_EXPORT_BYTES);
    k93_sb_append(&sb, "{\"bundle_header\":true,\"postmortem_summary\":");
    k93_append_summary_json(&sb, &sum);
    k93_sb_append(&sb, "}\n");

    K93TelemetrySessionInfo *sessions = (K93TelemetrySessionInfo *)calloc(
        K93_TEL_MAX_DISK_SCAN, sizeof(K93TelemetrySessionInfo));
    size_t scount = 0u;
    uint64_t read_cap64 = K93_TEL_MAX_EXPORT_BYTES;
    if (sessions) {
        pthread_mutex_lock(&core->mu);
        scount = k93_scan_sessions_locked(core, sessions, K93_TEL_MAX_DISK_SCAN, NULL);
        read_cap64 = core->max_total_bytes;
        pthread_mutex_unlock(&core->mu);
    }
    if (read_cap64 > (uint64_t)K93_TEL_MAX_EXPORT_BYTES) {
        read_cap64 = (uint64_t)K93_TEL_MAX_EXPORT_BYTES;
    }

    if (sessions && scount > 0u) {
        qsort(sessions, scount, sizeof(sessions[0]), k93_cmp_session_oldest_first);
        for (size_t i = 0u; i < scount && !sb.failed; i++) {
            char *fdata = NULL;
            size_t flen = 0u;
            if (k93_read_file_bounded(sessions[i].path, (size_t)read_cap64, &fdata, &flen) == 0) {
                if (fdata && flen > 0u) {
                    k93_sb_append_n(&sb, fdata, flen);
                    if (fdata[flen - 1u] != '\n') k93_sb_append_ch(&sb, '\n');
                }
                free(fdata);
            }
        }
    } else {
        /* Disk disabled: export in-memory ring buffer as JSONL */
        size_t rcap = sum.ring_capacity ? (size_t)sum.ring_capacity : K93_TELEMETRY_DEFAULT_RING_CAPACITY;
        K93TelemetryEvent *evs = (K93TelemetryEvent *)calloc(rcap, sizeof(K93TelemetryEvent));
        if (evs) {
            size_t got = k93_telemetry_read_events(core, evs, rcap, false, NULL);
            for (size_t i = 0u; i < got && !sb.failed; i++) {
                k93_append_event_json(&sb, &evs[i], sum.session_id, sum.app_name);
                k93_sb_append_ch(&sb, '\n');
            }
            free(evs);
        }
    }
    free(sessions);

    if (sb.failed || !sb.data) {
        k93_sb_free(&sb);
        return -3;
    }
    *out_buf = sb.data;
    if (out_len) *out_len = sb.len;
    return 0;
}

int k93_telemetry_export_bundle_file(K93TelemetryCore *core, const char *dest_path) {
    if (!core || !dest_path || dest_path[0] == '\0') return -1;

    /* Ensure parent directory exists */
    char parent[512];
    k93_tel_copy_str(parent, sizeof(parent), dest_path);
    char *slash = strrchr(parent, '/');
    if (slash && slash > parent) {
        *slash = '\0';
        (void)k93_tel_mkdir_p(parent);
    }

    char *bundle = NULL;
    size_t blen = 0u;
    int rc = k93_build_bundle_jsonl(core, &bundle, &blen);
    if (rc != 0 || !bundle) return -1;

    /* Atomic write via unique O_CREAT|O_EXCL .tmp + fsync + rename */
    char tmp_path[576];
    int fd = -1;
    int tmp_flags = O_WRONLY | O_CREAT | O_EXCL | O_TRUNC;
#ifdef O_NOFOLLOW
    tmp_flags |= O_NOFOLLOW;
#endif
    long pid = (long)getpid();
    for (int attempt = 0; attempt < 32; attempt++) {
        unsigned long seq = __sync_add_and_fetch(&g_export_tmp_seq, 1UL);
        int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld.%lu", dest_path, pid, seq);
        if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
            free(bundle);
            return -1;
        }
        fd = open(tmp_path, tmp_flags, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) {
            free(bundle);
            return -1;
        }
    }
    if (fd < 0) {
        free(bundle);
        return -1;
    }
    int wrc = k93_tel_write_all_fd(fd, bundle, blen);
    int frc = (wrc == 0) ? fsync(fd) : -1;
    int crc = close(fd);
    free(bundle);

    if (wrc != 0 || frc != 0 || crc != 0) {
        (void)unlink(tmp_path);
        return -1;
    }
    if (rename(tmp_path, dest_path) != 0) {
        (void)unlink(tmp_path);
        return -1;
    }
    return 0;
}

int k93_telemetry_build_sessions_json(K93TelemetryCore *core,
                                      char **out_json,
                                      size_t *out_len) {
    if (!core || !out_json) return -1;
    *out_json = NULL;
    if (out_len) *out_len = 0u;

    K93TelemetrySessionInfo *sessions = (K93TelemetrySessionInfo *)calloc(
        K93_TEL_MAX_DISK_SCAN, sizeof(K93TelemetrySessionInfo));
    if (!sessions) return -1;
    uint64_t total_bytes = 0u;
    char app[64];
    char ver[32];
    char active_id[64];
    uint32_t max_sess = 0u;
    uint64_t max_bytes = 0u;

    pthread_mutex_lock(&core->mu);
    k93_tel_copy_str(app, sizeof(app), core->app_name);
    k93_tel_copy_str(ver, sizeof(ver), core->app_version);
    k93_tel_copy_str(active_id, sizeof(active_id), core->session_id);
    max_sess = core->max_sessions;
    max_bytes = core->max_total_bytes;
    size_t count = k93_scan_sessions_locked(core, sessions, K93_TEL_MAX_DISK_SCAN, &total_bytes);
    pthread_mutex_unlock(&core->mu);

    if (count > 1u) {
        qsort(sessions, count, sizeof(sessions[0]), k93_cmp_session_newest_first);
    }

    K93StrBuf sb;
    k93_sb_init(&sb, 1024u, 256u * 1024u);
    k93_sb_append(&sb, "{\"app\":");
    k93_sb_append_json_str(&sb, app);
    k93_sb_append(&sb, ",\"version\":");
    k93_sb_append_json_str(&sb, ver);
    k93_sb_append(&sb, ",\"active_session_id\":");
    k93_sb_append_json_str(&sb, active_id);

    char hdr[160];
    int hn = snprintf(hdr, sizeof(hdr),
                      ",\"max_sessions\":%u,\"max_total_bytes\":%llu,\"total_bytes\":%llu,\"sessions\":[",
                      (unsigned int)max_sess,
                      (unsigned long long)max_bytes,
                      (unsigned long long)total_bytes);
    k93_sb_append_snprintf_buf(&sb, hdr, sizeof(hdr), hn);

    for (size_t i = 0u; i < count && !sb.failed; i++) {
        if (i > 0u) k93_sb_append_ch(&sb, ',');
        k93_sb_append(&sb, "{\"id\":");
        k93_sb_append_json_str(&sb, sessions[i].session_id);
        k93_sb_append(&sb, ",\"filename\":");
        k93_sb_append_json_str(&sb, sessions[i].filename);
        char sbuf[128];
        int sn = snprintf(sbuf, sizeof(sbuf),
                          ",\"bytes\":%llu,\"mtime_epoch\":%llu,\"active\":%s}",
                          (unsigned long long)sessions[i].size_bytes,
                          (unsigned long long)sessions[i].mtime_epoch,
                          sessions[i].is_active ? "true" : "false");
        k93_sb_append_snprintf_buf(&sb, sbuf, sizeof(sbuf), sn);
    }
    free(sessions);
    k93_sb_append(&sb, "]}");

    if (sb.failed || !sb.data) {
        k93_sb_free(&sb);
        return -1;
    }
    *out_json = sb.data;
    if (out_len) *out_len = sb.len;
    return 0;
}

int k93_telemetry_build_latest_json(K93TelemetryCore *core,
                                    size_t max_events,
                                    bool errors_only,
                                    char **out_json,
                                    size_t *out_len) {
    if (!core || !out_json) return -1;
    *out_json = NULL;
    if (out_len) *out_len = 0u;

    if (max_events == 0u) max_events = 100u;
    if (max_events > K93_TELEMETRY_MAX_RING_CAPACITY) max_events = K93_TELEMETRY_MAX_RING_CAPACITY;

    K93TelemetryPostmortemSummary sum;
    if (k93_telemetry_get_summary(core, &sum) != 0) return -1;

    K93TelemetryEvent *evs = (K93TelemetryEvent *)calloc(max_events, sizeof(K93TelemetryEvent));
    if (!evs) return -1;
    size_t got = k93_telemetry_read_events(core, evs, max_events, errors_only, NULL);

    K93StrBuf sb;
    k93_sb_init(&sb, 4096u, K93_TEL_MAX_EXPORT_BYTES);
    k93_sb_append(&sb, "{\"summary\":");
    k93_append_summary_json(&sb, &sum);
    k93_sb_append(&sb, ",\"events\":[");
    for (size_t i = 0u; i < got && !sb.failed; i++) {
        if (i > 0u) k93_sb_append_ch(&sb, ',');
        k93_append_event_json(&sb, &evs[i], sum.session_id, sum.app_name);
    }
    k93_sb_append(&sb, "]}");
    free(evs);

    if (sb.failed || !sb.data) {
        k93_sb_free(&sb);
        return -1;
    }
    *out_json = sb.data;
    if (out_len) *out_len = sb.len;
    return 0;
}

int k93_telemetry_export_session_jsonl(K93TelemetryCore *core,
                                       const char *session_id,
                                       char **out_buf,
                                       size_t *out_len) {
    if (!core || !session_id || !out_buf) return -1;
    *out_buf = NULL;
    if (out_len) *out_len = 0u;

    if (!k93_session_id_is_valid(session_id)) return -1;

    if (strcmp(session_id, "bundle") == 0) {
        return k93_build_bundle_jsonl(core, out_buf, out_len);
    }

    char target_id[80];
    if (strcmp(session_id, "latest") == 0 || strcmp(session_id, "current") == 0) {
        if (k93_telemetry_get_active_session_id(core, target_id, sizeof(target_id)) != 0) {
            return -2;
        }
    } else {
        k93_tel_copy_str(target_id, sizeof(target_id), session_id);
        size_t tlen = strlen(target_id);
        if (tlen > 6u && strcmp(target_id + tlen - 6u, ".jsonl") == 0) {
            target_id[tlen - 6u] = '\0';
        }
    }

    (void)k93_telemetry_flush(core);

    /* Strictly match against readdir()-verified session files in telemetry_dir (zero traversal). */
    K93TelemetrySessionInfo *sessions = (K93TelemetrySessionInfo *)calloc(
        K93_TEL_MAX_DISK_SCAN, sizeof(K93TelemetrySessionInfo));
    if (!sessions) return -3;
    pthread_mutex_lock(&core->mu);
    size_t count = k93_scan_sessions_locked(core, sessions, K93_TEL_MAX_DISK_SCAN, NULL);
    uint64_t cap = core->max_total_bytes;
    pthread_mutex_unlock(&core->mu);
    if (cap > (uint64_t)K93_TEL_MAX_EXPORT_BYTES) {
        cap = (uint64_t)K93_TEL_MAX_EXPORT_BYTES;
    }

    for (size_t i = 0u; i < count; i++) {
        if (strcmp(sessions[i].session_id, target_id) == 0) {
            int rc = k93_read_file_bounded(sessions[i].path, (size_t)cap, out_buf, out_len);
            free(sessions);
            return rc;
        }
    }
    free(sessions);

    /* Fallback when disk logging is disabled and caller asks for active/latest session */
    char active_id[64];
    if (k93_telemetry_get_active_session_id(core, active_id, sizeof(active_id)) == 0 &&
        strcmp(active_id, target_id) == 0 && !core->enable_disk_log) {
        return k93_build_bundle_jsonl(core, out_buf, out_len);
    }

    return -2;
}

static bool k93_query_get_param(const char *query, const char *key, char *out, size_t out_cap) {
    if (!query || !key || !out || out_cap == 0u) return false;
    out[0] = '\0';
    size_t klen = strlen(key);
    const char *p = query;
    while (*p != '\0') {
        const char *amp = strchr(p, '&');
        size_t part_len = amp ? (size_t)(amp - p) : strlen(p);
        if (part_len > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t vlen = part_len - (klen + 1u);
            if (vlen >= out_cap) vlen = out_cap - 1u;
            memcpy(out, p + klen + 1u, vlen);
            out[vlen] = '\0';
            return true;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

static char *k93_strdup_cstr(const char *s, size_t *out_len) {
    size_t n = s ? strlen(s) : 0u;
    char *copy = (char *)malloc(n + 1u);
    if (!copy) return NULL;
    if (n > 0u) memcpy(copy, s, n);
    copy[n] = '\0';
    if (out_len) *out_len = n;
    return copy;
}

int k93_telemetry_handle_http_request(K93TelemetryCore *core,
                                      const char *method,
                                      const char *path,
                                      const char *query,
                                      int *out_status,
                                      char *out_content_type,
                                      size_t ct_cap,
                                      char *out_filename,
                                      size_t fn_cap,
                                      char **out_body,
                                      size_t *out_body_len) {
    if (!core || !path || !out_status || !out_body) return -1;

    *out_status = 500;
    *out_body = NULL;
    if (out_body_len) *out_body_len = 0u;
    if (out_content_type && ct_cap > 0u) out_content_type[0] = '\0';
    if (out_filename && fn_cap > 0u) out_filename[0] = '\0';

    static const char k_prefix[] = "/api/telemetry/";
    if (strncmp(path, k_prefix, sizeof(k_prefix) - 1u) != 0) {
        return 1; /* Not a telemetry route */
    }

    /* Strictly read-only endpoints */
    if (!method || strcmp(method, "GET") != 0) {
        *out_status = 405;
        k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
        *out_body = k93_strdup_cstr("{\"error\":\"method not allowed (telemetry API is read-only)\"}",
                                    out_body_len);
        return 0;
    }

    const char *sub = path + (sizeof(k_prefix) - 1u);

    if (strcmp(sub, "sessions") == 0) {
        char *json = NULL;
        size_t jlen = 0u;
        if (k93_telemetry_build_sessions_json(core, &json, &jlen) != 0 || !json) {
            *out_status = 500;
            k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
            *out_body = k93_strdup_cstr("{\"error\":\"failed to list sessions\"}", out_body_len);
            return 0;
        }
        *out_status = 200;
        k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
        *out_body = json;
        if (out_body_len) *out_body_len = jlen;
        return 0;
    }

    if (strcmp(sub, "latest") == 0) {
        size_t limit = 100u;
        bool errors_only = false;
        char qval[32];
        if (k93_query_get_param(query, "limit", qval, sizeof(qval))) {
            char *endp = NULL;
            errno = 0;
            long v = strtol(qval, &endp, 10);
            if (errno == 0 && endp && endp != qval && *endp == '\0' &&
                v > 0L && v <= (long)K93_TELEMETRY_MAX_RING_CAPACITY) {
                limit = (size_t)v;
            }
        }
        if (k93_query_get_param(query, "errors_only", qval, sizeof(qval))) {
            errors_only = (strcmp(qval, "1") == 0 ||
                           k93_tel_eq_ci_n(qval, strlen(qval), "true"));
        }

        char *json = NULL;
        size_t jlen = 0u;
        if (k93_telemetry_build_latest_json(core, limit, errors_only, &json, &jlen) != 0 || !json) {
            *out_status = 500;
            k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
            *out_body = k93_strdup_cstr("{\"error\":\"failed to serialize latest telemetry\"}", out_body_len);
            return 0;
        }
        *out_status = 200;
        k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
        *out_body = json;
        if (out_body_len) *out_body_len = jlen;
        return 0;
    }

    static const char k_export_prefix[] = "export/";
    if (strncmp(sub, k_export_prefix, sizeof(k_export_prefix) - 1u) == 0) {
        const char *sid = sub + (sizeof(k_export_prefix) - 1u);
        if (sid[0] == '\0' || !k93_session_id_is_valid(sid)) {
            *out_status = 400;
            k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
            *out_body = k93_strdup_cstr("{\"error\":\"invalid session id\"}", out_body_len);
            return 0;
        }

        char *jsonl = NULL;
        size_t jlen = 0u;
        int rc = k93_telemetry_export_session_jsonl(core, sid, &jsonl, &jlen);
        if (rc == -1) {
            *out_status = 400;
            k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
            *out_body = k93_strdup_cstr("{\"error\":\"invalid session id\"}", out_body_len);
            return 0;
        }
        if (rc == -2) {
            *out_status = 404;
            k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
            *out_body = k93_strdup_cstr("{\"error\":\"session not found\"}", out_body_len);
            return 0;
        }
        if (rc != 0 || !jsonl) {
            *out_status = 500;
            k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
            *out_body = k93_strdup_cstr("{\"error\":\"export failed\"}", out_body_len);
            return 0;
        }

        *out_status = 200;
        k93_tel_copy_str(out_content_type, ct_cap, "application/x-ndjson; charset=utf-8");
        if (out_filename && fn_cap > 0u) {
            size_t slen = strlen(sid);
            if (slen > 6u && strcmp(sid + slen - 6u, ".jsonl") == 0) {
                k93_tel_copy_str(out_filename, fn_cap, sid);
            } else {
                (void)snprintf(out_filename, fn_cap, "%s.jsonl", sid);
            }
        }
        *out_body = jsonl;
        if (out_body_len) *out_body_len = jlen;
        return 0;
    }

    *out_status = 404;
    k93_tel_copy_str(out_content_type, ct_cap, "application/json; charset=utf-8");
    *out_body = k93_strdup_cstr("{\"error\":\"unknown telemetry endpoint\"}", out_body_len);
    return 0;
}
