/*
 * test_telemetry.c
 * K93ApplianceKit v2.0.0 - Pure-C99 Host Unit Test Suite for K93TelemetryCore
 *
 * Compiles standalone under BOTH clang and gcc with:
 *   -std=c99 -Wall -Wextra -Werror
 *
 * Covers:
 *   1. Ring buffer wrap-around, filtering (errors_only + case-insensitive search), observer non-deadlock
 *   2. Rotating JSONL disk flight recorder persistence & strict single-line JSON integrity
 *   3. Disk quota enforcement (max 8 sessions + bounded total bytes with automatic rotation)
 *   4. Automatic secret redaction (JSON keys, URL credentials, Bearer/Basic/Cookie headers,
 *      key=value text, PEM blocks, runtime ephemeral secrets, safe telemetry metadata allowlist)
 *   5. Performance histograms (exact p50/p95/p99, min/max/mean, NaN/Inf rejection, window wrap)
 *   6. Async-signal-safe POSIX signal breadcrumb & exception breadcrumb startup recovery
 *   7. Atomic JSONL bundle export & read-only LAN HTTP request dispatcher (/api/telemetry/...)
 *   8. Multi-threaded concurrency stress test (6 pthreads: writers + reader + rotator)
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/K93TelemetryCore.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

#define CHECK_NEAR(a, b, eps, msg) CHECK(fabs((double)(a) - (double)(b)) <= (eps), msg)

/* =========================================================================
 * Test Directory & File Helpers
 * ========================================================================= */

static void make_temp_dir(char *out_dir, size_t cap, const char *tag) {
    static unsigned int s_seq = 0u;
    s_seq++;
    (void)snprintf(out_dir, cap, "/tmp/k93_tel_test_%ld_%u_%s",
                   (long)getpid(), s_seq, tag ? tag : "case");
    (void)mkdir(out_dir, 0755);
}

static void rm_rf_dir(const char *path) {
    DIR *d = opendir(path);
    if (!d) {
        (void)unlink(path);
        return;
    }
    struct dirent *ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[512];
        int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat st;
        if (stat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            rm_rf_dir(child);
        } else {
            (void)unlink(child);
        }
    }
    closedir(d);
    (void)rmdir(path);
}

static char *read_entire_file(const char *path, size_t *out_len) {
    if (out_len) *out_len = 0u;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz < 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = (sz > 0) ? fread(buf, 1u, (size_t)sz, fp) : 0u;
    fclose(fp);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static bool validate_jsonl_lines(const char *data, size_t len, size_t *out_line_count) {
    size_t lines = 0u;
    size_t i = 0u;
    while (i < len) {
        size_t start = i;
        while (i < len && data[i] != '\n') i++;
        size_t llen = i - start;
        if (i < len && data[i] == '\n') i++;
        if (llen == 0u) continue;
        if (data[start] != '{' || data[start + llen - 1u] != '}') {
            return false;
        }
        /* Verify balanced braces outside strings */
        int depth = 0;
        bool in_str = false;
        for (size_t k = 0u; k < llen; k++) {
            char c = data[start + k];
            if (in_str) {
                if (c == '\\' && k + 1u < llen) {
                    k++;
                    continue;
                }
                if (c == '"') in_str = false;
            } else {
                if (c == '"') in_str = true;
                else if (c == '{') depth++;
                else if (c == '}') {
                    depth--;
                    if (depth < 0) return false;
                }
            }
        }
        if (in_str || depth != 0) return false;
        lines++;
    }
    if (out_line_count) *out_line_count = lines;
    return lines > 0u;
}

/* =========================================================================
 * Test 1: Ring Buffer, Filtering & Non-Deadlocking Observer
 * ========================================================================= */

typedef struct ObserverCheckCtx {
    K93TelemetryCore *core;
    int               calls;
    uint64_t          last_seq;
} ObserverCheckCtx;

static void test_observer_cb(const K93TelemetryEvent *ev, void *ctx) {
    ObserverCheckCtx *c = (ObserverCheckCtx *)ctx;
    c->calls++;
    c->last_seq = ev->seq;
    /* Re-entrant read from observer must NOT deadlock! */
    K93TelemetryPostmortemSummary sum;
    (void)k93_telemetry_get_summary(c->core, &sum);
}

static void test_ring_buffer_and_filtering(void) {
    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, NULL, "RingTestApp", "2.0.0");
    cfg.ring_capacity = 16u;
    cfg.enable_disk_log = false;

    K93TelemetryCore *core = k93_telemetry_create(&cfg);
    CHECK(core != NULL, "ring-only telemetry create");

    ObserverCheckCtx obs = { core, 0, 0u };
    k93_telemetry_set_observer(core, test_observer_cb, &obs);

    /* Log 40 events into a 16-slot ring buffer */
    for (int i = 1; i <= 40; i++) {
        K93TelemetryLevel lvl = K93_TELEMETRY_LEVEL_INFO;
        if (i % 10 == 0) lvl = K93_TELEMETRY_LEVEL_ERROR;
        else if (i % 7 == 0) lvl = K93_TELEMETRY_LEVEL_WARN;

        char msg[64];
        (void)snprintf(msg, sizeof(msg), "Sample event #%d for BeamHost", i);
        uint64_t seq = k93_telemetry_log(core, lvl,
                                         (i % 10 == 0) ? K93_TELEMETRY_CAT_NETWORK : K93_TELEMETRY_CAT_PROTOCOL,
                                         (i % 2 == 0) ? "beam" : "vnc",
                                         "frame_tick",
                                         (lvl == K93_TELEMETRY_LEVEL_ERROR) ? -7001 : 0,
                                         (lvl == K93_TELEMETRY_LEVEL_ERROR) ? ECONNRESET : 0,
                                         (double)i * 0.5,
                                         msg,
                                         "{\"tile_count\":4}");
        CHECK(seq == (uint64_t)(i + 1), "monotonic seq (session_start was #1)");
    }

    CHECK(obs.calls == 40, "observer called 40 times without deadlock");
    CHECK(obs.last_seq == 41u, "observer saw seq 41");

    K93TelemetryPostmortemSummary sum;
    CHECK(k93_telemetry_get_summary(core, &sum) == 0, "get_summary succeeds");
    CHECK(sum.total_events == 41u, "total_events == 41");
    CHECK(sum.ring_count == 16u, "ring_count saturated at 16");
    CHECK(sum.dropped_ring_events == 25u, "dropped_ring_events == 25");
    CHECK(sum.error_count == 4u, "error_count == 4 (10,20,30,40)");
    CHECK(sum.has_last_error, "has_last_error set");
    CHECK(sum.last_error_event.error_code == -7001, "last error code captured");
    CHECK(sum.last_error_event.sys_errno == ECONNRESET, "last error errno captured");

    K93TelemetryEvent evs[32];
    size_t n = k93_telemetry_read_events(core, evs, 32u, false, NULL);
    CHECK(n == 16u, "read_events returns 16 retained events");
    CHECK(evs[0].seq == 26u && evs[15].seq == 41u, "ring retains newest 16 in chronological order");

    /* Errors-only filter (within retained events #25..#40 -> #30 and #40) */
    size_t nerr = k93_telemetry_read_events(core, evs, 32u, true, NULL);
    CHECK(nerr == 2u, "errors_only returns 2 retained error events (#30 and #40)");
    CHECK(evs[0].level == K93_TELEMETRY_LEVEL_ERROR && evs[1].level == K93_TELEMETRY_LEVEL_ERROR,
          "all filtered events are ERROR+");

    /* Case-insensitive substring search */
    size_t nsearch = k93_telemetry_read_events(core, evs, 32u, false, "beamhost");
    CHECK(nsearch == 16u, "case-insensitive message search matches all 16");
    size_t nvnc = k93_telemetry_read_events(core, evs, 32u, false, "VNC");
    CHECK(nvnc == 8u, "case-insensitive subsystem search matches 8 vnc events");
    size_t nmax = k93_telemetry_read_events(core, evs, 3u, false, "beam");
    CHECK(nmax == 3u && evs[2].seq == 41u, "max_events caps to latest 3 chronological matches");

    k93_telemetry_destroy(core);
}

