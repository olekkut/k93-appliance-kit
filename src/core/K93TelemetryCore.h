/*
 * K93TelemetryCore.h
 * K93ApplianceKit v2.0.0 - Pure-C99 Deep Postmortem Telemetry & Flight Recorder Core
 *
 * Features:
 *   - Thread-safe (pthread mutex) bounded in-memory structured event ring buffer
 *   - Rotating JSONL disk flight recorder (<baseDir>/K93Telemetry/session_<YYYYMMDD_HHMMSS>.jsonl)
 *     bounded strictly to max 8 sessions / 4 MiB total with atomic file creation & rotation
 *   - Automatic secret redaction for password/token/key/auth/secret/bearer/cookie fields & text
 *   - Fixed-window performance histograms (p50/p95/p99, min/max/mean) for fps, rtt_ms,
 *     decode_ms, upload_ms, mbps, and rss_mb
 *   - Async-signal-safe POSIX crash signal breadcrumb writer & startup recovery
 *   - Pure-C99 JSON/JSONL payload & read-only HTTP request handler for /api/telemetry/sessions,
 *     /api/telemetry/latest, and /api/telemetry/export/<id>
 *
 * Strictly pure ISO C99 + POSIX (zero UIKit/Foundation/Apple headers; zero clock_gettime/os_unfair_lock).
 */

#ifndef K93_TELEMETRY_CORE_H
#define K93_TELEMETRY_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Default Bounds & Limits ---- */
#define K93_TELEMETRY_DEFAULT_RING_CAPACITY     512u
#define K93_TELEMETRY_MIN_RING_CAPACITY         16u
#define K93_TELEMETRY_MAX_RING_CAPACITY         4096u

#define K93_TELEMETRY_DEFAULT_MAX_SESSIONS      8u
#define K93_TELEMETRY_DEFAULT_MAX_TOTAL_BYTES   (4u * 1024u * 1024u) /* 4 MiB */
#define K93_TELEMETRY_DEFAULT_MAX_SESSION_BYTES (512u * 1024u)       /* 512 KiB */

#define K93_TELEMETRY_HIST_MAX_SAMPLES          256u
#define K93_TELEMETRY_SUBDIR_NAME               "K93Telemetry"
#define K93_TELEMETRY_CRASH_BREADCRUMB_FILE     "crash_breadcrumb.json"

typedef enum K93TelemetryLevel {
    K93_TELEMETRY_LEVEL_DEBUG = 0,
    K93_TELEMETRY_LEVEL_INFO  = 1,
    K93_TELEMETRY_LEVEL_WARN  = 2,
    K93_TELEMETRY_LEVEL_ERROR = 3,
    K93_TELEMETRY_LEVEL_FATAL = 4
} K93TelemetryLevel;

typedef enum K93TelemetryCategory {
    K93_TELEMETRY_CAT_LIFECYCLE = 0,
    K93_TELEMETRY_CAT_STATE     = 1,
    K93_TELEMETRY_CAT_NETWORK   = 2,
    K93_TELEMETRY_CAT_AUTH      = 3,
    K93_TELEMETRY_CAT_PROTOCOL  = 4,
    K93_TELEMETRY_CAT_PERF      = 5,
    K93_TELEMETRY_CAT_MEMORY    = 6,
    K93_TELEMETRY_CAT_CRASH     = 7,
    K93_TELEMETRY_CAT_UI        = 8,
    K93_TELEMETRY_CAT_CUSTOM    = 9
} K93TelemetryCategory;

typedef enum K93TelemetryMetricKind {
    K93_TELEMETRY_METRIC_FPS       = 0,
    K93_TELEMETRY_METRIC_RTT_MS    = 1,
    K93_TELEMETRY_METRIC_DECODE_MS = 2,
    K93_TELEMETRY_METRIC_UPLOAD_MS = 3,
    K93_TELEMETRY_METRIC_MBPS      = 4,
    K93_TELEMETRY_METRIC_RSS_MB    = 5,
    K93_TELEMETRY_METRIC_COUNT     = 6
} K93TelemetryMetricKind;

typedef struct K93TelemetryCore K93TelemetryCore;

