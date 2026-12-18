#ifndef K93_TLS_STREAM_H
#define K93_TLS_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    K93_STREAM_OK                = 0,
    K93_STREAM_ERR_INVALID_ARG   = -1,
    K93_STREAM_ERR_OOM           = -2,
    K93_STREAM_ERR_RESOLVE       = -3,
    K93_STREAM_ERR_CONNECT       = -4,
    K93_STREAM_ERR_TIMEOUT       = -5,
    K93_STREAM_ERR_IO            = -6,
    K93_STREAM_ERR_TLS_INIT      = -7,
    K93_STREAM_ERR_TLS_HANDSHAKE = -8,
    K93_STREAM_ERR_TLS_VERIFY    = -9,
    K93_STREAM_ERR_TLS_PIN       = -10,
    K93_STREAM_ERR_UNSUPPORTED   = -11,
    K93_STREAM_ERR_CLOSED        = -12,
    K93_STREAM_ERR_ALREADY_TLS   = -13,
    K93_STREAM_ERR_TLS_MISMATCH  = -14
} K93StreamStatus;

/* Opaque TCP / TLS stream handle. */
typedef struct K93TLSStream K93TLSStream;

/* Opaque reusable pre-parsed CA trust store (avoids re-parsing CAs per connection). */
typedef struct K93TLSCAContext K93TLSCAContext;

/* Opaque thread-safe TLS session ticket / ID cache (LRU + TTL, secure-zeroed). */
typedef struct K93TLSSessionCache K93TLSSessionCache;

/* Opaque thread-safe bounded Keep-Alive stream pool (LRU + TTL). */
typedef struct K93StreamPool K93StreamPool;

#define K93_TLS_SESSION_CACHE_DEFAULT_MAX_ENTRIES  32u
#define K93_TLS_SESSION_CACHE_DEFAULT_TTL_SEC      300u
#define K93_TLS_SESSION_MAX_BLOB_BYTES             16384u

#define K93_STREAM_POOL_DEFAULT_MAX_IDLE           6u
#define K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS        30000u

/*
 * Optional callback invoked after TLS handshake with the peer leaf certificate's
 * SHA-256 fingerprint (raw 32 bytes + NUL-terminated 64-char lowercase hex).
 * Return 0 to accept the peer certificate, or non-zero to abort with K93_STREAM_ERR_TLS_PIN.
 */
typedef int (*k93_tls_fingerprint_cb)(const uint8_t sha256[32],
                                      const char sha256_hex[65],
                                      void *user_ctx);

/* Stage identifiers for optional low-level stream telemetry events. */
typedef enum {
    K93_STREAM_STAGE_DNS           = 0,
    K93_STREAM_STAGE_TCP_CONNECT   = 1,
    K93_STREAM_STAGE_TLS_HANDSHAKE = 2,
    K93_STREAM_STAGE_STARTTLS      = 3,
    K93_STREAM_STAGE_IO_ERROR      = 4,
    K93_STREAM_STAGE_CLOSE         = 5
} K93StreamTelemetryStage;

typedef struct {
    K93StreamTelemetryStage stage;
    int status;                   /* K93StreamStatus (0 = OK, negative = error) */
    int os_errno;                 /* Captured POSIX errno (0 if N/A) */
    int mbedtls_err;              /* Raw Mbed TLS negative error code (0 if N/A) */
    uint32_t dns_ms;              /* DNS resolution latency in ms */
    uint32_t tcp_ms;              /* TCP connect latency in ms */
    uint32_t tls_ms;              /* TLS / STARTTLS handshake latency in ms */
    uint32_t total_ms;            /* Total connect/upgrade latency in ms */
    uint16_t port;                /* Remote TCP port (0 if unknown) */
    bool is_tls;                  /* true if TLS is active/attempted */
    bool is_starttls;             /* true if emitted from k93_stream_upgrade_tls() */
    bool session_resumed;         /* true if TLS session ticket/ID was resumed */
    char host[128];               /* Remote host or SNI */
    char tls_version[32];         /* e.g. "TLSv1.3", "TLSv1.2", "plain-tcp" */
    char tls_cipher[64];          /* Negotiated Mbed TLS ciphersuite name */
    char alpn[32];                /* Negotiated ALPN protocol */
    char error_detail[160];       /* mbedtls_strerror() / strerror() / diagnostic text */
} K93StreamTelemetryEvent;

typedef void (*k93_stream_telemetry_cb)(const K93StreamTelemetryEvent *event, void *user_ctx);