/* =========================================================================
 * Test 2: Disk JSONL Persistence & Session Rotation Bounds (Max 8 / 4 MiB)
 * ========================================================================= */

static void test_disk_persistence_and_rotation_bounds(void) {
    char base[256];
    make_temp_dir(base, sizeof(base), "disk_rot");

    /* Verify exact v2.0.0 defaults */
    K93TelemetryConfig def_cfg;
    k93_telemetry_config_init(&def_cfg, base, "K93Desk", "1.3.0");
    CHECK(def_cfg.max_sessions == 8u, "default max_sessions is 8");
    CHECK(def_cfg.max_total_bytes == (4u * 1024u * 1024u), "default max_total_bytes is 4 MiB");

    /* Case A: Max 8 sessions bound across 13 explicit rotations in the same second */
    K93TelemetryCore *core = k93_telemetry_create(&def_cfg);
    CHECK(core != NULL, "disk telemetry create");

    char tdir[512];
    char spath[512];
    CHECK(k93_telemetry_get_dir(core, tdir, sizeof(tdir)) == 0, "get_dir ok");
    CHECK(strstr(tdir, "/K93Telemetry") != NULL, "telemetry dir includes /K93Telemetry");
    CHECK(k93_telemetry_get_active_session_path(core, spath, sizeof(spath)) == 0, "get active path");
    CHECK(strstr(spath, "session_") != NULL && strstr(spath, ".jsonl") != NULL,
          "session filename follows session_<YYYYMMDD_HHMMSS>.jsonl");

    (void)k93_telemetry_log_state(core, "beam", "idle", "connecting", "user tap");
    (void)k93_telemetry_log_net_stage(core, "beam", "tls_handshake", "10.0.0.5", 49300u,
                                      14.25, -29184, ECONNRESET, "MBEDTLS_ERR_SSL_INVALID_RECORD");
    (void)k93_telemetry_log_memory_pressure(core, 2, 26u * 1024u * 1024u, 28u * 1024u * 1024u, 30u * 1024u * 1024u);
    CHECK(k93_telemetry_flush(core) == 0, "flush active JSONL");

    size_t flen = 0u;
    char *raw = read_entire_file(spath, &flen);
    CHECK(raw != NULL && flen > 0u, "active JSONL file exists and is non-empty");
    size_t line_count = 0u;
    CHECK(validate_jsonl_lines(raw, flen, &line_count) && line_count >= 4u,
          "every line in JSONL file is valid single-line JSON");
    CHECK(strstr(raw, "tls_handshake") != NULL && strstr(raw, "-29184") != NULL,
          "TLS stage error code persisted to JSONL");
    free(raw);

    for (int r = 0; r < 12; r++) {
        CHECK(k93_telemetry_rotate_session(core, "test rotation") == 0, "rotate session succeeds");
        (void)k93_telemetry_log(core, K93_TELEMETRY_LEVEL_INFO, K93_TELEMETRY_CAT_CUSTOM,
                                "rot", "marker", r, 0, -1.0, "rotation marker", NULL);
    }

    K93TelemetrySessionInfo sessions[32];
    size_t scount = k93_telemetry_list_sessions(core, sessions, 32u);
    CHECK(scount == 8u, "max 8 sessions strictly enforced after 13 sessions");
    CHECK(sessions[0].is_active, "newest listed session is active");

    K93TelemetryPostmortemSummary sum;
    CHECK(k93_telemetry_get_summary(core, &sum) == 0, "summary after rotations");
    CHECK(sum.disk_session_count == 8u, "summary disk_session_count == 8");
    CHECK(sum.memory_warning_count == 1u, "memory_warning_count == 1");

    k93_telemetry_destroy(core);

    /* Case B: Tight byte quota (max 6 sessions, max 12 KiB total, auto per-session rotation) */
    char base_bytes[256];
    make_temp_dir(base_bytes, sizeof(base_bytes), "byte_cap");

    K93TelemetryConfig bcfg;
    k93_telemetry_config_init(&bcfg, base_bytes, "K93Reader", "1.1.0");
    bcfg.max_sessions = 6u;
    bcfg.max_total_bytes = 12u * 1024u;
    bcfg.max_session_bytes = 2048u;

    K93TelemetryCore *bcore = k93_telemetry_create(&bcfg);
    CHECK(bcore != NULL, "byte-bounded telemetry create");

    /* Write ~60 KiB of structured telemetry events */
    for (int i = 0; i < 240; i++) {
        char payload[192];
        (void)snprintf(payload, sizeof(payload),
                       "OPDS feed page fetch item=%d status=200 payload_padding=abcdefghijklmnopqrstuvwxyz0123456789", i);
        (void)k93_telemetry_log(bcore, K93_TELEMETRY_LEVEL_INFO, K93_TELEMETRY_CAT_PROTOCOL,
                                "opds", "fetch_entry", 0, 0, 12.5, payload,
                                "{\"feed\":\"catalog\",\"entries\":25}");
    }
    CHECK(k93_telemetry_flush(bcore) == 0, "flush after 60 KiB burst");

    K93TelemetryPostmortemSummary bsum;
    CHECK(k93_telemetry_get_summary(bcore, &bsum) == 0, "summary after byte-bounded burst");
    CHECK(bsum.disk_session_count >= 2u && bsum.disk_session_count <= 6u,
          "automatic rotation happened and stayed <= 6 sessions");
    CHECK(bsum.disk_total_bytes > 0u && bsum.disk_total_bytes <= 12u * 1024u,
          "disk_total_bytes strictly bounded <= 12 KiB quota");

    /* Verify clear_sessions resets disk cleanly */
    CHECK(k93_telemetry_clear_sessions(bcore) == 0, "clear_sessions succeeds");
    CHECK(k93_telemetry_get_summary(bcore, &bsum) == 0, "summary after clear");
    CHECK(bsum.disk_session_count == 1u, "exactly 1 fresh session after clear");

    k93_telemetry_destroy(bcore);
    rm_rf_dir(base);
    rm_rf_dir(base_bytes);
}

