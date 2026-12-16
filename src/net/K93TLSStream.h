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
    K93_STREAM_ERR_CLOSED        = -12
} K93StreamStatus;

/* Opaque TCP / TLS stream handle. */
typedef struct K93TLSStream K93TLSStream;

/* Opaque reusable pre-parsed CA trust store (avoids re-parsing CAs per connection). */
typedef struct K93TLSCAContext K93TLSCAContext;

/*
 * Optional callback invoked after TLS handshake with the peer leaf certificate's
 * SHA-256 fingerprint (raw 32 bytes + NUL-terminated 64-char lowercase hex).
 * Return 0 to accept the peer certificate, or non-zero to abort with K93_STREAM_ERR_TLS_PIN.
 */
typedef int (*k93_tls_fingerprint_cb)(const uint8_t sha256[32],
                                      const char sha256_hex[65],
                                      void *user_ctx);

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
} K93TLSStreamConfig;

/* Initializes config to safe fail-closed defaults (allow_self_signed = false, timeout = 20000 ms). */
void k93_tls_config_init(K93TLSStreamConfig *cfg, bool use_tls);

/* Reports whether Mbed TLS is compiled into this binary (true on iOS armv7 with HAVE_MBEDTLS=1). */
bool k93_tls_is_available(void);

/* Writes Mbed TLS version string (or "plain-tcp") into `buf`. */
void k93_tls_backend_version(char *buf, size_t cap);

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
const char *k93_stream_get_alpn(const K93TLSStream *stream);
bool k93_stream_get_peer_sha256(const K93TLSStream *stream, uint8_t out_sha256[32]);
const char *k93_stream_last_error(const K93TLSStream *stream);

#ifdef __cplusplus
}
#endif

#endif /* K93_TLS_STREAM_H */