typedef struct {
    uint32_t dns_ms;
    uint32_t tcp_ms;
    uint32_t tls_ms;
    uint32_t total_ms;
    int os_errno;
    int mbedtls_err;
    bool session_resumed;
    bool starttls_upgraded;
    char tls_version[32];
    char tls_cipher[64];
    char alpn[32];
} K93StreamMetrics;

typedef struct {
    bool use_tls;                         /* true for TLS 1.2/1.3, false for plain TCP */
    bool allow_self_signed;               /* MUST be false by default (fail-closed!) */
    uint32_t timeout_ms;                  /* Connect/read/write socket timeout (0 = 20000 ms) */
    const char *sni_hostname;             /* Optional SNI override (defaults to connect host) */
    const char * const *alpn_protocols;   /* Optional NULL-terminated list, e.g. {"http/1.1", NULL} */
    const char *certs_dir;                /* Optional certs directory override for K93CABundle */
    const uint8_t *ca_pem;                /* Optional explicit CA PEM buffer */
    size_t ca_pem_len;                    /* Length of ca_pem in bytes */
    const K93TLSCAContext *shared_ca;     /* Optional pre-parsed shared CA context */
    k93_tls_fingerprint_cb fingerprint_cb;/* Optional leaf SHA-256 pinning/TOFU callback */
    void *fingerprint_ctx;                /* User context for fingerprint_cb */
    /* --- v2.0.0 optional extensions (zero-initialized by k93_tls_config_init) --- */
    K93TLSSessionCache *session_cache;    /* Optional TLS session ticket/ID resumption cache */
    const char *session_cache_tag;        /* Optional auth-context isolation tag (e.g. CA gen + pin) */
    k93_stream_telemetry_cb telemetry_cb; /* Optional stage telemetry callback */
    void *telemetry_ctx;                  /* User context for telemetry_cb */
} K93TLSStreamConfig;

/* Initializes config to safe fail-closed defaults (allow_self_signed = false, timeout = 20000 ms). */
void k93_tls_config_init(K93TLSStreamConfig *cfg, bool use_tls);

/* Reports whether Mbed TLS is compiled into this binary (true on iOS armv7 with HAVE_MBEDTLS=1). */
bool k93_tls_is_available(void);

/* Writes Mbed TLS version string (or "POSIX TCP (no TLS)") into `buf`. */
void k93_tls_backend_version(char *buf, size_t cap);

/*
 * Returns true if a raw negative Mbed TLS handshake error code indicates a likely
 * TLS-client-against-plaintext-server mismatch (INVALID_RECORD, BAD_PROTOCOL_VERSION,
 * UNEXPECTED_MESSAGE, UNEXPECTED_RECORD, DECODE_ERROR, or immediate CONN_EOF).
 */
bool k93_tls_error_is_plaintext_mismatch(int mbedtls_err);

/*
 * Registers a process-wide fallback telemetry callback used when a stream's
 * K93TLSStreamConfig.telemetry_cb is NULL. Pass NULL to clear. Thread-safe.
 */
void k93_stream_set_global_telemetry_cb(k93_stream_telemetry_cb cb, void *user_ctx);

/* Updates or clears the per-stream telemetry callback after connect/attach. */
void k93_stream_set_telemetry_cb(K93TLSStream *stream,
                                 k93_stream_telemetry_cb cb,
                                 void *user_ctx);

/*
 * Reusable CA chain context helpers (safe to share read-only across concurrent streams).
 * When HAVE_MBEDTLS is unset/0, tracks validated cert count from K93CABundle.
 */
K93TLSCAContext *k93_tls_ca_create_from_dir(const char *certs_dir);
K93TLSCAContext *k93_tls_ca_create_from_pem(const uint8_t *pem, size_t pem_len);
size_t k93_tls_ca_loaded_count(const K93TLSCAContext *ca);
size_t k93_tls_ca_skipped_count(const K93TLSCAContext *ca);
void k93_tls_ca_free(K93TLSCAContext *ca);

/*
 * Connects to `host:port` over TCP and, when cfg->use_tls is true, performs a TLS 1.2/1.3
 * client handshake with strict certificate verification (unless cfg->allow_self_signed is true).
 * Returns K93_STREAM_OK and stores handle in `*out_stream`, or a negative K93StreamStatus.
 */
int k93_stream_connect(const char *host,
                       uint16_t port,
                       const K93TLSStreamConfig *cfg,
                       K93TLSStream **out_stream);

/*
 * Wraps an already-connected POSIX socket fd into a K93TLSStream (plain TCP).
 * Takes ownership of `fd` (closing stream will close `fd` unless `take_ownership` is false).
 */
int k93_stream_attach_fd(int fd,
                         bool take_ownership,
                         uint32_t timeout_ms,
                         K93TLSStream **out_stream);