/* =========================================================================
 * Test 3: Automatic Secret Redaction (Zero-Secret-Leak)
 * ========================================================================= */

static void test_secret_redaction(void) {
    /* Key sensitivity matrix */
    CHECK(k93_telemetry_key_is_sensitive("password", 8u), "key: password sensitive");
    CHECK(k93_telemetry_key_is_sensitive("vnc_password", 12u), "key: vnc_password sensitive");
    CHECK(k93_telemetry_key_is_sensitive("token", 5u), "key: token sensitive");
    CHECK(k93_telemetry_key_is_sensitive("accessToken", 11u), "key: accessToken sensitive");
    CHECK(k93_telemetry_key_is_sensitive("key", 3u), "key: key sensitive");
    CHECK(k93_telemetry_key_is_sensitive("api_key", 7u), "key: api_key sensitive");
    CHECK(k93_telemetry_key_is_sensitive("auth", 4u), "key: auth sensitive");
    CHECK(k93_telemetry_key_is_sensitive("Authorization", 13u), "key: Authorization sensitive");
    CHECK(k93_telemetry_key_is_sensitive("secret", 6u), "key: secret sensitive");
    CHECK(k93_telemetry_key_is_sensitive("client_secret", 13u), "key: client_secret sensitive");
    CHECK(k93_telemetry_key_is_sensitive("bearer", 6u), "key: bearer sensitive");
    CHECK(k93_telemetry_key_is_sensitive("cookie", 6u), "key: cookie sensitive");
    CHECK(k93_telemetry_key_is_sensitive("Set-Cookie", 10u), "key: Set-Cookie sensitive");
    CHECK(k93_telemetry_key_is_sensitive("pair_pin", 8u), "key: pair_pin sensitive");

    /* Safe non-secret telemetry metadata must remain visible */
    CHECK(!k93_telemetry_key_is_sensitive("auth_method", 11u), "key: auth_method safe");
    CHECK(!k93_telemetry_key_is_sensitive("auth_result", 11u), "key: auth_result safe");
    CHECK(!k93_telemetry_key_is_sensitive("keyframe_requests", 17u), "key: keyframe_requests safe");
    CHECK(!k93_telemetry_key_is_sensitive("ping_ms", 7u), "key: ping_ms safe");
    CHECK(!k93_telemetry_key_is_sensitive("fps", 3u), "key: fps safe");

    /* Free-text redaction */
    char out[512];
    (void)k93_telemetry_redact_text(
        "GET https://alice:SuperSecret99@opds.example.org/books?token=tok_ABC987&page=2 "
        "Authorization: Bearer jwt_XYZ_secret_777 Cookie: sid=cookieSecret42",
        out, sizeof(out));
    CHECK(strstr(out, "SuperSecret99") == NULL, "URL password redacted");
    CHECK(strstr(out, "tok_ABC987") == NULL, "query token redacted");
    CHECK(strstr(out, "jwt_XYZ_secret_777") == NULL, "Bearer token redacted");
    CHECK(strstr(out, "cookieSecret42") == NULL, "Cookie header redacted");
    CHECK(strstr(out, "opds.example.org/books") != NULL, "URL host/path preserved");
    CHECK(strstr(out, "page=2") != NULL, "non-sensitive query param preserved");
    CHECK(strstr(out, "[REDACTED]") != NULL, "redaction marker present");

    /* Basic auth & key=value & dynamically constructed PEM block */
    char pem_msg[256];
    (void)snprintf(pem_msg, sizeof(pem_msg),
                   "auth_hdr=Basic dXNlcjpzZWNyZXQ= password=\"hunter2\" %sTEST %s-----BODYDATA-----END TEST %s-----",
                   "-----BEGIN ", "PRIVATE KEY", "PRIVATE KEY");
    (void)k93_telemetry_redact_text(pem_msg, out, sizeof(out));
    CHECK(strstr(out, "dXNlcjpzZWNyZXQ=") == NULL, "Basic auth value redacted");
    CHECK(strstr(out, "hunter2") == NULL, "quoted password redacted");
    CHECK(strstr(out, "BODYDATA") == NULL, "PEM private key body redacted");
    CHECK(strstr(out, "[REDACTED_PRIVATE_KEY]") != NULL, "PEM redaction marker emitted");

    /* JSON tree redaction */
    const char *raw_json =
        "{\"host\":\"desk.local\",\"port\":5900,\"auth_method\":\"ARD sec=30\","
        "\"keyframe_requests\":5,\"password\":\"MyVncPass!\",\"token\":\"tok999\","
        "\"api_key\":\"key888\",\"secret\":\"sec777\",\"bearer\":\"br666\","
        "\"cookie\":\"ck555\",\"Authorization\":\"Bearer hdr444\","
        "\"nested\":{\"credentials\":{\"user\":\"u\",\"pass\":\"nestedSecret333\"}},"
        "\"url\":\"https://bob:urlSecret222@catalog.local/feed\"}";
    char red_json[512];
    (void)k93_telemetry_redact_json(raw_json, red_json, sizeof(red_json));
    CHECK(strstr(red_json, "MyVncPass!") == NULL, "JSON password redacted");
    CHECK(strstr(red_json, "tok999") == NULL, "JSON token redacted");
    CHECK(strstr(red_json, "key888") == NULL, "JSON api_key redacted");
    CHECK(strstr(red_json, "sec777") == NULL, "JSON secret redacted");
    CHECK(strstr(red_json, "br666") == NULL, "JSON bearer redacted");
    CHECK(strstr(red_json, "ck555") == NULL, "JSON cookie redacted");
    CHECK(strstr(red_json, "hdr444") == NULL, "JSON Authorization redacted");
    CHECK(strstr(red_json, "nestedSecret333") == NULL, "JSON nested credentials redacted");
    CHECK(strstr(red_json, "urlSecret222") == NULL, "JSON embedded URL secret redacted");
    CHECK(strstr(red_json, "ARD sec=30") != NULL, "JSON auth_method preserved");
    CHECK(strstr(red_json, "\"keyframe_requests\":5") != NULL, "JSON keyframe_requests preserved");

    /* End-to-end disk & ephemeral secret scrubbing */
    char base[256];
    make_temp_dir(base, sizeof(base), "redact_disk");
    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, base, "RedactApp", "2.0.0");
    K93TelemetryCore *core = k93_telemetry_create(&cfg);
    CHECK(core != NULL, "redact core create");

    CHECK(k93_telemetry_register_secret(core, "Ephemeral_Pass_9182") == 0, "register ephemeral secret");
    (void)k93_telemetry_log(core, K93_TELEMETRY_LEVEL_ERROR, K93_TELEMETRY_CAT_AUTH,
                            "vnc", "auth_rejected", 401, 0, 5.0,
                            "Server echoed Ephemeral_Pass_9182 and password=InlinePass77",
                            raw_json);
    CHECK(k93_telemetry_flush(core) == 0, "flush redacted event");

    char spath[512];
    CHECK(k93_telemetry_get_active_session_path(core, spath, sizeof(spath)) == 0, "active path");
    size_t flen = 0u;
    char *disk = read_entire_file(spath, &flen);
    CHECK(disk != NULL && flen > 0u, "read redacted JSONL file");
    CHECK(strstr(disk, "Ephemeral_Pass_9182") == NULL, "disk JSONL free of ephemeral secret");
    CHECK(strstr(disk, "InlinePass77") == NULL, "disk JSONL free of inline password");
    CHECK(strstr(disk, "MyVncPass!") == NULL, "disk JSONL free of JSON password");
    CHECK(strstr(disk, "tok999") == NULL, "disk JSONL free of JSON token");
    CHECK(strstr(disk, "nestedSecret333") == NULL, "disk JSONL free of nested credentials");
    CHECK(strstr(disk, "ARD sec=30") != NULL, "disk JSONL keeps auth_method");
    free(disk);

    k93_telemetry_clear_secrets(core);
    k93_telemetry_destroy(core);
    rm_rf_dir(base);
}