typedef struct K93TelemetryConfig {
    const char *base_dir;             /* Base directory; NULL disables disk persistence */
    const char *app_name;             /* Application name (e.g. "K93Desk", "K93Reader") */
    const char *app_version;          /* Version string (e.g. "2.0.0") */
    uint32_t    ring_capacity;        /* In-memory ring slots (default 512) */
    uint32_t    max_sessions;         /* Max retained JSONL files on disk (default 8) */
    uint64_t    max_total_bytes;      /* Max total bytes across all JSONL files (default 4 MiB) */
    uint64_t    max_session_bytes;    /* Max bytes per single session file before rotation (0 = auto) */
    bool        enable_disk_log;      /* Persist JSONL to disk (default true when base_dir != NULL) */
    bool        append_subdir;        /* Append "/K93Telemetry" to base_dir (default true) */
    bool        recover_crash_breadcrumb; /* Auto-recover crash_breadcrumb.json on create (default true) */
    bool        fsync_on_error;       /* fsync() immediately on ERROR/FATAL events (default true) */
} K93TelemetryConfig;

typedef struct K93TelemetryEvent {
    uint64_t             seq;
    uint64_t             timestamp_ms;
    K93TelemetryLevel    level;
    K93TelemetryCategory category;
    int32_t              error_code;
    int32_t              sys_errno;
    double               duration_ms;     /* < 0.0 when unset */
    char                 subsystem[32];
    char                 event_name[64];
    char                 message[256];    /* Secret-redacted */
    char                 fields_json[512];/* Secret-redacted JSON object string or empty */
} K93TelemetryEvent;

typedef struct K93TelemetryHistogram {
    double   samples[K93_TELEMETRY_HIST_MAX_SAMPLES];
    uint32_t head;
    uint32_t count;
    uint64_t total_samples;
    double   last_val;
} K93TelemetryHistogram;

typedef struct K93TelemetryHistStats {
    uint64_t total_samples;
    uint32_t window_count;
    double   min_val;
    double   max_val;
    double   mean_val;
    double   p50;
    double   p95;
    double   p99;
    double   last_val;
} K93TelemetryHistStats;

typedef struct K93TelemetryPerfSnapshot {
    double   fps;                     /* < 0.0 to omit */
    double   rtt_ms;                  /* < 0.0 to omit */
    double   decode_ms;               /* < 0.0 to omit */
    double   upload_ms;               /* < 0.0 to omit */
    double   mbps;                    /* < 0.0 to omit */
    double   rss_mb;                  /* < 0.0 to omit */
    uint64_t dropped_frames_delta;
    uint64_t keyframe_requests_delta;
} K93TelemetryPerfSnapshot;

typedef struct K93TelemetrySessionInfo {
    char     session_id[64];
    char     filename[96];
    char     path[512];
    uint64_t size_bytes;
    uint64_t mtime_epoch;
    bool     is_active;
} K93TelemetrySessionInfo;

typedef struct K93TelemetryPostmortemSummary {
    char                 app_name[64];
    char                 app_version[32];
    char                 session_id[64];
    char                 session_path[512];
    uint64_t             session_start_ms;
    uint64_t             last_event_ms;
    uint64_t             duration_ms;
    uint64_t             total_events;
    uint32_t             ring_count;
    uint32_t             ring_capacity;
    uint64_t             dropped_ring_events;
    uint64_t             error_count;
    uint64_t             warn_count;
    uint64_t             memory_warning_count;
    uint64_t             crash_breadcrumb_count;
    uint64_t             dropped_frames_total;
    uint64_t             keyframe_requests_total;
    uint32_t             disk_session_count;
    uint64_t             disk_total_bytes;
    bool                 has_last_error;
    K93TelemetryEvent    last_error_event;
    K93TelemetryHistStats metrics[K93_TELEMETRY_METRIC_COUNT];
    bool                 has_recovered_crash;
    char                 recovered_crash_summary[256];
} K93TelemetryPostmortemSummary;

/* Observer callback invoked outside the internal mutex whenever an event is recorded. */
typedef void (*k93_telemetry_observer_cb)(const K93TelemetryEvent *event, void *user_ctx);

/* ---- Configuration & Lifecycle ---- */
void              k93_telemetry_config_init(K93TelemetryConfig *cfg,
                                            const char *base_dir,
                                            const char *app_name,
                                            const char *app_version);

K93TelemetryCore *k93_telemetry_create(const K93TelemetryConfig *cfg);
void              k93_telemetry_destroy(K93TelemetryCore *core);

/* Flush and fsync active JSONL file. Returns 0 on success, -1 on error. */
int               k93_telemetry_flush(K93TelemetryCore *core);

/* Atomically rotate to a new session_<YYYYMMDD_HHMMSS>.jsonl file and prune disk quotas. */
int               k93_telemetry_rotate_session(K93TelemetryCore *core, const char *reason);