/*
 * Mid-stream plain TCP -> Mbed TLS 1.2/1.3 client upgrade (STARTTLS).
 * Intended for RDP TLS/NLA, VNC VeNCrypt, IMAP/SMTP STARTTLS, and Postgres SSLRequest.
 *
 * `stream` must be an open, non-TLS K93TLSStream.
 * `sni_host` is optional (used when cfg->sni_hostname is NULL; falls back to connect host).
 * `cfg` configures verification, CAs, session cache, pinning, ALPN, timeout, and telemetry
 * (cfg->use_tls is treated as true; NULL uses fail-closed defaults).
 *
 * On failure, tears down Mbed TLS state cleanly while leaving `stream` open/inspectable
 * (preserving k93_stream_last_error(), k93_stream_last_mbedtls_error(), k93_stream_last_errno())
 * and returns a negative K93StreamStatus (including K93_STREAM_ERR_TLS_MISMATCH when peer
 * speaks plaintext or drops on ClientHello). Caller remains responsible for k93_stream_close().
 */
int k93_stream_upgrade_tls(K93TLSStream *stream,
                           const char *sni_host,
                           const K93TLSStreamConfig *cfg);

/*
 * Server-side TLS wrap for an accepted socket fd (requires MBEDTLS_SSL_SRV_C when use_tls=true).
 * Returns K93_STREAM_ERR_UNSUPPORTED if TLS server support is not compiled in.
 */
int k93_stream_accept_tls(int fd,
                          bool take_ownership,
                          const uint8_t *cert_pem,
                          size_t cert_pem_len,
                          const uint8_t *key_pem,
                          size_t key_pem_len,
                          uint32_t timeout_ms,
                          K93TLSStream **out_stream);

/* Sets socket SO_RCVTIMEO and SO_SNDTIMEO in milliseconds. */
int k93_stream_set_timeout(K93TLSStream *stream, uint32_t timeout_ms);

/*
 * Waits up to `timeout_ms` ms for `stream` to become readable.
 * Checks mbedtls_ssl_get_bytes_avail() / mbedtls_ssl_check_pending() BEFORE poll()
 * so buffered TLS record bytes never stall waiting on kernel socket readability.
 *
 * timeout_ms: 0 = immediate non-blocking check, >0 = bounded wait (ms), <0 = wait indefinitely.
 * Returns:
 *   1  : readable (buffered TLS bytes ready, kernel POLLIN ready, or peer EOF/HUP/ERR so read won't block)
 *   0  : timed out
 *  <0  : negative K93StreamStatus (INVALID_ARG, CLOSED, IO)
 */
int k93_stream_wait_readable(K93TLSStream *stream, int timeout_ms);

/*
 * Reads up to `len` bytes into `buf`.
 * Returns >0 byte count read, 0 on clean EOF/close_notify, or negative K93StreamStatus.
 */
ssize_t k93_stream_read(K93TLSStream *stream, void *buf, size_t len);

/*
 * Writes up to `len` bytes from `buf`.
 * Returns >0 byte count written, or negative K93StreamStatus.
 */
ssize_t k93_stream_write(K93TLSStream *stream, const void *buf, size_t len);

/*
 * Writes all `len` bytes looping over partial writes.
 * Returns K93_STREAM_OK on full write, or negative K93StreamStatus.
 */
int k93_stream_write_all(K93TLSStream *stream, const void *buf, size_t len);

/* Closes TLS session (sending close_notify if active), closes owned fd, and frees handle. */
void k93_stream_close(K93TLSStream *stream);

/* Inspection helpers. */
int k93_stream_get_fd(const K93TLSStream *stream);
bool k93_stream_is_tls(const K93TLSStream *stream);
bool k93_stream_has_pending(const K93TLSStream *stream);
const char *k93_stream_get_tls_version(const K93TLSStream *stream);
const char *k93_stream_get_tls_cipher(const K93TLSStream *stream);
const char *k93_stream_get_alpn(const K93TLSStream *stream);
bool k93_stream_was_session_resumed(const K93TLSStream *stream);
bool k93_stream_get_peer_sha256(const K93TLSStream *stream, uint8_t out_sha256[32]);
int k93_stream_get_peer_pk_der(const K93TLSStream *stream,
                               uint8_t *out_buf,
                               size_t out_cap,
                               size_t *out_len);
bool k93_stream_get_metrics(const K93TLSStream *stream, K93StreamMetrics *out_metrics);
int k93_stream_last_mbedtls_error(const K93TLSStream *stream);
int k93_stream_last_errno(const K93TLSStream *stream);
const char *k93_stream_last_error(const K93TLSStream *stream);