/* =========================================================================
 * Test 4: Performance Histogram p50 / p95 / p99 Math
 * ========================================================================= */

static void test_histogram_math(void) {
    K93TelemetryHistogram h;
    k93_telemetry_hist_init(&h);
    K93TelemetryHistStats st;

    /* Empty histogram */
    k93_telemetry_hist_stats(&h, &st);
    CHECK(st.window_count == 0u && st.total_samples == 0u && st.p50 == 0.0, "empty hist zeroed");

    /* Single sample + NaN/Inf rejection */
    k93_telemetry_hist_add(&h, 42.5);
    k93_telemetry_hist_add(&h, (double)NAN);
    k93_telemetry_hist_add(&h, (double)INFINITY);
    k93_telemetry_hist_add(&h, -(double)INFINITY);
    k93_telemetry_hist_stats(&h, &st);
    CHECK(st.window_count == 1u && st.total_samples == 1u, "NaN/Inf ignored");
    CHECK_NEAR(st.min_val, 42.5, 1e-6, "single min");
    CHECK_NEAR(st.max_val, 42.5, 1e-6, "single max");
    CHECK_NEAR(st.p50, 42.5, 1e-6, "single p50");
    CHECK_NEAR(st.p95, 42.5, 1e-6, "single p95");
    CHECK_NEAR(st.p99, 42.5, 1e-6, "single p99");

    /* Exact 1..100 dataset inserted in scrambled order */
    k93_telemetry_hist_init(&h);
    for (int i = 0; i < 100; i++) {
        int val = ((i * 37) % 100) + 1; /* gcd(37, 100) == 1 -> permutation of 1..100 */
        k93_telemetry_hist_add(&h, (double)val);
    }
    k93_telemetry_hist_stats(&h, &st);
    CHECK(st.window_count == 100u && st.total_samples == 100u, "100 samples counted");
    CHECK_NEAR(st.min_val, 1.0, 1e-6, "1..100 min == 1.0");
    CHECK_NEAR(st.max_val, 100.0, 1e-6, "1..100 max == 100.0");
    CHECK_NEAR(st.mean_val, 50.5, 1e-6, "1..100 mean == 50.5");
    CHECK_NEAR(st.p50, 50.5, 1e-6, "1..100 p50 == 50.5");
    CHECK_NEAR(st.p95, 95.05, 1e-6, "1..100 p95 == 95.05");
    CHECK_NEAR(st.p99, 99.01, 1e-6, "1..100 p99 == 99.01");

    /* Window wrap-around (> 256 samples): push 1..300 -> retains 45..300 */
    k93_telemetry_hist_init(&h);
    for (int i = 1; i <= 300; i++) {
        k93_telemetry_hist_add(&h, (double)i);
    }
    k93_telemetry_hist_stats(&h, &st);
    CHECK(st.total_samples == 300u, "wrap total_samples == 300");
    CHECK(st.window_count == K93_TELEMETRY_HIST_MAX_SAMPLES, "wrap window_count == 256");
    CHECK_NEAR(st.min_val, 45.0, 1e-6, "wrap min == 45.0");
    CHECK_NEAR(st.max_val, 300.0, 1e-6, "wrap max == 300.0");
    CHECK_NEAR(st.last_val, 300.0, 1e-6, "wrap last == 300.0");
    CHECK(st.min_val <= st.p50 && st.p50 <= st.p95 && st.p95 <= st.p99 && st.p99 <= st.max_val,
          "percentile monotonicity holds");

    /* Perf snapshot aggregation inside K93TelemetryCore */
    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, NULL, "PerfApp", "2.0.0");
    cfg.enable_disk_log = false;
    K93TelemetryCore *core = k93_telemetry_create(&cfg);
    CHECK(core != NULL, "perf core create");

    for (int i = 1; i <= 10; i++) {
        K93TelemetryPerfSnapshot snap;
        k93_telemetry_perf_snapshot_init(&snap);
        snap.fps = 50.0 + (double)i;       /* 51..60 */
        snap.rtt_ms = 10.0 + (double)i;    /* 11..20 */
        snap.decode_ms = 3.0 + (double)i * 0.2;
        snap.upload_ms = 1.0 + (double)i * 0.1;
        snap.mbps = 4.0 + (double)i * 0.5;
        snap.rss_mb = 12.0 + (double)i * 0.05;
        snap.dropped_frames_delta = (i % 3 == 0) ? 1u : 0u;
        snap.keyframe_requests_delta = (i == 5) ? 2u : 0u;
        CHECK(k93_telemetry_record_perf_snapshot(core, "beam", &snap, "{\"still444_tiles\":2}") > 0u,
              "record perf snapshot");
    }

    K93TelemetryPostmortemSummary sum;
    CHECK(k93_telemetry_get_summary(core, &sum) == 0, "perf summary ok");
    CHECK(sum.dropped_frames_total == 3u, "dropped_frames_total == 3");
    CHECK(sum.keyframe_requests_total == 2u, "keyframe_requests_total == 2");
    CHECK_NEAR(sum.metrics[K93_TELEMETRY_METRIC_FPS].p50, 55.5, 1e-6, "fps p50 == 55.5");
    CHECK_NEAR(sum.metrics[K93_TELEMETRY_METRIC_RTT_MS].p95, 19.55, 1e-6, "rtt p95 == 19.55");
    CHECK(sum.metrics[K93_TELEMETRY_METRIC_RSS_MB].window_count == 10u, "rss 10 samples");

    k93_telemetry_destroy(core);
}