/* Register/unregister an optional event observer callback (pass NULL cb to clear). */
void              k93_telemetry_set_observer(K93TelemetryCore *core,
                                             k93_telemetry_observer_cb cb,
                                             void *user_ctx);

/* Update last known app/session state string (also mirrored for crash signal breadcrumbs). */
void              k93_telemetry_set_last_state(K93TelemetryCore *core, const char *state_str);

/* ---- Enum Name Helpers ---- */
const char       *k93_telemetry_level_name(K93TelemetryLevel level);
const char       *k93_telemetry_category_name(K93TelemetryCategory category);
const char       *k93_telemetry_metric_name(K93TelemetryMetricKind metric);

/* ---- Structured Event Logging ---- */
/*
 * Record a structured event into the in-memory ring buffer and rotating JSONL disk file.
 * Automatically redacts secrets from both `message` and `fields_json`.
 * Returns monotonic 1-based sequence number (> 0), or 0 on invalid arguments.
 */
uint64_t          k93_telemetry_log(K93TelemetryCore *core,
                                    K93TelemetryLevel level,
                                    K93TelemetryCategory category,
                                    const char *subsystem,
                                    const char *event_name,
                                    int32_t error_code,
                                    int32_t sys_errno,
                                    double duration_ms,
                                    const char *message,
                                    const char *fields_json);

uint64_t          k93_telemetry_log_state(K93TelemetryCore *core,
                                          const char *subsystem,
                                          const char *from_state,
                                          const char *to_state,
                                          const char *reason);

uint64_t          k93_telemetry_log_net_stage(K93TelemetryCore *core,
                                              const char *subsystem,
                                              const char *stage,
                                              const char *host,
                                              uint16_t port,
                                              double duration_ms,
                                              int32_t error_code,
                                              int32_t sys_errno,
                                              const char *detail);

uint64_t          k93_telemetry_log_memory_pressure(K93TelemetryCore *core,
                                                    int32_t tier,
                                                    uint64_t current_rss_bytes,
                                                    uint64_t peak_rss_bytes,
                                                    uint64_t budget_bytes);

/* ---- Performance Histograms & Snapshots ---- */
void              k93_telemetry_hist_init(K93TelemetryHistogram *hist);
void              k93_telemetry_hist_add(K93TelemetryHistogram *hist, double value);
void              k93_telemetry_hist_stats(const K93TelemetryHistogram *hist,
                                           K93TelemetryHistStats *out_stats);

void              k93_telemetry_perf_snapshot_init(K93TelemetryPerfSnapshot *snap);
void              k93_telemetry_record_metric(K93TelemetryCore *core,
                                              K93TelemetryMetricKind metric,
                                              double value);
uint64_t          k93_telemetry_record_perf_snapshot(K93TelemetryCore *core,
                                                     const char *subsystem,
                                                     const K93TelemetryPerfSnapshot *snap,
                                                     const char *extra_fields_json);

/* ---- Ring Inspection, Postmortem Summary & Session Management ---- */
/*
 * Copy up to `max_events` most recent matching events into `out_events` in chronological
 * order (oldest matching first, newest matching last).
 * If `errors_only` is true, only LEVEL_ERROR and LEVEL_FATAL events are returned.
 * If `search_substr` is non-NULL and non-empty, performs case-insensitive substring match
 * across subsystem, event_name, message, and fields_json.
 */
size_t            k93_telemetry_read_events(K93TelemetryCore *core,
                                            K93TelemetryEvent *out_events,
                                            size_t max_events,
                                            bool errors_only,
                                            const char *search_substr);

int               k93_telemetry_get_summary(K93TelemetryCore *core,
                                            K93TelemetryPostmortemSummary *out_summary);

/* List persisted session_*.jsonl files on disk sorted newest first. Returns count written. */
size_t            k93_telemetry_list_sessions(K93TelemetryCore *core,
                                              K93TelemetrySessionInfo *out_sessions,
                                              size_t max_sessions);

int               k93_telemetry_get_dir(const K93TelemetryCore *core,
                                        char *out_buf,
                                        size_t out_cap);
int               k93_telemetry_get_active_session_id(const K93TelemetryCore *core,
                                                      char *out_buf,
                                                      size_t out_cap);
int               k93_telemetry_get_active_session_path(const K93TelemetryCore *core,
                                                        char *out_buf,
                                                        size_t out_cap);