/* ---------------- TLS Session Ticket / Resumption Cache (Pure C99) ---------------- */

typedef struct {
    size_t entry_count;
    size_t max_entries;
    uint32_t ttl_ms;
    uint64_t hits;
    uint64_t misses;
    uint64_t stores;
    uint64_t evictions;
    uint64_t expirations;
} K93TLSSessionCacheStats;

/* Creates a thread-safe LRU+TTL session cache (0 uses defaults: 32 entries, 300s TTL). */
K93TLSSessionCache *k93_tls_session_cache_create(size_t max_entries, uint32_t ttl_sec);
void k93_tls_session_cache_set_ttl_ms(K93TLSSessionCache *cache, uint32_t ttl_ms);
void k93_tls_session_cache_free(K93TLSSessionCache *cache);
void k93_tls_session_cache_clear(K93TLSSessionCache *cache);
size_t k93_tls_session_cache_prune_expired(K93TLSSessionCache *cache);
void k93_tls_session_cache_stats(K93TLSSessionCache *cache, K93TLSSessionCacheStats *out_stats);

/* Builds an auth-context-isolated cache key from host, port, SNI, verify mode, and tag. */
int k93_tls_session_make_key(const char *host,
                             uint16_t port,
                             const char *sni,
                             bool allow_self_signed,
                             const char *auth_tag,
                             char *out_key,
                             size_t out_cap);

/*
 * Stores/retrieves/removes serialized session blobs (secure-zeroed on evict/expire/clear/free).
 * k93_tls_session_cache_get returns:
 *   K93_STREAM_OK (0)        on cache hit (blob copied to out_blob, *out_len set),
 *   1                        on cache miss or expired entry,
 *   K93_STREAM_ERR_INVALID_ARG (-1) on bad arguments or out_cap too small (*out_len set to needed size).
 */
int k93_tls_session_cache_put(K93TLSSessionCache *cache,
                              const char *key,
                              const uint8_t *blob,
                              size_t blob_len,
                              uint32_t ttl_override_ms);
int k93_tls_session_cache_get(K93TLSSessionCache *cache,
                              const char *key,
                              uint8_t *out_blob,
                              size_t out_cap,
                              size_t *out_len);
bool k93_tls_session_cache_remove(K93TLSSessionCache *cache, const char *key);

/* ---------------- Bounded Keep-Alive Stream Pool (Pure C99) ---------------- */

typedef struct {
    size_t idle_count;
    size_t max_idle;
    uint32_t idle_ttl_ms;
    uint64_t hits;
    uint64_t misses;
    uint64_t releases;
    uint64_t evictions;
    uint64_t expirations;
    uint64_t stale_evictions;
} K93StreamPoolStats;

/* Creates a thread-safe bounded Keep-Alive pool (0 uses defaults: 6 idle sockets, 30000 ms TTL). */
K93StreamPool *k93_stream_pool_create(size_t max_idle, uint32_t idle_ttl_ms);
void k93_stream_pool_free(K93StreamPool *pool);

/* Builds an isolated pool key from host, port, TLS mode, verify mode, and auth tag. */
int k93_stream_pool_make_key(const char *host,
                             uint16_t port,
                             bool use_tls,
                             bool allow_self_signed,
                             const char *auth_tag,
                             char *out_key,
                             size_t out_cap);

/* Non-blocking idle socket health probe (rejects closed/EOF/HUP/ERR or desynced plain TCP). */
bool k93_stream_is_idle_healthy(const K93TLSStream *stream);

/* Acquires a live MRU idle stream matching `key`, or returns NULL. */
K93TLSStream *k93_stream_pool_acquire(K93StreamPool *pool, const char *key);

/* Returns an idle stream to the pool (evicts LRU if full; closes & returns false if unhealthy). */
bool k93_stream_pool_release(K93StreamPool *pool, const char *key, K93TLSStream *stream);

/* Drains and closes all idle streams (for memory warnings, CA reload, or shutdown). */
size_t k93_stream_pool_drain(K93StreamPool *pool);

/* Prunes expired or dead idle streams and returns count closed. */
size_t k93_stream_pool_prune_expired(K93StreamPool *pool);

/* Dynamically updates max idle limit and TTL, closing excess LRU streams immediately. */
void k93_stream_pool_set_limits(K93StreamPool *pool, size_t max_idle, uint32_t idle_ttl_ms);

/* Snapshots pool counters and occupancy. */
void k93_stream_pool_stats(K93StreamPool *pool, K93StreamPoolStats *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* K93_TLS_STREAM_H */