/* =========================================================================
 * Test 5: Async-Signal-Safe POSIX Signal & Exception Breadcrumb Recovery
 * ========================================================================= */

static void test_signal_and_exception_breadcrumbs(void) {
    char base[256];
    make_temp_dir(base, sizeof(base), "crash_bc");

    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, base, "CrashTestApp", "2.0.0");

    /* Launch 1: install signal handlers and simulate an async-signal-safe SIGSEGV breadcrumb */
    K93TelemetryCore *core1 = k93_telemetry_create(&cfg);
    CHECK(core1 != NULL, "crash core1 create");
    k93_telemetry_set_last_state(core1, "decoding_h264");
    CHECK(k93_telemetry_install_signal_handlers(core1) == 0, "install POSIX signal handlers");

    char tdir[512];
    char sid1[64];
    CHECK(k93_telemetry_get_dir(core1, tdir, sizeof(tdir)) == 0, "get tdir");
    CHECK(k93_telemetry_get_active_session_id(core1, sid1, sizeof(sid1)) == 0, "get sid1");

    char bc_path[576];
    (void)snprintf(bc_path, sizeof(bc_path), "%s/%s", tdir, K93_TELEMETRY_CRASH_BREADCRUMB_FILE);
    CHECK(k93_telemetry_write_signal_breadcrumb_now(bc_path,
                                                    SIGSEGV,
                                                    1,
                                                    (uintptr_t)0xdeadbeefu,
                                                    sid1,
                                                    "CrashTestApp",
                                                    "2.0.0",
                                                    "decoding_h264") == 0,
          "write async-signal-safe SIGSEGV breadcrumb");

    k93_telemetry_uninstall_signal_handlers();
    k93_telemetry_destroy(core1);

    /* Launch 2: auto-recovers SIGSEGV breadcrumb on create */
    K93TelemetryCore *core2 = k93_telemetry_create(&cfg);
    CHECK(core2 != NULL, "crash core2 create");

    K93TelemetryPostmortemSummary sum2;
    CHECK(k93_telemetry_get_summary(core2, &sum2) == 0, "summary after crash recovery");
    CHECK(sum2.has_recovered_crash, "core2 auto-recovered signal crash breadcrumb");
    CHECK(sum2.crash_breadcrumb_count >= 1u, "crash_breadcrumb_count incremented");
    CHECK(strstr(sum2.recovered_crash_summary, "SIGSEGV") != NULL, "recovered summary names SIGSEGV");
    CHECK(strstr(sum2.recovered_crash_summary, "deadbeef") != NULL, "recovered summary includes fault addr");
    CHECK(strstr(sum2.recovered_crash_summary, "decoding_h264") != NULL, "recovered summary includes last_state");

    /* Breadcrumb file must be unlinked after recovery so Launch 3 does not double-report */
    struct stat st;
    CHECK(stat(bc_path, &st) != 0, "crash_breadcrumb.json unlinked after recovery");

    /* Write an exception breadcrumb containing a secret and verify redaction on recovery */
    CHECK(k93_telemetry_write_exception_breadcrumb(core2,
                                                   "NSInvalidArgumentException",
                                                   "failed with password=CrashSecret123",
                                                   "0 K93Desk 0x1000 | 1 UIKit 0x2000") == 0,
          "write exception breadcrumb");
    k93_telemetry_destroy(core2);

    K93TelemetryCore *core3 = k93_telemetry_create(&cfg);
    CHECK(core3 != NULL, "crash core3 create");
    K93TelemetryPostmortemSummary sum3;
    CHECK(k93_telemetry_get_summary(core3, &sum3) == 0, "summary core3");
    CHECK(sum3.has_recovered_crash, "core3 recovered exception breadcrumb");
    CHECK(strstr(sum3.recovered_crash_summary, "NSInvalidArgumentException") != NULL,
          "recovered exception name present");
    CHECK(strstr(sum3.recovered_crash_summary, "CrashSecret123") == NULL,
          "secret inside exception reason redacted");
    k93_telemetry_destroy(core3);

    /* Launch 4: clean launch -> no crash breadcrumb */
    K93TelemetryCore *core4 = k93_telemetry_create(&cfg);
    CHECK(core4 != NULL, "crash core4 create");
    K93TelemetryPostmortemSummary sum4;
    CHECK(k93_telemetry_get_summary(core4, &sum4) == 0, "summary core4");
    CHECK(!sum4.has_recovered_crash, "no duplicate crash recovery on clean restart");
    k93_telemetry_destroy(core4);

    rm_rf_dir(base);
}

/* =========================================================================
 * Test 6: Export Bundle & Read-Only LAN HTTP Request Dispatcher
 * ========================================================================= */