/* Remove persisted session files and rotate cleanly into a fresh session. Returns 0 on success. */
int               k93_telemetry_clear_sessions(K93TelemetryCore *core);

/* ---- Automatic Secret Redaction Helpers ---- */
bool              k93_telemetry_key_is_sensitive(const char *key, size_t key_len);
size_t            k93_telemetry_redact_text(const char *src, char *dst, size_t dst_cap);
size_t            k93_telemetry_redact_json(const char *src_json, char *dst, size_t dst_cap);

/* Optional runtime literal secret scrubbing (up to 16 active secrets, zeroized on clear/destroy). */
int               k93_telemetry_register_secret(K93TelemetryCore *core, const char *secret);
void              k93_telemetry_clear_secrets(K93TelemetryCore *core);
size_t            k93_telemetry_redact_text_for_core(K93TelemetryCore *core,
                                                     const char *src,
                                                     char *dst,
                                                     size_t dst_cap);

/* ---- Async-Signal-Safe POSIX Signal & Exception Breadcrumbs ---- */
int               k93_telemetry_install_signal_handlers(K93TelemetryCore *core);
void              k93_telemetry_uninstall_signal_handlers(void);

/* Async-signal-safe direct breadcrumb writer (no malloc, no stdio, no locks). */
int               k93_telemetry_write_signal_breadcrumb_now(const char *breadcrumb_path,
                                                            int sig,
                                                            int si_code,
                                                            uintptr_t fault_addr,
                                                            const char *session_id,
                                                            const char *app_name,
                                                            const char *app_version,
                                                            const char *last_state);

/* Writes a redacted ObjC/runtime exception breadcrumb file and logs a FATAL event. */
int               k93_telemetry_write_exception_breadcrumb(K93TelemetryCore *core,
                                                           const char *exc_name,
                                                           const char *exc_reason,
                                                           const char *stack_summary);

/*
 * Recovers <telemetryDir>/crash_breadcrumb.json if present, records a FATAL crash event
 * into the active session, removes the breadcrumb file, and copies a summary into out_summary.
 * Returns true if a crash breadcrumb was found and recovered.
 */
bool              k93_telemetry_recover_crash_breadcrumb(K93TelemetryCore *core,
                                                         char *out_summary,
                                                         size_t out_cap);

/* ---- Export & Read-Only LAN HTTP Request Helpers ---- */
/* Write a combined JSONL postmortem bundle (summary header + session JSONL) atomically to dest_path. */
int               k93_telemetry_export_bundle_file(K93TelemetryCore *core,
                                                   const char *dest_path);

/* Build heap-allocated JSON/JSONL payloads (caller must free() *out_buf on return == 0). */
int               k93_telemetry_build_sessions_json(K93TelemetryCore *core,
                                                    char **out_json,
                                                    size_t *out_len);

int               k93_telemetry_build_latest_json(K93TelemetryCore *core,
                                                  size_t max_events,
                                                  bool errors_only,
                                                  char **out_json,
                                                  size_t *out_len);

/*
 * Export a session's JSONL content by session_id ("latest", "current", "bundle", or exact
 * session_<YYYYMMDD_HHMMSS>[_NN][.jsonl]). Strictly rejects path traversal.
 * Returns 0 on success (caller must free *out_buf), -1 invalid arg/traversal, -2 not found, -3 I/O/OOM.
 */
int               k93_telemetry_export_session_jsonl(K93TelemetryCore *core,
                                                     const char *session_id,
                                                     char **out_buf,
                                                     size_t *out_len);

/*
 * Pure-C99 read-only HTTP dispatcher supporting:
 *   GET /api/telemetry/sessions
 *   GET /api/telemetry/latest[?limit=N&errors_only=1]
 *   GET /api/telemetry/export/<id>
 * Sets *out_status (200/400/404/405/500), out_content_type, optional out_filename (for download),
 * and heap-allocated *out_body / *out_body_len (caller must free *out_body when non-NULL).
 * Returns 0 if path matched a telemetry endpoint, 1 if path is not a telemetry route, -1 on arg error.
 */
int               k93_telemetry_handle_http_request(K93TelemetryCore *core,
                                                    const char *method,
                                                    const char *path,
                                                    const char *query,
                                                    int *out_status,
                                                    char *out_content_type,
                                                    size_t ct_cap,
                                                    char *out_filename,
                                                    size_t fn_cap,
                                                    char **out_body,
                                                    size_t *out_body_len);

#ifdef __cplusplus
}
#endif

#endif /* K93_TELEMETRY_CORE_H */