static void test_export_and_lan_http_api(void) {
    char base[256];
    make_temp_dir(base, sizeof(base), "lan_api");

    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, base, "K93Desk", "1.3.0");
    K93TelemetryCore *core = k93_telemetry_create(&cfg);
    CHECK(core != NULL, "lan api core create");

    (void)k93_telemetry_log(core, K93_TELEMETRY_LEVEL_INFO, K93_TELEMETRY_CAT_NETWORK,
                            "rdp", "starttls_ok", 0, 0, 8.2, "STARTTLS negotiated", "{\"tls\":\"1.3\"}");
    (void)k93_telemetry_log(core, K93_TELEMETRY_LEVEL_ERROR, K93_TELEMETRY_CAT_AUTH,
                            "rdp", "nla_denied", 403, 0, 12.1, "NLA denied password=NoLeakHere",
                            "{\"auth_method\":\"NLA\",\"token\":\"NoLeakTok\"}");

    char active_id[64];
    CHECK(k93_telemetry_get_active_session_id(core, active_id, sizeof(active_id)) == 0, "get active id");

    /* Atomic bundle file export */
    char bundle_path[320];
    (void)snprintf(bundle_path, sizeof(bundle_path), "%s/exported_postmortem.jsonl", base);
    CHECK(k93_telemetry_export_bundle_file(core, bundle_path) == 0, "export bundle file ok");
    size_t blen = 0u;
    char *bdata = read_entire_file(bundle_path, &blen);
    size_t blines = 0u;
    CHECK(bdata != NULL && validate_jsonl_lines(bdata, blen, &blines) && blines >= 3u,
          "exported bundle is valid JSONL");
    CHECK(strstr(bdata, "\"bundle_header\":true") != NULL, "bundle contains postmortem header");
    CHECK(strstr(bdata, "NoLeakHere") == NULL && strstr(bdata, "NoLeakTok") == NULL,
          "exported bundle has zero secrets");
    free(bdata);

    /* HTTP: GET /api/telemetry/sessions */
    int status = 0;
    char ct[96];
    char fname[128];
    char *body = NULL;
    size_t body_len = 0u;

    CHECK(k93_telemetry_handle_http_request(core, "GET", "/api/telemetry/sessions", "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "GET /api/telemetry/sessions matched");
    CHECK(status == 200, "sessions returns 200");
    CHECK(strstr(ct, "application/json") != NULL, "sessions content-type is JSON");
    CHECK(body != NULL && strstr(body, active_id) != NULL, "sessions JSON lists active session");
    free(body);

    /* HTTP: GET /api/telemetry/latest?limit=10&errors_only=1 */
    CHECK(k93_telemetry_handle_http_request(core, "GET", "/api/telemetry/latest", "limit=10&errors_only=1",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "GET /api/telemetry/latest matched");
    CHECK(status == 200, "latest returns 200");
    CHECK(body != NULL && strstr(body, "\"summary\"") != NULL && strstr(body, "nla_denied") != NULL,
          "latest JSON contains summary and error event");
    CHECK(strstr(body, "starttls_ok") == NULL, "latest errors_only excludes INFO events");
    CHECK(strstr(body, "NoLeakHere") == NULL && strstr(body, "NoLeakTok") == NULL,
          "latest JSON has zero leaked secrets");
    free(body);

    /* HTTP: GET /api/telemetry/export/<active_id> */
    char export_url[160];
    (void)snprintf(export_url, sizeof(export_url), "/api/telemetry/export/%s", active_id);
    CHECK(k93_telemetry_handle_http_request(core, "GET", export_url, "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "GET /api/telemetry/export/<id> matched");
    CHECK(status == 200, "export/<id> returns 200");
    CHECK(strstr(ct, "application/x-ndjson") != NULL, "export content-type is ndjson");
    CHECK(strstr(fname, ".jsonl") != NULL, "export filename has .jsonl suffix");
    size_t elines = 0u;
    CHECK(body != NULL && validate_jsonl_lines(body, body_len, &elines) && elines >= 3u,
          "exported session HTTP body is valid JSONL");
    free(body);

    /* HTTP: GET /api/telemetry/export/bundle */
    CHECK(k93_telemetry_handle_http_request(core, "GET", "/api/telemetry/export/bundle", "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "GET /api/telemetry/export/bundle matched");
    CHECK(status == 200 && body != NULL && strstr(body, "postmortem_summary") != NULL,
          "export/bundle returns 200 with summary");
    free(body);

    /* HTTP: Security — reject path traversal & non-GET write methods */
    CHECK(k93_telemetry_handle_http_request(core, "GET", "/api/telemetry/export/../../etc/passwd", "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "traversal route handled");
    CHECK(status == 400, "path traversal strictly rejected with 400");
    free(body);

    CHECK(k93_telemetry_handle_http_request(core, "GET", "/api/telemetry/export/session_19990101_000000", "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "missing session handled");
    CHECK(status == 404, "unknown session returns 404");
    free(body);

    CHECK(k93_telemetry_handle_http_request(core, "POST", "/api/telemetry/sessions", "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "POST handled");
    CHECK(status == 405, "POST rejected with 405 Method Not Allowed (read-only)");
    free(body);

    CHECK(k93_telemetry_handle_http_request(core, "GET", "/health", "",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 1,
          "non-telemetry route returns 1 (not matched)");

    k93_telemetry_destroy(core);
    rm_rf_dir(base);
}

/* =========================================================================
 * Test 7: Multi-Threaded Stress Test (6 Concurrent Pthreads)
 * ========================================================================= */

typedef struct ThreadWorkerArg {
    K93TelemetryCore *core;
    int               tid;
    int               iters;
    volatile int     *stop_flag;
} ThreadWorkerArg;

static void *writer_thread_fn(void *arg) {
    ThreadWorkerArg *a = (ThreadWorkerArg *)arg;
    for (int i = 0; i < a->iters; i++) {
        char msg[128];
        (void)snprintf(msg, sizeof(msg),
                       "worker=%d iter=%d token=ThreadSecret_%d_%d", a->tid, i, a->tid, i);
        K93TelemetryLevel lvl = (i % 25 == 0) ? K93_TELEMETRY_LEVEL_ERROR : K93_TELEMETRY_LEVEL_INFO;
        (void)k93_telemetry_log(a->core, lvl, K93_TELEMETRY_CAT_PROTOCOL,
                                "mt_worker", "tick", (lvl == K93_TELEMETRY_LEVEL_ERROR) ? -10 : 0,
                                0, (double)(i % 15), msg,
                                "{\"password\":\"MTPass!\",\"auth_method\":\"HMAC\"}");
        if (i % 10 == 0) {
            K93TelemetryPerfSnapshot snap;
            k93_telemetry_perf_snapshot_init(&snap);
            snap.fps = 55.0 + (double)(i % 6);
            snap.rtt_ms = 5.0 + (double)(i % 10);
            snap.rss_mb = 14.5;
            snap.dropped_frames_delta = 1u;
            (void)k93_telemetry_record_perf_snapshot(a->core, "mt_perf", &snap, NULL);
        }
    }
    return NULL;
}

static void *reader_thread_fn(void *arg) {
    ThreadWorkerArg *a = (ThreadWorkerArg *)arg;
    K93TelemetryEvent evs[64];
    K93TelemetrySessionInfo sess[16];
    K93TelemetryPostmortemSummary sum;
    while (!*(a->stop_flag)) {
        (void)k93_telemetry_read_events(a->core, evs, 64u, false, "worker");
        (void)k93_telemetry_get_summary(a->core, &sum);
        (void)k93_telemetry_list_sessions(a->core, sess, 16u);
        char *json = NULL;
        size_t jlen = 0u;
        if (k93_telemetry_build_latest_json(a->core, 20u, false, &json, &jlen) == 0) {
            free(json);
        }
    }
    return NULL;
}

static void *rotator_thread_fn(void *arg) {
    ThreadWorkerArg *a = (ThreadWorkerArg *)arg;
    for (int i = 0; i < 6 && !*(a->stop_flag); i++) {
        (void)k93_telemetry_flush(a->core);
        (void)k93_telemetry_rotate_session(a->core, "concurrent rotation");
    }
    return NULL;
}

static void test_thread_safety_stress(void) {
    char base[256];
    make_temp_dir(base, sizeof(base), "mt_stress");

    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, base, "MTStressApp", "2.0.0");
    cfg.ring_capacity = 256u;
    cfg.max_sessions = 8u;
    cfg.max_total_bytes = 64u * 1024u;
    cfg.max_session_bytes = 8u * 1024u;
    cfg.fsync_on_error = false; /* Keep host stress test fast while exercising full mutex/disk paths */

    K93TelemetryCore *core = k93_telemetry_create(&cfg);
    CHECK(core != NULL, "mt core create");

    volatile int stop_flag = 0;
    pthread_t writers[4];
    pthread_t reader;
    pthread_t rotator;
    ThreadWorkerArg wargs[4];
    ThreadWorkerArg rarg = { core, 99, 0, &stop_flag };
    ThreadWorkerArg rotarg = { core, 100, 0, &stop_flag };

    CHECK(pthread_create(&reader, NULL, reader_thread_fn, &rarg) == 0, "spawn reader thread");
    CHECK(pthread_create(&rotator, NULL, rotator_thread_fn, &rotarg) == 0, "spawn rotator thread");
    for (int t = 0; t < 4; t++) {
        wargs[t].core = core;
        wargs[t].tid = t;
        wargs[t].iters = 200;
        wargs[t].stop_flag = &stop_flag;
        CHECK(pthread_create(&writers[t], NULL, writer_thread_fn, &wargs[t]) == 0, "spawn writer thread");
    }

    for (int t = 0; t < 4; t++) {
        (void)pthread_join(writers[t], NULL);
    }
    stop_flag = 1;
    (void)pthread_join(rotator, NULL);
    (void)pthread_join(reader, NULL);

    CHECK(k93_telemetry_flush(core) == 0, "flush after mt stress");

    K93TelemetryPostmortemSummary sum;
    CHECK(k93_telemetry_get_summary(core, &sum) == 0, "summary after mt stress");
    /* 4 * 200 logs + 4 * 20 perf snapshots + session_start + rotations */
    CHECK(sum.total_events >= 881u, "all 880+ concurrent events accounted for");
    CHECK(sum.dropped_frames_total == 80u, "exact 80 concurrent dropped_frames_total");
    CHECK(sum.disk_session_count <= 8u, "concurrent disk_session_count <= 8");
    CHECK(sum.disk_total_bytes <= 64u * 1024u, "concurrent disk_total_bytes <= 64 KiB cap");

    /* Verify strict sequence monotonicity in ring snapshot */
    K93TelemetryEvent evs[256];
    size_t got = k93_telemetry_read_events(core, evs, 256u, false, NULL);
    CHECK(got == 256u, "ring filled cleanly to 256");
    bool mono = true;
    for (size_t i = 1u; i < got; i++) {
        if (evs[i].seq <= evs[i - 1u].seq) {
            mono = false;
            break;
        }
    }
    CHECK(mono, "ring event sequences strictly monotonic under contention");

    /* Verify zero leaked secrets across ALL persisted session files */
    K93TelemetrySessionInfo sess[16];
    size_t sc = k93_telemetry_list_sessions(core, sess, 16u);
    bool leak_found = false;
    bool json_ok = true;
    for (size_t i = 0u; i < sc; i++) {
        size_t fl = 0u;
        char *content = read_entire_file(sess[i].path, &fl);
        if (!content) {
            json_ok = false;
            continue;
        }
        if (strstr(content, "ThreadSecret_") != NULL || strstr(content, "MTPass!") != NULL) {
            leak_found = true;
        }
        if (fl > 0u && !validate_jsonl_lines(content, fl, NULL)) {
            json_ok = false;
        }
        free(content);
    }
    CHECK(!leak_found, "zero secrets leaked across all concurrent session files");
    CHECK(json_ok, "every concurrent session JSONL file contains strictly valid JSON lines");

    k93_telemetry_destroy(core);
    rm_rf_dir(base);
}

/* =========================================================================
 * Test 8: v2.0.0 Code-Review Regression Suite (Quoted Secrets, Ephemeral State,
 *         Huge Double, Auto-Rotation Session ID, Symlink/Limit Hardening)
 * ========================================================================= */

static void test_v200_review_regressions(void) {
    /* 1. Quoted JSON-like keys in redact_text must be scrubbed (CRITICAL fix) */
    char out[512];
    const char *quoted = "{\"password\": \"SuperSecret123\", 'token': 'TokVal99', \"user\": \"ops\"}";
    CHECK(k93_telemetry_redact_text(quoted, out, sizeof(out)) > 0u, "redact_text quoted keys ok");
    CHECK(strstr(out, "SuperSecret123") == NULL && strstr(out, "TokVal99") == NULL,
          "quoted JSON password/token values scrubbed by redact_text");
    CHECK(strstr(out, "[REDACTED]") != NULL && strstr(out, "\"user\": \"ops\"") != NULL,
          "non-sensitive quoted field preserved alongside redaction");

    /* Malformed JSON passed to redact_json falls back to redact_text without leaking quoted secrets */
    const char *malformed = "{\"api_key\": \"BrokenJsonSecret777\", ";
    CHECK(k93_telemetry_redact_json(malformed, out, sizeof(out)) > 0u, "redact_json malformed fallback ok");
    CHECK(strstr(out, "BrokenJsonSecret777") == NULL && strstr(out, "[REDACTED]") != NULL,
          "malformed JSON fallback scrubs quoted api_key secret");

    /* 2. Ephemeral secret scrubbing in set_last_state + huge double perf snapshot + auto-rotation session_id */
    char base[256];
    make_temp_dir(base, sizeof(base), "v200_reg");

    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg, base, "RegApp", "2.0.0\"quoted");
    cfg.max_session_bytes = 2048u;
    cfg.max_total_bytes = 16384u;
    K93TelemetryCore *core = k93_telemetry_create(&cfg);
    CHECK(core != NULL, "regression core create");

    CHECK(k93_telemetry_register_secret(core, "EphemeralStatePass99") == 0, "register ephemeral");
    k93_telemetry_set_last_state(core, "auth_EphemeralStatePass99_step");
    CHECK(k93_telemetry_write_exception_breadcrumb(core, "RegExc", "test reason", "0 frame") == 0,
          "write exception breadcrumb with scrubbed last_state");

    char tdir[512];
    CHECK(k93_telemetry_get_dir(core, tdir, sizeof(tdir)) == 0, "get tdir");
    char bc_path[576];
    (void)snprintf(bc_path, sizeof(bc_path), "%s/%s", tdir, K93_TELEMETRY_CRASH_BREADCRUMB_FILE);
    size_t bc_len = 0u;
    char *bc_txt = read_entire_file(bc_path, &bc_len);
    CHECK(bc_txt != NULL && strstr(bc_txt, "EphemeralStatePass99") == NULL &&
          strstr(bc_txt, "[REDACTED]") != NULL,
          "set_last_state scrubbed ephemeral secret before breadcrumb write");
    free(bc_txt);
    (void)unlink(bc_path);

    /* Huge double (1e100) + quoted app_version must serialize cleanly into valid JSON */
    K93TelemetryPerfSnapshot huge;
    k93_telemetry_perf_snapshot_init(&huge);
    huge.fps = 1e100;
    huge.rtt_ms = 12.5;
    CHECK(k93_telemetry_record_perf_snapshot(core, "perf", &huge, NULL) > 0u, "huge double perf snapshot");

    char *latest_json = NULL;
    size_t latest_len = 0u;
    CHECK(k93_telemetry_build_latest_json(core, 10u, false, &latest_json, &latest_len) == 0 && latest_json != NULL,
          "build latest json with huge double + escaped app_version");
    CHECK(validate_jsonl_lines(latest_json, latest_len, NULL),
          "latest json with huge double and quoted app_version parses as strict JSON");
    CHECK(strstr(latest_json, "2.0.0\\\"quoted") != NULL, "app_version properly JSON-escaped");
    free(latest_json);

    /* Force auto-rotation and verify subsequent JSONL events carry the NEW active session_id */
    char sid_before[64], sid_after[64];
    CHECK(k93_telemetry_get_active_session_id(core, sid_before, sizeof(sid_before)) == 0, "get sid_before");
    for (int i = 0; i < 30; i++) {
        (void)k93_telemetry_log(core, K93_TELEMETRY_LEVEL_INFO, K93_TELEMETRY_CAT_LIFECYCLE,
                                "rot", "pad", 0, 0, 0.0,
                                "padding payload for automatic rotation check 0123456789abcdef", NULL);
    }
    CHECK(k93_telemetry_get_active_session_id(core, sid_after, sizeof(sid_after)) == 0, "get sid_after");
    CHECK(strcmp(sid_before, sid_after) != 0, "auto-rotation created new session_id");

    char *rot_jsonl = NULL;
    size_t rot_len = 0u;
    CHECK(k93_telemetry_export_session_jsonl(core, "latest", &rot_jsonl, &rot_len) == 0 && rot_jsonl != NULL,
          "export latest rotated session jsonl");
    char needle_after[96], needle_before[96];
    (void)snprintf(needle_after, sizeof(needle_after), "\"session_id\":\"%s\"", sid_after);
    (void)snprintf(needle_before, sizeof(needle_before), "\"session_id\":\"%s\"", sid_before);
    CHECK(strstr(rot_jsonl, needle_after) != NULL && strstr(rot_jsonl, needle_before) == NULL,
          "rotated session JSONL carries updated session_id and not stale sid_before");
    CHECK(validate_jsonl_lines(rot_jsonl, rot_len, NULL), "rotated session JSONL strictly valid");
    free(rot_jsonl);

    /* Strict ?limit= validation + symlink export rejection */
    int status = 0;
    char ct[96], fname[128];
    char *body = NULL;
    size_t body_len = 0u;
    CHECK(k93_telemetry_handle_http_request(core, "GET", "/api/telemetry/latest", "limit=garbage",
                                            &status, ct, sizeof(ct), fname, sizeof(fname),
                                            &body, &body_len) == 0,
          "http dispatch latest with invalid limit");
    CHECK(status == 200 && body != NULL, "invalid limit falls back safely to default");
    free(body);

    char sym_path[600];
    (void)snprintf(sym_path, sizeof(sym_path), "%s/session_20990101_000000.jsonl", tdir);
    if (symlink("/etc/hosts", sym_path) == 0) {
        char *sym_buf = NULL;
        size_t sym_len = 0u;
        CHECK(k93_telemetry_export_session_jsonl(core, "session_20990101_000000", &sym_buf, &sym_len) != 0 &&
              sym_buf == NULL,
              "export_session_jsonl rejects symlinked session file");
        (void)unlink(sym_path);
    }

    k93_telemetry_destroy(core);
    rm_rf_dir(base);
}

int main(void) {
    test_ring_buffer_and_filtering();
    test_disk_persistence_and_rotation_bounds();
    test_secret_redaction();
    test_histogram_math();
    test_signal_and_exception_breadcrumbs();
    test_export_and_lan_http_api();
    test_thread_safety_stress();
    test_v200_review_regressions();

    printf("test_telemetry: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
