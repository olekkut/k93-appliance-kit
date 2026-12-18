#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "net/K93TLSStream.h"
#include "net/K93CABundle.h"
#include "core/K93Crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
#include <psa/crypto.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>
#endif

#define K93_TLS_DEFAULT_TIMEOUT_MS         20000u
#define K93_TLS_MAX_ALPN_PROTOS            8u
#define K93_TLS_MAX_ALPN_LEN               32u
#define K93_TLS_SESSION_CACHE_HARD_MAX     256u
#define K93_TLS_SESSION_KEY_CAP            320u
#define K93_STREAM_POOL_HARD_MAX           64u
#define K93_STREAM_POOL_KEY_CAP            320u

struct K93TLSCAContext {
    size_t loaded_count;
    size_t skipped_count;
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_x509_crt crt;
    bool initialized;
#endif
};

typedef struct {
    bool in_use;
    char key[K93_TLS_SESSION_KEY_CAP];
    uint8_t *blob;
    size_t blob_len;
    uint64_t created_ms;
    uint64_t expires_ms;
    uint64_t access_seq;
} K93TLSSessionEntry;

struct K93TLSSessionCache {
    pthread_mutex_t mu;
    K93TLSSessionEntry *entries;
    size_t max_entries;
    size_t entry_count;
    uint32_t ttl_ms;
    uint64_t seq;
    uint64_t hits;
    uint64_t misses;
    uint64_t stores;
    uint64_t evictions;
    uint64_t expirations;
};

typedef struct {
    bool in_use;
    char key[K93_STREAM_POOL_KEY_CAP];
    K93TLSStream *stream;
    uint64_t last_used_ms;
    uint64_t access_seq;
} K93StreamPoolEntry;

struct K93StreamPool {
    pthread_mutex_t mu;
    K93StreamPoolEntry entries[K93_STREAM_POOL_HARD_MAX];
    size_t max_idle;
    size_t idle_count;
    uint32_t idle_ttl_ms;
    uint64_t seq;
    uint64_t hits;
    uint64_t misses;
    uint64_t releases;
    uint64_t evictions;
    uint64_t expirations;
    uint64_t stale_evictions;
};

struct K93TLSStream {
    int fd;
    bool owns_fd;
    bool is_tls;
    bool closed;
    uint32_t timeout_ms;
    char remote_host[128];
    uint16_t remote_port;
    bool has_peer_sha256;
    uint8_t peer_sha256[32];
    uint8_t *peer_pk_der;
    size_t peer_pk_der_len;
    char tls_version[32];
    char tls_cipher[64];
    char alpn_negotiated[K93_TLS_MAX_ALPN_LEN];
    char last_error[160];
    int last_mbedtls_err;
    int last_errno;
    K93StreamMetrics metrics;
    k93_stream_telemetry_cb telemetry_cb;
    void *telemetry_ctx;

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    K93TLSCAContext *owned_ca;
    K93TLSSessionCache *session_cache;
    char session_cache_key[K93_TLS_SESSION_KEY_CAP];
    bool mbedtls_active;
    bool handshake_done;
    bool saw_server_cert_verify;
    char alpn_storage[K93_TLS_MAX_ALPN_PROTOS][K93_TLS_MAX_ALPN_LEN];
    const char *alpn_ptrs[K93_TLS_MAX_ALPN_PROTOS + 1u];
#if defined(MBEDTLS_SSL_SRV_C)
    mbedtls_x509_crt srv_cert;
    mbedtls_pk_context srv_key;
    bool srv_creds_active;
#endif
#endif
};

/* ---------------- Global Telemetry Hook & PSA Init ---------------- */

static pthread_mutex_t g_k93_telemetry_mu = PTHREAD_MUTEX_INITIALIZER;
static k93_stream_telemetry_cb g_k93_telemetry_cb = NULL;
static void *g_k93_telemetry_ctx = NULL;

void k93_stream_set_global_telemetry_cb(k93_stream_telemetry_cb cb, void *user_ctx) {
    pthread_mutex_lock(&g_k93_telemetry_mu);
    g_k93_telemetry_cb = cb;
    g_k93_telemetry_ctx = user_ctx;
    pthread_mutex_unlock(&g_k93_telemetry_mu);
}

void k93_stream_set_telemetry_cb(K93TLSStream *stream,
                                 k93_stream_telemetry_cb cb,
                                 void *user_ctx) {
    if (!stream) return;
    stream->telemetry_cb = cb;
    stream->telemetry_ctx = user_ctx;
}

static bool k93_has_telemetry_sink(k93_stream_telemetry_cb cb) {
    if (cb) return true;
    pthread_mutex_lock(&g_k93_telemetry_mu);
    bool has_global = (g_k93_telemetry_cb != NULL);
    pthread_mutex_unlock(&g_k93_telemetry_mu);
    return has_global;
}

static void k93_emit_telemetry(k93_stream_telemetry_cb cb,
                               void *ctx,
                               const K93StreamTelemetryEvent *ev) {
    if (!ev) return;
    if (cb) {
        cb(ev, ctx);
        return;
    }
    pthread_mutex_lock(&g_k93_telemetry_mu);
    k93_stream_telemetry_cb gcb = g_k93_telemetry_cb;
    void *gctx = g_k93_telemetry_ctx;
    pthread_mutex_unlock(&g_k93_telemetry_mu);
    if (gcb) {
        gcb(ev, gctx);
    }
}

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
static pthread_once_t g_k93_psa_once = PTHREAD_ONCE_INIT;
static psa_status_t g_k93_psa_status = PSA_ERROR_GENERIC_ERROR;

static void k93_psa_init_once(void) {
    g_k93_psa_status = psa_crypto_init();
}

static bool k93_ensure_psa(void) {
    pthread_once(&g_k93_psa_once, k93_psa_init_once);
    return (g_k93_psa_status == PSA_SUCCESS);
}
#endif

/* ---------------- Utilities ---------------- */

static void k93_set_err(K93TLSStream *s, const char *msg) {
    if (!s || !msg) return;
    snprintf(s->last_error, sizeof(s->last_error), "%s", msg);
}

static void k93_tls_secure_zero(void *ptr, size_t len) {
    if (!ptr || len == 0u) return;
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) {
        *p++ = 0u;
    }
}

static char k93_tls_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static uint64_t k93_tls_now_ms(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0 || tv.tv_sec < 0) return 0u;
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static uint32_t k93_elapsed_ms(uint64_t start_ms, uint64_t end_ms) {
    if (end_ms <= start_ms) return 0u;
    uint64_t diff = end_ms - start_ms;
    return (diff > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)diff;
}

static uint32_t k93_clamp_timeout_ms(uint32_t timeout_ms) {
    if (timeout_ms == 0u) return K93_TLS_DEFAULT_TIMEOUT_MS;
    if (timeout_ms > 600000u) return 600000u;
    return timeout_ms;
}

static void k93_format_errno_str(int errnum, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    if (errnum == 0) {
        buf[0] = '\0';
        return;
    }
    char errbuf[128];
    errbuf[0] = '\0';
#if defined(__GLIBC__) && (defined(_GNU_SOURCE) || (!defined(_POSIX_C_SOURCE) && !defined(_XOPEN_SOURCE)))
    const char *s = strerror_r(errnum, errbuf, sizeof(errbuf));
    if (s && s[0] != '\0') {
        snprintf(buf, cap, "%s (errno=%d)", s, errnum);
    } else {
        snprintf(buf, cap, "errno=%d", errnum);
    }
#else
    if (strerror_r(errnum, errbuf, sizeof(errbuf)) == 0 && errbuf[0] != '\0') {
        snprintf(buf, cap, "%s (errno=%d)", errbuf, errnum);
    } else {
        snprintf(buf, cap, "errno=%d", errnum);
    }
#endif
}

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
static void k93_format_mbedtls_err(int mret, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    char msg[128];
    memset(msg, 0, sizeof(msg));
    mbedtls_strerror(mret, msg, sizeof(msg));
    unsigned int mag = (mret < 0) ? (unsigned int)(-(mret + 1)) + 1u : (unsigned int)mret;
    if (msg[0] != '\0') {
        snprintf(buf, cap, "%s (-0x%04X)", msg, mag);
    } else {
        snprintf(buf, cap, "Mbed TLS error (-0x%04X)", mag);
    }
}
#endif

static void k93_apply_socket_options(int fd, uint32_t timeout_ms) {
    if (fd < 0) return;
    uint32_t eff_ms = k93_clamp_timeout_ms(timeout_ms);

    struct timeval tv;
    tv.tv_sec = (time_t)(eff_ms / 1000u);
    tv.tv_usec = (suseconds_t)((eff_ms % 1000u) * 1000u);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#if defined(__APPLE__) && defined(SO_NOSIGPIPE)
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#ifdef FD_CLOEXEC
    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags >= 0) {
        (void)fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC);
    }
#endif
}

static ssize_t k93_posix_send(int fd, const void *buf, size_t len) {
    int flags = 0;
#if !defined(__APPLE__) && defined(MSG_NOSIGNAL)
    flags = MSG_NOSIGNAL;
#endif
    return send(fd, buf, len, flags);
}

static int k93_tcp_connect_timeout(const char *host,
                                   uint16_t port,
                                   uint32_t timeout_ms,
                                   int *out_fd,
                                   uint32_t *out_dns_ms,
                                   uint32_t *out_tcp_ms,
                                   int *out_errno,
                                   char *err_buf,
                                   size_t err_cap) {
    if (out_dns_ms) *out_dns_ms = 0u;
    if (out_tcp_ms) *out_tcp_ms = 0u;
    if (out_errno) *out_errno = 0;
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';

    if (!host || host[0] == '\0' || port == 0u || !out_fd) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    *out_fd = -1;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned int)port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    uint64_t t_dns0 = k93_tls_now_ms();
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, port_str, &hints, &res);
    uint64_t t_dns1 = k93_tls_now_ms();
    if (out_dns_ms) *out_dns_ms = k93_elapsed_ms(t_dns0, t_dns1);

    if (gai != 0 || !res) {
        if (out_errno) *out_errno = errno;
        if (err_buf && err_cap > 0u) {
            const char *gstr = gai_strerror(gai);
            snprintf(err_buf, err_cap, "DNS resolve failed: %s", gstr ? gstr : "unknown");
        }
        return K93_STREAM_ERR_RESOLVE;
    }

    uint32_t eff_ms = k93_clamp_timeout_ms(timeout_ms);
    uint64_t t_tcp0 = t_dns1;
    uint64_t deadline = t_tcp0 + (uint64_t)eff_ms;
    int last_err = K93_STREAM_ERR_CONNECT;
    int saved_errno = 0;

    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        uint64_t now = k93_tls_now_ms();
        if (now < t_tcp0) {
            t_tcp0 = now;
            deadline = now + (uint64_t)eff_ms;
        }
        if (now >= deadline) {
            last_err = K93_STREAM_ERR_TIMEOUT;
            saved_errno = ETIMEDOUT;
            break;
        }
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            saved_errno = errno;
            continue;
        }
#ifdef FD_CLOEXEC
        int fdflags = fcntl(fd, F_GETFD, 0);
        if (fdflags >= 0) (void)fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC);
#endif

        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) {
            (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        }

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            if (fl >= 0) (void)fcntl(fd, F_SETFL, fl);
            k93_apply_socket_options(fd, eff_ms);
            freeaddrinfo(res);
            if (out_tcp_ms) *out_tcp_ms = k93_elapsed_ms(t_tcp0, k93_tls_now_ms());
            *out_fd = fd;
            return K93_STREAM_OK;
        }

        if (errno == EINPROGRESS) {
            for (;;) {
                now = k93_tls_now_ms();
                if (now < t_tcp0) {
                    t_tcp0 = now;
                    deadline = now + (uint64_t)eff_ms;
                }
                if (now >= deadline) {
                    last_err = K93_STREAM_ERR_TIMEOUT;
                    saved_errno = ETIMEDOUT;
                    break;
                }
                uint64_t rem = deadline - now;
                int wait_ms = (rem > (uint64_t)INT_MAX) ? INT_MAX : (int)rem;
                struct pollfd pfd;
                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;

                int pr = poll(&pfd, 1, wait_ms);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    saved_errno = errno;
                    break;
                }
                if (pr == 0) {
                    last_err = K93_STREAM_ERR_TIMEOUT;
                    saved_errno = ETIMEDOUT;
                    break;
                }
                int so_err = 0;
                socklen_t so_len = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) == 0 && so_err == 0) {
                    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl);
                    k93_apply_socket_options(fd, eff_ms);
                    freeaddrinfo(res);
                    if (out_tcp_ms) *out_tcp_ms = k93_elapsed_ms(t_tcp0, k93_tls_now_ms());
                    *out_fd = fd;
                    return K93_STREAM_OK;
                }
                saved_errno = (so_err != 0) ? so_err : errno;
                break;
            }
        } else {
            saved_errno = errno;
        }

        close(fd);
    }

    freeaddrinfo(res);
    if (out_tcp_ms) *out_tcp_ms = k93_elapsed_ms(t_tcp0, k93_tls_now_ms());
    if (out_errno) *out_errno = saved_errno;
    if (err_buf && err_cap > 0u) {
        if (last_err == K93_STREAM_ERR_TIMEOUT) {
            snprintf(err_buf, err_cap, "TCP connect timed out");
        } else if (saved_errno != 0) {
            k93_format_errno_str(saved_errno, err_buf, err_cap);
        } else {
            snprintf(err_buf, err_cap, "TCP connect failed");
        }
    }
    return last_err;
}

void k93_tls_config_init(K93TLSStreamConfig *cfg, bool use_tls) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->use_tls = use_tls;
    cfg->allow_self_signed = false; /* Fail-closed by default */
    cfg->timeout_ms = K93_TLS_DEFAULT_TIMEOUT_MS;
}

bool k93_tls_is_available(void) {
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    return true;
#else
    return false;
#endif
}

void k93_tls_backend_version(char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    char ver[32];
    memset(ver, 0, sizeof(ver));
    mbedtls_version_get_string(ver);
    snprintf(buf, cap, "Mbed TLS %s", ver);
#else
    snprintf(buf, cap, "POSIX TCP (no TLS)");
#endif
}

bool k93_tls_error_is_plaintext_mismatch(int mbedtls_err) {
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    return (mbedtls_err == MBEDTLS_ERR_SSL_INVALID_RECORD ||
            mbedtls_err == MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION ||
            mbedtls_err == MBEDTLS_ERR_SSL_UNEXPECTED_MESSAGE ||
            mbedtls_err == MBEDTLS_ERR_SSL_UNEXPECTED_RECORD ||
            mbedtls_err == MBEDTLS_ERR_SSL_DECODE_ERROR ||
            mbedtls_err == MBEDTLS_ERR_SSL_CONN_EOF);
#else
    return (mbedtls_err == -0x7200 ||
            mbedtls_err == -0x6E80 ||
            mbedtls_err == -0x7700 ||
            mbedtls_err == -0x6700 ||
            mbedtls_err == -0x7300 ||
            mbedtls_err == -0x7280);
#endif
}

/* ---------------- CA Context ---------------- */

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
static int k93_tls_ca_parse_cb(const char *pem_cert, size_t pem_len, void *user_ctx) {
    K93TLSCAContext *ca = (K93TLSCAContext *)user_ctx;
    if (!ca || !pem_cert || pem_len == 0u) return 0;
    int rc = mbedtls_x509_crt_parse(&ca->crt, (const unsigned char *)pem_cert, pem_len + 1u);
    if (rc == 0) {
        ca->loaded_count++;
    } else {
        ca->skipped_count++;
    }
    return 0;
}
#else
static int k93_tls_ca_count_cb(const char *pem_cert, size_t pem_len, void *user_ctx) {
    K93TLSCAContext *ca = (K93TLSCAContext *)user_ctx;
    if (!ca || !pem_cert || pem_len == 0u) return 0;
    ca->loaded_count++;
    return 0;
}
#endif

K93TLSCAContext *k93_tls_ca_create_from_dir(const char *certs_dir) {
    K93TLSCAContext *ca = (K93TLSCAContext *)calloc(1u, sizeof(K93TLSCAContext));
    if (!ca) return NULL;

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (!k93_ensure_psa()) {
        free(ca);
        return NULL;
    }
    mbedtls_x509_crt_init(&ca->crt);
    ca->initialized = true;
    int rc = k93_ca_foreach_effective_cert(certs_dir, k93_tls_ca_parse_cb, ca, NULL);
#else
    int rc = k93_ca_foreach_effective_cert(certs_dir, k93_tls_ca_count_cb, ca, NULL);
#endif
    if (rc != K93_CA_OK || ca->loaded_count == 0u) {
        k93_tls_ca_free(ca);
        return NULL;
    }
    return ca;
}

K93TLSCAContext *k93_tls_ca_create_from_pem(const uint8_t *pem, size_t pem_len) {
    if (!pem || pem_len == 0u) return NULL;
    K93CABundleInfo info;
    if (k93_ca_validate_pem(pem, pem_len, &info) != K93_CA_OK || info.cert_count == 0u) {
        return NULL;
    }

    K93TLSCAContext *ca = (K93TLSCAContext *)calloc(1u, sizeof(K93TLSCAContext));
    if (!ca) return NULL;

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (!k93_ensure_psa()) {
        free(ca);
        return NULL;
    }
    mbedtls_x509_crt_init(&ca->crt);
    ca->initialized = true;
    int emitted = k93_ca_foreach_pem_cert(pem, pem_len, k93_tls_ca_parse_cb, ca);
#else
    int emitted = k93_ca_foreach_pem_cert(pem, pem_len, k93_tls_ca_count_cb, ca);
#endif
    if (emitted <= 0 || ca->loaded_count == 0u) {
        k93_tls_ca_free(ca);
        return NULL;
    }
    return ca;
}

size_t k93_tls_ca_loaded_count(const K93TLSCAContext *ca) {
    return ca ? ca->loaded_count : 0u;
}

size_t k93_tls_ca_skipped_count(const K93TLSCAContext *ca) {
    return ca ? ca->skipped_count : 0u;
}

void k93_tls_ca_free(K93TLSCAContext *ca) {
    if (!ca) return;
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (ca->initialized) {
        mbedtls_x509_crt_free(&ca->crt);
    }
#endif
    free(ca);
}

/* ---------------- Mbed TLS Custom BIO & Client TLS Handshake Core ---------------- */

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
static int k93_tls_bio_send(void *ctx, const unsigned char *buf, size_t len) {
    K93TLSStream *s = (K93TLSStream *)ctx;
    if (!s || s->fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    if (len > (size_t)INT_MAX) len = (size_t)INT_MAX;

    for (;;) {
        ssize_t n = k93_posix_send(s->fd, buf, len);
        if (n >= 0) return (int)n;
        if (errno == EINTR) continue;
        s->last_errno = errno;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_TIMEOUT;
        return MBEDTLS_ERR_SSL_CONN_EOF;
    }
}

static int k93_tls_bio_recv(void *ctx, unsigned char *buf, size_t len) {
    K93TLSStream *s = (K93TLSStream *)ctx;
    if (!s || s->fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    if (len > (size_t)INT_MAX) len = (size_t)INT_MAX;

    for (;;) {
        ssize_t n = recv(s->fd, buf, len, 0);
        if (n >= 0) return (int)n;
        if (errno == EINTR) continue;
        s->last_errno = errno;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_TIMEOUT;
        return MBEDTLS_ERR_SSL_CONN_EOF;
    }
}

static int k93_tls_verify_observe_cb(void *ctx,
                                     mbedtls_x509_crt *crt,
                                     int depth,
                                     uint32_t *flags) {
    (void)crt;
    (void)depth;
    (void)flags;
    K93TLSStream *s = (K93TLSStream *)ctx;
    if (s) {
        s->saw_server_cert_verify = true;
    }
    return 0;
}

static void k93_stream_reset_tls_state(K93TLSStream *s) {
    if (!s) return;
    if (s->mbedtls_active) {
        mbedtls_ssl_free(&s->ssl);
        mbedtls_ssl_config_free(&s->conf);
        mbedtls_ctr_drbg_free(&s->ctr_drbg);
        mbedtls_entropy_free(&s->entropy);
#if defined(MBEDTLS_SSL_SRV_C)
        if (s->srv_creds_active) {
            mbedtls_x509_crt_free(&s->srv_cert);
            mbedtls_pk_free(&s->srv_key);
            s->srv_creds_active = false;
        }
#endif
        s->mbedtls_active = false;
    }
    if (s->owned_ca) {
        k93_tls_ca_free(s->owned_ca);
        s->owned_ca = NULL;
    }
    if (s->peer_pk_der) {
        free(s->peer_pk_der);
        s->peer_pk_der = NULL;
        s->peer_pk_der_len = 0u;
    }
    s->is_tls = false;
    s->handshake_done = false;
    s->saw_server_cert_verify = false;
    s->has_peer_sha256 = false;
    memset(s->peer_sha256, 0, sizeof(s->peer_sha256));
    s->session_cache = NULL;
    s->session_cache_key[0] = '\0';
    snprintf(s->tls_version, sizeof(s->tls_version), "plain-tcp");
    s->tls_cipher[0] = '\0';
    s->alpn_negotiated[0] = '\0';
}

static size_t k93_tls_export_session_blob(K93TLSStream *s, uint8_t **out_blob) {
    if (out_blob) *out_blob = NULL;
    if (!s || !out_blob || !s->mbedtls_active) return 0u;

    mbedtls_ssl_session sess;
    mbedtls_ssl_session_init(&sess);
    size_t written = 0u;
    if (mbedtls_ssl_get_session(&s->ssl, &sess) == 0) {
        size_t need = 0u;
        int rc = mbedtls_ssl_session_save(&sess, NULL, 0u, &need);
        if ((rc == 0 || rc == MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL) &&
            need > 0u && need <= K93_TLS_SESSION_MAX_BLOB_BYTES) {
            uint8_t *blob = (uint8_t *)malloc(need);
            if (blob) {
                if (mbedtls_ssl_session_save(&sess, blob, need, &written) == 0 && written > 0u) {
                    *out_blob = blob;
                } else {
                    k93_tls_secure_zero(blob, need);
                    free(blob);
                    written = 0u;
                }
            }
        }
    }
    mbedtls_ssl_session_free(&sess);
    return written;
}

static void k93_tls_save_session_to_cache(K93TLSStream *s) {
    if (!s || !s->session_cache || s->session_cache_key[0] == '\0') return;
    if (!s->mbedtls_active || !s->handshake_done) return;

    uint8_t *blob = NULL;
    size_t written = k93_tls_export_session_blob(s, &blob);
    if (blob && written > 0u) {
        (void)k93_tls_session_cache_put(s->session_cache,
                                        s->session_cache_key,
                                        blob,
                                        written,
                                        0u);
        k93_tls_secure_zero(blob, written);
        free(blob);
    }
}

static int k93_stream_start_client_tls(K93TLSStream *s,
                                       const char *sni_override,
                                       const K93TLSStreamConfig *cfg,
                                       bool is_starttls,
                                       uint64_t total_start_ms) {
    if (!s || !cfg) return K93_STREAM_ERR_INVALID_ARG;

    uint64_t t_tls0 = k93_tls_now_ms();
    k93_stream_telemetry_cb tcb = cfg->telemetry_cb ? cfg->telemetry_cb : s->telemetry_cb;
    void *tctx = cfg->telemetry_cb ? cfg->telemetry_ctx : s->telemetry_ctx;
    s->telemetry_cb = tcb;
    s->telemetry_ctx = tctx;

    const char *sni = NULL;
    if (cfg->sni_hostname && cfg->sni_hostname[0] != '\0') {
        sni = cfg->sni_hostname;
    } else if (sni_override && sni_override[0] != '\0') {
        sni = sni_override;
    } else if (s->remote_host[0] != '\0') {
        sni = s->remote_host;
    }

    K93StreamTelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.stage = is_starttls ? K93_STREAM_STAGE_STARTTLS : K93_STREAM_STAGE_TLS_HANDSHAKE;
    ev.port = s->remote_port;
    ev.is_tls = true;
    ev.is_starttls = is_starttls;
    ev.dns_ms = s->metrics.dns_ms;
    ev.tcp_ms = s->metrics.tcp_ms;
    snprintf(ev.host, sizeof(ev.host), "%s",
             (s->remote_host[0] != '\0') ? s->remote_host : (sni ? sni : ""));

    s->last_mbedtls_err = 0;
    s->last_errno = 0;
    s->last_error[0] = '\0';
    s->saw_server_cert_verify = false;

    if (!k93_ensure_psa()) {
        k93_set_err(s, "PSA crypto initialization failed");
        ev.status = K93_STREAM_ERR_TLS_INIT;
        ev.tls_ms = k93_elapsed_ms(t_tls0, k93_tls_now_ms());
        ev.total_ms = k93_elapsed_ms(total_start_ms, k93_tls_now_ms());
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
        k93_emit_telemetry(tcb, tctx, &ev);
        return K93_STREAM_ERR_TLS_INIT;
    }

    mbedtls_entropy_init(&s->entropy);
    mbedtls_ctr_drbg_init(&s->ctr_drbg);
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    s->mbedtls_active = true;

    const char *pers = is_starttls ? "k93kit_starttls" : "k93kit_tls_stream";
    int mret = mbedtls_ctr_drbg_seed(&s->ctr_drbg,
                                     mbedtls_entropy_func,
                                     &s->entropy,
                                     (const unsigned char *)pers,
                                     strlen(pers));
    if (mret == 0) {
        mret = mbedtls_ssl_config_defaults(&s->conf,
                                           MBEDTLS_SSL_IS_CLIENT,
                                           MBEDTLS_SSL_TRANSPORT_STREAM,
                                           MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (mret != 0) {
        s->last_mbedtls_err = mret;
        k93_format_mbedtls_err(mret, s->last_error, sizeof(s->last_error));
        ev.status = K93_STREAM_ERR_TLS_INIT;
        ev.mbedtls_err = mret;
        ev.tls_ms = k93_elapsed_ms(t_tls0, k93_tls_now_ms());
        ev.total_ms = k93_elapsed_ms(total_start_ms, k93_tls_now_ms());
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
        s->metrics.mbedtls_err = mret;
        s->metrics.tls_ms = ev.tls_ms;
        s->metrics.total_ms = ev.total_ms;
        k93_emit_telemetry(tcb, tctx, &ev);
        k93_stream_reset_tls_state(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    /* Fail-closed verification by default; OPTIONAL when explicitly opted into self-signed
     * so peer certificate is still captured for fingerprint pinning / TOFU. */
    mbedtls_ssl_conf_authmode(&s->conf,
                              cfg->allow_self_signed
                                  ? MBEDTLS_SSL_VERIFY_OPTIONAL
                                  : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->ctr_drbg);
    mbedtls_ssl_conf_verify(&s->conf, k93_tls_verify_observe_cb, s);

#if defined(MBEDTLS_SSL_SESSION_TICKETS) && defined(MBEDTLS_SSL_CLI_C)
    mbedtls_ssl_conf_session_tickets(&s->conf, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
    mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(
        &s->conf, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
#endif
#endif

    /* Load CA trust store: explicit shared_ca > explicit ca_pem > certs_dir / bundled */
    const K93TLSCAContext *ca_to_use = cfg->shared_ca;
    if (!ca_to_use) {
        if (cfg->ca_pem && cfg->ca_pem_len > 0u) {
            s->owned_ca = k93_tls_ca_create_from_pem(cfg->ca_pem, cfg->ca_pem_len);
        } else {
            s->owned_ca = k93_tls_ca_create_from_dir(cfg->certs_dir);
        }
        ca_to_use = s->owned_ca;
    }

    if (!ca_to_use && !cfg->allow_self_signed) {
        k93_set_err(s, "Failed loading trusted CA store");
        ev.status = K93_STREAM_ERR_TLS_INIT;
        ev.tls_ms = k93_elapsed_ms(t_tls0, k93_tls_now_ms());
        ev.total_ms = k93_elapsed_ms(total_start_ms, k93_tls_now_ms());
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
        k93_emit_telemetry(tcb, tctx, &ev);
        k93_stream_reset_tls_state(s);
        return K93_STREAM_ERR_TLS_INIT;
    }
    if (ca_to_use) {
        mbedtls_ssl_conf_ca_chain(&s->conf, (mbedtls_x509_crt *)&ca_to_use->crt, NULL);
    }

    /* Copy ALPN protocol names into stream-owned storage */
    if (cfg->alpn_protocols && cfg->alpn_protocols[0]) {
        size_t n = 0u;
        for (size_t i = 0u; cfg->alpn_protocols[i] != NULL && n < K93_TLS_MAX_ALPN_PROTOS; i++) {
            size_t plen = strlen(cfg->alpn_protocols[i]);
            if (plen > 0u && plen < K93_TLS_MAX_ALPN_LEN) {
                memcpy(s->alpn_storage[n], cfg->alpn_protocols[i], plen + 1u);
                s->alpn_ptrs[n] = s->alpn_storage[n];
                n++;
            }
        }
        s->alpn_ptrs[n] = NULL;
        if (n > 0u) {
            mret = mbedtls_ssl_conf_alpn_protocols(&s->conf, s->alpn_ptrs);
            if (mret != 0) {
                s->last_mbedtls_err = mret;
                k93_format_mbedtls_err(mret, s->last_error, sizeof(s->last_error));
                ev.status = K93_STREAM_ERR_TLS_INIT;
                ev.mbedtls_err = mret;
                ev.tls_ms = k93_elapsed_ms(t_tls0, k93_tls_now_ms());
                ev.total_ms = k93_elapsed_ms(total_start_ms, k93_tls_now_ms());
                snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
                k93_emit_telemetry(tcb, tctx, &ev);
                k93_stream_reset_tls_state(s);
                return K93_STREAM_ERR_TLS_INIT;
            }
        }
    }

    mret = mbedtls_ssl_setup(&s->ssl, &s->conf);
    if (mret == 0 && sni && sni[0] != '\0') {
        mret = mbedtls_ssl_set_hostname(&s->ssl, sni);
    }
    if (mret != 0) {
        s->last_mbedtls_err = mret;
        k93_format_mbedtls_err(mret, s->last_error, sizeof(s->last_error));
        ev.status = K93_STREAM_ERR_TLS_INIT;
        ev.mbedtls_err = mret;
        ev.tls_ms = k93_elapsed_ms(t_tls0, k93_tls_now_ms());
        ev.total_ms = k93_elapsed_ms(total_start_ms, k93_tls_now_ms());
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
        k93_emit_telemetry(tcb, tctx, &ev);
        k93_stream_reset_tls_state(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    /* Attempt TLS session resumption from optional session cache.
     * When fingerprint_cb is set, skip session resumption because TLS 1.3 PSK
     * resumption omits the server Certificate message (peer_cert == NULL), which
     * would bypass or fail live leaf certificate pin/TOFU verification.
     * When session_cache_tag is omitted, derive an automatic isolation tag from
     * custom CA, certs_dir, shared_ca, and ALPN so distinct trust configs never share tickets. */
    bool session_attempted = false;
    if (cfg->session_cache && !cfg->fingerprint_cb) {
        const char *key_host = (s->remote_host[0] != '\0') ? s->remote_host : (sni ? sni : "");
        char auto_tag[160];
        const char *effective_tag = cfg->session_cache_tag;
        if (!effective_tag || effective_tag[0] == '\0') {
            char ca_part[24] = "defca";
            char dir_part[24] = "";
            char alpn_part[48] = "";
            if (cfg->ca_pem && cfg->ca_pem_len > 0u) {
                uint8_t digest[32];
                char hex[65];
                k93_sha256((const uint8_t *)cfg->ca_pem, cfg->ca_pem_len, digest);
                if (k93_hex_encode(digest, 8u, hex, sizeof(hex)) == 0) {
                    snprintf(ca_part, sizeof(ca_part), "pem:%s", hex);
                }
            } else if (cfg->shared_ca) {
                snprintf(ca_part, sizeof(ca_part), "sca:%p", (const void *)cfg->shared_ca);
            }
            if (cfg->certs_dir && cfg->certs_dir[0] != '\0') {
                uint8_t digest[32];
                char hex[65];
                k93_sha256((const uint8_t *)cfg->certs_dir, strlen(cfg->certs_dir), digest);
                if (k93_hex_encode(digest, 8u, hex, sizeof(hex)) == 0) {
                    snprintf(dir_part, sizeof(dir_part), "|dir:%s", hex);
                }
            }
            if (cfg->alpn_protocols && cfg->alpn_protocols[0] != NULL) {
                char alpn_join[128];
                size_t alpn_len = 0u;
                for (size_t ai = 0u; cfg->alpn_protocols[ai] != NULL && alpn_len + 2u < sizeof(alpn_join); ai++) {
                    const char *proto = cfg->alpn_protocols[ai];
                    size_t plen = strlen(proto);
                    if (ai > 0u) {
                        alpn_join[alpn_len++] = ',';
                    }
                    size_t avail = sizeof(alpn_join) - 1u - alpn_len;
                    size_t copy_n = (plen < avail) ? plen : avail;
                    memcpy(alpn_join + alpn_len, proto, copy_n);
                    alpn_len += copy_n;
                }
                alpn_join[alpn_len] = '\0';
                uint8_t digest[32];
                char hex[65];
                k93_sha256((const uint8_t *)alpn_join, alpn_len, digest);
                if (k93_hex_encode(digest, 8u, hex, sizeof(hex)) == 0) {
                    snprintf(alpn_part, sizeof(alpn_part), "|alpn:%s", hex);
                }
            }
            if (strcmp(ca_part, "defca") != 0 || dir_part[0] != '\0' || alpn_part[0] != '\0') {
                snprintf(auto_tag, sizeof(auto_tag), "%s%s%s", ca_part, dir_part, alpn_part);
                effective_tag = auto_tag;
            }
        }
        if (key_host[0] != '\0' &&
            k93_tls_session_make_key(key_host,
                                     s->remote_port,
                                     sni,
                                     cfg->allow_self_signed,
                                     effective_tag,
                                     s->session_cache_key,
                                     sizeof(s->session_cache_key)) == K93_STREAM_OK) {
            s->session_cache = cfg->session_cache;
            uint8_t *blob = (uint8_t *)malloc(K93_TLS_SESSION_MAX_BLOB_BYTES);
            if (blob) {
                size_t blob_len = 0u;
                int grc = k93_tls_session_cache_get(s->session_cache,
                                                    s->session_cache_key,
                                                    blob,
                                                    K93_TLS_SESSION_MAX_BLOB_BYTES,
                                                    &blob_len);
                if (grc == K93_STREAM_OK && blob_len > 0u) {
                    mbedtls_ssl_session cached_sess;
                    mbedtls_ssl_session_init(&cached_sess);
                    if (mbedtls_ssl_session_load(&cached_sess, blob, blob_len) == 0) {
                        if (mbedtls_ssl_set_session(&s->ssl, &cached_sess) == 0) {
                            session_attempted = true;
                        }
                    } else {
                        (void)k93_tls_session_cache_remove(s->session_cache, s->session_cache_key);
                    }
                    mbedtls_ssl_session_free(&cached_sess);
                }
                k93_tls_secure_zero(blob, K93_TLS_SESSION_MAX_BLOB_BYTES);
                free(blob);
            }
        }
    }

    mbedtls_ssl_set_bio(&s->ssl, s, k93_tls_bio_send, k93_tls_bio_recv, NULL);

    uint8_t *pending_ticket_blob = NULL;
    size_t pending_ticket_len = 0u;
    while ((mret = mbedtls_ssl_handshake(&s->ssl)) != 0) {
        if (mret == MBEDTLS_ERR_SSL_WANT_READ || mret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
#if defined(MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        if (mret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            /* Hold ticket privately until verify + pin checks succeed */
            if (s->session_cache && s->session_cache_key[0] != '\0') {
                uint8_t *next_blob = NULL;
                size_t next_len = k93_tls_export_session_blob(s, &next_blob);
                if (next_blob && next_len > 0u) {
                    if (pending_ticket_blob) {
                        k93_tls_secure_zero(pending_ticket_blob, pending_ticket_len);
                        free(pending_ticket_blob);
                    }
                    pending_ticket_blob = next_blob;
                    pending_ticket_len = next_len;
                }
            }
            continue;
        }
#endif
        if (pending_ticket_blob) {
            k93_tls_secure_zero(pending_ticket_blob, pending_ticket_len);
            free(pending_ticket_blob);
            pending_ticket_blob = NULL;
            pending_ticket_len = 0u;
        }
        if (session_attempted && s->session_cache && s->session_cache_key[0] != '\0') {
            (void)k93_tls_session_cache_remove(s->session_cache, s->session_cache_key);
        }

        int out_rc = K93_STREAM_ERR_TLS_HANDSHAKE;
        if (mret == MBEDTLS_ERR_SSL_TIMEOUT) {
            out_rc = K93_STREAM_ERR_TIMEOUT;
        } else if (mret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            out_rc = K93_STREAM_ERR_TLS_VERIFY;
        } else if (k93_tls_error_is_plaintext_mismatch(mret)) {
            out_rc = K93_STREAM_ERR_TLS_MISMATCH;
        }

        s->last_mbedtls_err = mret;
        k93_format_mbedtls_err(mret, s->last_error, sizeof(s->last_error));

        uint64_t t_now = k93_tls_now_ms();
        ev.status = out_rc;
        ev.os_errno = s->last_errno;
        ev.mbedtls_err = mret;
        ev.tls_ms = k93_elapsed_ms(t_tls0, t_now);
        ev.total_ms = k93_elapsed_ms(total_start_ms, t_now);
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);

        s->metrics.os_errno = s->last_errno;
        s->metrics.mbedtls_err = mret;
        s->metrics.tls_ms = ev.tls_ms;
        s->metrics.total_ms = ev.total_ms;

        k93_emit_telemetry(tcb, tctx, &ev);
        k93_stream_reset_tls_state(s);
        return out_rc;
    }

    s->handshake_done = true;
    s->is_tls = true;

    if (!cfg->allow_self_signed && mbedtls_ssl_get_verify_result(&s->ssl) != 0u) {
        if (pending_ticket_blob) {
            k93_tls_secure_zero(pending_ticket_blob, pending_ticket_len);
            free(pending_ticket_blob);
        }
        if (session_attempted && s->session_cache && s->session_cache_key[0] != '\0') {
            (void)k93_tls_session_cache_remove(s->session_cache, s->session_cache_key);
        }
        s->last_mbedtls_err = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
        k93_format_mbedtls_err(MBEDTLS_ERR_X509_CERT_VERIFY_FAILED, s->last_error, sizeof(s->last_error));

        uint64_t t_now = k93_tls_now_ms();
        ev.status = K93_STREAM_ERR_TLS_VERIFY;
        ev.mbedtls_err = s->last_mbedtls_err;
        ev.tls_ms = k93_elapsed_ms(t_tls0, t_now);
        ev.total_ms = k93_elapsed_ms(total_start_ms, t_now);
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
        s->metrics.mbedtls_err = s->last_mbedtls_err;
        s->metrics.tls_ms = ev.tls_ms;
        s->metrics.total_ms = ev.total_ms;
        k93_emit_telemetry(tcb, tctx, &ev);
        k93_stream_reset_tls_state(s);
        return K93_STREAM_ERR_TLS_VERIFY;
    }

    /* Extract peer leaf certificate SHA-256 fingerprint & SPKI DER (for CredSSP NLA / TOFU) */
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&s->ssl);
    if (peer && peer->raw.p && peer->raw.len > 0u) {
        k93_sha256(peer->raw.p, peer->raw.len, s->peer_sha256);
        s->has_peer_sha256 = true;
        if (peer->pk_raw.p && peer->pk_raw.len > 0u && peer->pk_raw.len <= 16384u) {
            s->peer_pk_der = (uint8_t *)malloc(peer->pk_raw.len);
            if (s->peer_pk_der) {
                memcpy(s->peer_pk_der, peer->pk_raw.p, peer->pk_raw.len);
                s->peer_pk_der_len = peer->pk_raw.len;
            }
        }
    }

    if (cfg->fingerprint_cb) {
        bool pin_ok = false;
        if (s->has_peer_sha256) {
            char hex[65];
            if (k93_hex_encode(s->peer_sha256, 32u, hex, sizeof(hex)) == 0 &&
                cfg->fingerprint_cb(s->peer_sha256, hex, cfg->fingerprint_ctx) == 0) {
                pin_ok = true;
            }
        }
        if (!pin_ok) {
            if (pending_ticket_blob) {
                k93_tls_secure_zero(pending_ticket_blob, pending_ticket_len);
                free(pending_ticket_blob);
            }
            if (session_attempted && s->session_cache && s->session_cache_key[0] != '\0') {
                (void)k93_tls_session_cache_remove(s->session_cache, s->session_cache_key);
            }
            k93_set_err(s, "Peer TLS certificate rejected by fingerprint pin/TOFU callback");
            uint64_t t_now = k93_tls_now_ms();
            ev.status = K93_STREAM_ERR_TLS_PIN;
            ev.tls_ms = k93_elapsed_ms(t_tls0, t_now);
            ev.total_ms = k93_elapsed_ms(total_start_ms, t_now);
            snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", s->last_error);
            s->metrics.tls_ms = ev.tls_ms;
            s->metrics.total_ms = ev.total_ms;
            k93_emit_telemetry(tcb, tctx, &ev);
            k93_stream_reset_tls_state(s);
            return K93_STREAM_ERR_TLS_PIN;
        }
    }

    const char *ver = mbedtls_ssl_get_version(&s->ssl);
    if (ver) {
        snprintf(s->tls_version, sizeof(s->tls_version), "%s", ver);
    }
    const char *cipher = mbedtls_ssl_get_ciphersuite(&s->ssl);
    if (cipher) {
        snprintf(s->tls_cipher, sizeof(s->tls_cipher), "%s", cipher);
    }
    const char *alpn = mbedtls_ssl_get_alpn_protocol(&s->ssl);
    if (alpn) {
        snprintf(s->alpn_negotiated, sizeof(s->alpn_negotiated), "%s", alpn);
    }

    bool resumed = (session_attempted && !s->saw_server_cert_verify);
    uint64_t t_done = k93_tls_now_ms();
    s->metrics.tls_ms = k93_elapsed_ms(t_tls0, t_done);
    s->metrics.total_ms = k93_elapsed_ms(total_start_ms, t_done);
    s->metrics.session_resumed = resumed;
    s->metrics.starttls_upgraded = is_starttls;
    s->metrics.os_errno = 0;
    s->metrics.mbedtls_err = 0;
    snprintf(s->metrics.tls_version, sizeof(s->metrics.tls_version), "%s", s->tls_version);
    snprintf(s->metrics.tls_cipher, sizeof(s->metrics.tls_cipher), "%s", s->tls_cipher);
    snprintf(s->metrics.alpn, sizeof(s->metrics.alpn), "%s", s->alpn_negotiated);

    /* Export verified & pinned session for resumption on future connections */
    if (pending_ticket_blob && pending_ticket_len > 0u) {
        if (s->session_cache && s->session_cache_key[0] != '\0') {
            (void)k93_tls_session_cache_put(s->session_cache,
                                            s->session_cache_key,
                                            pending_ticket_blob,
                                            pending_ticket_len,
                                            0u);
        }
        k93_tls_secure_zero(pending_ticket_blob, pending_ticket_len);
        free(pending_ticket_blob);
    } else {
        k93_tls_save_session_to_cache(s);
    }

    ev.status = K93_STREAM_OK;
    ev.tls_ms = s->metrics.tls_ms;
    ev.total_ms = s->metrics.total_ms;
    ev.session_resumed = resumed;
    snprintf(ev.tls_version, sizeof(ev.tls_version), "%s", s->tls_version);
    snprintf(ev.tls_cipher, sizeof(ev.tls_cipher), "%s", s->tls_cipher);
    snprintf(ev.alpn, sizeof(ev.alpn), "%s", s->alpn_negotiated);
    k93_emit_telemetry(tcb, tctx, &ev);

    return K93_STREAM_OK;
}
#endif

/* ---------------- Connect, Attach & STARTTLS Upgrade ---------------- */

int k93_stream_connect(const char *host,
                       uint16_t port,
                       const K93TLSStreamConfig *cfg,
                       K93TLSStream **out_stream) {
    if (!host || host[0] == '\0' || port == 0u || !out_stream) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    *out_stream = NULL;

    K93TLSStreamConfig local_cfg;
    if (cfg) {
        local_cfg = *cfg;
    } else {
        k93_tls_config_init(&local_cfg, false);
    }
    if (local_cfg.timeout_ms == 0u) {
        local_cfg.timeout_ms = K93_TLS_DEFAULT_TIMEOUT_MS;
    }

    uint64_t t_total0 = k93_tls_now_ms();

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)
    if (local_cfg.use_tls) {
        K93StreamTelemetryEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.stage = K93_STREAM_STAGE_TLS_HANDSHAKE;
        ev.status = K93_STREAM_ERR_UNSUPPORTED;
        ev.port = port;
        ev.is_tls = true;
        snprintf(ev.host, sizeof(ev.host), "%s", host);
        snprintf(ev.error_detail, sizeof(ev.error_detail), "Mbed TLS not compiled in");
        k93_emit_telemetry(local_cfg.telemetry_cb, local_cfg.telemetry_ctx, &ev);
        return K93_STREAM_ERR_UNSUPPORTED;
    }
#endif

    int fd = -1;
    uint32_t dns_ms = 0u;
    uint32_t tcp_ms = 0u;
    int conn_errno = 0;
    char conn_err[160];
    int rc = k93_tcp_connect_timeout(host,
                                     port,
                                     local_cfg.timeout_ms,
                                     &fd,
                                     &dns_ms,
                                     &tcp_ms,
                                     &conn_errno,
                                     conn_err,
                                     sizeof(conn_err));
    if (rc != K93_STREAM_OK) {
        K93StreamTelemetryEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.stage = (rc == K93_STREAM_ERR_RESOLVE)
                       ? K93_STREAM_STAGE_DNS
                       : K93_STREAM_STAGE_TCP_CONNECT;
        ev.status = rc;
        ev.os_errno = conn_errno;
        ev.dns_ms = dns_ms;
        ev.tcp_ms = tcp_ms;
        ev.total_ms = k93_elapsed_ms(t_total0, k93_tls_now_ms());
        ev.port = port;
        ev.is_tls = local_cfg.use_tls;
        snprintf(ev.host, sizeof(ev.host), "%s", host);
        snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", conn_err);
        k93_emit_telemetry(local_cfg.telemetry_cb, local_cfg.telemetry_ctx, &ev);
        return rc;
    }

    K93TLSStream *s = (K93TLSStream *)calloc(1u, sizeof(K93TLSStream));
    if (!s) {
        close(fd);
        return K93_STREAM_ERR_OOM;
    }
    s->fd = fd;
    s->owns_fd = true;
    s->is_tls = false;
    s->timeout_ms = local_cfg.timeout_ms;
    snprintf(s->remote_host, sizeof(s->remote_host), "%s", host);
    s->remote_port = port;
    s->telemetry_cb = local_cfg.telemetry_cb;
    s->telemetry_ctx = local_cfg.telemetry_ctx;
    s->metrics.dns_ms = dns_ms;
    s->metrics.tcp_ms = tcp_ms;
    s->metrics.total_ms = k93_elapsed_ms(t_total0, k93_tls_now_ms());
    snprintf(s->tls_version, sizeof(s->tls_version), "plain-tcp");
    snprintf(s->metrics.tls_version, sizeof(s->metrics.tls_version), "plain-tcp");

    if (!local_cfg.use_tls) {
        K93StreamTelemetryEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.stage = K93_STREAM_STAGE_TCP_CONNECT;
        ev.status = K93_STREAM_OK;
        ev.dns_ms = dns_ms;
        ev.tcp_ms = tcp_ms;
        ev.total_ms = s->metrics.total_ms;
        ev.port = port;
        ev.is_tls = false;
        snprintf(ev.host, sizeof(ev.host), "%s", host);
        snprintf(ev.tls_version, sizeof(ev.tls_version), "plain-tcp");
        k93_emit_telemetry(local_cfg.telemetry_cb, local_cfg.telemetry_ctx, &ev);

        *out_stream = s;
        return K93_STREAM_OK;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    rc = k93_stream_start_client_tls(s, host, &local_cfg, false, t_total0);
    if (rc != K93_STREAM_OK) {
        k93_stream_close(s);
        return rc;
    }
    *out_stream = s;
    return K93_STREAM_OK;
#else
    k93_stream_close(s);
    return K93_STREAM_ERR_UNSUPPORTED;
#endif
}

int k93_stream_attach_fd(int fd,
                         bool take_ownership,
                         uint32_t timeout_ms,
                         K93TLSStream **out_stream) {
    if (fd < 0 || !out_stream) return K93_STREAM_ERR_INVALID_ARG;
    *out_stream = NULL;

    K93TLSStream *s = (K93TLSStream *)calloc(1u, sizeof(K93TLSStream));
    if (!s) return K93_STREAM_ERR_OOM;

    s->fd = fd;
    s->owns_fd = take_ownership;
    s->is_tls = false;
    s->timeout_ms = (timeout_ms == 0u) ? K93_TLS_DEFAULT_TIMEOUT_MS : timeout_ms;
    snprintf(s->tls_version, sizeof(s->tls_version), "plain-tcp");
    snprintf(s->metrics.tls_version, sizeof(s->metrics.tls_version), "plain-tcp");
    k93_apply_socket_options(fd, s->timeout_ms);

    *out_stream = s;
    return K93_STREAM_OK;
}

int k93_stream_upgrade_tls(K93TLSStream *stream,
                           const char *sni_host,
                           const K93TLSStreamConfig *cfg) {
    if (!stream) return K93_STREAM_ERR_INVALID_ARG;
    if (stream->closed || stream->fd < 0) return K93_STREAM_ERR_CLOSED;
    if (stream->is_tls) {
        k93_set_err(stream, "Stream is already using TLS");
        return K93_STREAM_ERR_ALREADY_TLS;
    }

    K93TLSStreamConfig local_cfg;
    if (cfg) {
        local_cfg = *cfg;
    } else {
        k93_tls_config_init(&local_cfg, true);
    }
    local_cfg.use_tls = true;
    if (local_cfg.timeout_ms > 0u) {
        stream->timeout_ms = k93_clamp_timeout_ms(local_cfg.timeout_ms);
        k93_apply_socket_options(stream->fd, stream->timeout_ms);
    } else {
        local_cfg.timeout_ms = stream->timeout_ms ? stream->timeout_ms : K93_TLS_DEFAULT_TIMEOUT_MS;
    }

    if (sni_host && sni_host[0] != '\0' && stream->remote_host[0] == '\0') {
        snprintf(stream->remote_host, sizeof(stream->remote_host), "%s", sni_host);
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    uint64_t t0 = k93_tls_now_ms();
    return k93_stream_start_client_tls(stream, sni_host, &local_cfg, true, t0);
#else
    k93_stream_telemetry_cb tcb = local_cfg.telemetry_cb ? local_cfg.telemetry_cb : stream->telemetry_cb;
    void *tctx = local_cfg.telemetry_cb ? local_cfg.telemetry_ctx : stream->telemetry_ctx;
    stream->last_mbedtls_err = 0;
    stream->last_errno = 0;
    k93_set_err(stream, "TLS upgrade unsupported (Mbed TLS not compiled in)");

    K93StreamTelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.stage = K93_STREAM_STAGE_STARTTLS;
    ev.status = K93_STREAM_ERR_UNSUPPORTED;
    ev.port = stream->remote_port;
    ev.is_tls = true;
    ev.is_starttls = true;
    ev.dns_ms = stream->metrics.dns_ms;
    ev.tcp_ms = stream->metrics.tcp_ms;
    const char *h = (local_cfg.sni_hostname && local_cfg.sni_hostname[0] != '\0')
                        ? local_cfg.sni_hostname
                        : ((sni_host && sni_host[0] != '\0') ? sni_host : stream->remote_host);
    snprintf(ev.host, sizeof(ev.host), "%s", h ? h : "");
    snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", stream->last_error);
    k93_emit_telemetry(tcb, tctx, &ev);
    return K93_STREAM_ERR_UNSUPPORTED;
#endif
}

int k93_stream_accept_tls(int fd,
                          bool take_ownership,
                          const uint8_t *cert_pem,
                          size_t cert_pem_len,
                          const uint8_t *key_pem,
                          size_t key_pem_len,
                          uint32_t timeout_ms,
                          K93TLSStream **out_stream) {
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS && defined(MBEDTLS_SSL_SRV_C)
    if (fd < 0 || !cert_pem || cert_pem_len == 0u || cert_pem_len > K93_CA_MAX_PEM_BYTES ||
        !key_pem || key_pem_len == 0u || key_pem_len > K93_CA_MAX_PEM_BYTES || !out_stream) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    *out_stream = NULL;
    if (!k93_ensure_psa()) {
        return K93_STREAM_ERR_TLS_INIT;
    }

    K93TLSStream *s = (K93TLSStream *)calloc(1u, sizeof(K93TLSStream));
    if (!s) return K93_STREAM_ERR_OOM;

    s->fd = fd;
    s->owns_fd = false; /* Only take ownership once handshake succeeds */
    s->is_tls = true;
    s->timeout_ms = k93_clamp_timeout_ms(timeout_ms);
    k93_apply_socket_options(fd, s->timeout_ms);

    mbedtls_entropy_init(&s->entropy);
    mbedtls_ctr_drbg_init(&s->ctr_drbg);
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_x509_crt_init(&s->srv_cert);
    mbedtls_pk_init(&s->srv_key);
    s->mbedtls_active = true;
    s->srv_creds_active = true;

    const char *pers = "k93kit_tls_srv";
    int mret = mbedtls_ctr_drbg_seed(&s->ctr_drbg, mbedtls_entropy_func, &s->entropy,
                                     (const unsigned char *)pers, strlen(pers));
    if (mret == 0) {
        /* Copy PEM with NUL terminator for Mbed TLS */
        uint8_t *cbuf = (uint8_t *)malloc(cert_pem_len + 1u);
        uint8_t *kbuf = (uint8_t *)malloc(key_pem_len + 1u);
        if (!cbuf || !kbuf) {
            free(cbuf);
            free(kbuf);
            k93_stream_close(s);
            return K93_STREAM_ERR_OOM;
        }
        memcpy(cbuf, cert_pem, cert_pem_len);
        cbuf[cert_pem_len] = '\0';
        memcpy(kbuf, key_pem, key_pem_len);
        kbuf[key_pem_len] = '\0';

        mret = mbedtls_x509_crt_parse(&s->srv_cert, cbuf, cert_pem_len + 1u);
        if (mret == 0) {
            mret = mbedtls_pk_parse_key(&s->srv_key, kbuf, key_pem_len + 1u, NULL, 0u,
                                        mbedtls_ctr_drbg_random, &s->ctr_drbg);
        }
        k93_tls_secure_zero(kbuf, key_pem_len);
        free(cbuf);
        free(kbuf);
    }

    if (mret == 0) {
        mret = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_SERVER,
                                           MBEDTLS_SSL_TRANSPORT_STREAM,
                                           MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (mret == 0) {
        mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->ctr_drbg);
        mret = mbedtls_ssl_conf_own_cert(&s->conf, &s->srv_cert, &s->srv_key);
    }
    if (mret == 0) {
        mret = mbedtls_ssl_setup(&s->ssl, &s->conf);
    }
    if (mret != 0) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    mbedtls_ssl_set_bio(&s->ssl, s, k93_tls_bio_send, k93_tls_bio_recv, NULL);
    while ((mret = mbedtls_ssl_handshake(&s->ssl)) != 0) {
        if (mret != MBEDTLS_ERR_SSL_WANT_READ && mret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            int out_rc = (mret == MBEDTLS_ERR_SSL_TIMEOUT)
                             ? K93_STREAM_ERR_TIMEOUT
                             : K93_STREAM_ERR_TLS_HANDSHAKE;
            k93_stream_close(s);
            return out_rc;
        }
    }

    s->handshake_done = true;
    s->owns_fd = take_ownership;
    const char *ver = mbedtls_ssl_get_version(&s->ssl);
    if (ver) snprintf(s->tls_version, sizeof(s->tls_version), "%s", ver);
    const char *cipher = mbedtls_ssl_get_ciphersuite(&s->ssl);
    if (cipher) snprintf(s->tls_cipher, sizeof(s->tls_cipher), "%s", cipher);
    *out_stream = s;
    return K93_STREAM_OK;
#else
    (void)fd;
    (void)take_ownership;
    (void)cert_pem;
    (void)cert_pem_len;
    (void)key_pem;
    (void)key_pem_len;
    (void)timeout_ms;
    if (out_stream) *out_stream = NULL;
    return K93_STREAM_ERR_UNSUPPORTED;
#endif
}

int k93_stream_set_timeout(K93TLSStream *stream, uint32_t timeout_ms) {
    if (!stream || stream->fd < 0) return K93_STREAM_ERR_INVALID_ARG;
    stream->timeout_ms = (timeout_ms == 0u) ? K93_TLS_DEFAULT_TIMEOUT_MS : timeout_ms;
    k93_apply_socket_options(stream->fd, stream->timeout_ms);
    return K93_STREAM_OK;
}

int k93_stream_wait_readable(K93TLSStream *stream, int timeout_ms) {
    if (!stream) return K93_STREAM_ERR_INVALID_ARG;
    if (stream->closed || stream->fd < 0) return K93_STREAM_ERR_CLOSED;

    /* CRITICAL: Check buffered Mbed TLS bytes BEFORE calling poll() so decrypted
     * or already-read TLS record bytes never stall waiting on kernel readability! */
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (stream->is_tls && stream->mbedtls_active && stream->handshake_done) {
        if (mbedtls_ssl_get_bytes_avail(&stream->ssl) > 0u ||
            mbedtls_ssl_check_pending(&stream->ssl) != 0) {
            return 1;
        }
    }
#endif

    uint64_t start_ms = (timeout_ms > 0) ? k93_tls_now_ms() : 0u;
    uint64_t deadline = (timeout_ms > 0) ? (start_ms + (uint64_t)timeout_ms) : 0u;

    for (;;) {
        int wait_ms = timeout_ms;
        if (timeout_ms > 0) {
            uint64_t now = k93_tls_now_ms();
            if (now < start_ms) {
                start_ms = now;
                deadline = now + (uint64_t)timeout_ms;
            }
            if (now >= deadline) return 0;
            uint64_t rem = deadline - now;
            wait_ms = (rem > (uint64_t)INT_MAX) ? INT_MAX : (int)rem;
        }

        struct pollfd pfd;
        pfd.fd = stream->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int pr = poll(&pfd, 1, wait_ms);
        if (pr == 0) {
            return 0;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                if (timeout_ms == 0) return 0;
                continue;
            }
            stream->last_errno = errno;
            k93_format_errno_str(errno, stream->last_error, sizeof(stream->last_error));
            return K93_STREAM_ERR_IO;
        }
        if ((pfd.revents & POLLNVAL) != 0) {
            stream->last_errno = EBADF;
            k93_set_err(stream, "Socket descriptor invalid (POLLNVAL)");
            return K93_STREAM_ERR_CLOSED;
        }
        if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            return 1;
        }
        if (timeout_ms == 0) {
            return 0;
        }
    }
}

ssize_t k93_stream_read(K93TLSStream *stream, void *buf, size_t len) {
    if (!stream || !buf || len == 0u) return K93_STREAM_ERR_INVALID_ARG;
    if (stream->closed || stream->fd < 0) return K93_STREAM_ERR_CLOSED;

    if (!stream->is_tls) {
        for (;;) {
            ssize_t n = recv(stream->fd, buf, len, 0);
            if (n >= 0) return n;
            if (errno == EINTR) continue;
            stream->last_errno = errno;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                k93_set_err(stream, "Socket read timeout");
                return K93_STREAM_ERR_TIMEOUT;
            }
            k93_format_errno_str(errno, stream->last_error, sizeof(stream->last_error));
            if (k93_has_telemetry_sink(stream->telemetry_cb)) {
                K93StreamTelemetryEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.stage = K93_STREAM_STAGE_IO_ERROR;
                ev.status = K93_STREAM_ERR_IO;
                ev.os_errno = stream->last_errno;
                ev.port = stream->remote_port;
                snprintf(ev.host, sizeof(ev.host), "%s", stream->remote_host);
                snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", stream->last_error);
                k93_emit_telemetry(stream->telemetry_cb, stream->telemetry_ctx, &ev);
            }
            return K93_STREAM_ERR_IO;
        }
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    size_t req_len = (len > 16384u) ? 16384u : len;
    for (;;) {
        int rc = mbedtls_ssl_read(&stream->ssl, (unsigned char *)buf, req_len);
        if (rc > 0) return (ssize_t)rc;
        if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
#if defined(MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        if (rc == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            k93_tls_save_session_to_cache(stream);
            continue;
        }
#endif
        stream->last_mbedtls_err = rc;
        if (rc == MBEDTLS_ERR_SSL_TIMEOUT) {
            k93_set_err(stream, "TLS read timeout");
            return K93_STREAM_ERR_TIMEOUT;
        }
        k93_format_mbedtls_err(rc, stream->last_error, sizeof(stream->last_error));
        if (k93_has_telemetry_sink(stream->telemetry_cb)) {
            K93StreamTelemetryEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.stage = K93_STREAM_STAGE_IO_ERROR;
            ev.status = K93_STREAM_ERR_IO;
            ev.os_errno = stream->last_errno;
            ev.mbedtls_err = rc;
            ev.port = stream->remote_port;
            ev.is_tls = true;
            snprintf(ev.host, sizeof(ev.host), "%s", stream->remote_host);
            snprintf(ev.tls_version, sizeof(ev.tls_version), "%s", stream->tls_version);
            snprintf(ev.tls_cipher, sizeof(ev.tls_cipher), "%s", stream->tls_cipher);
            snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", stream->last_error);
            k93_emit_telemetry(stream->telemetry_cb, stream->telemetry_ctx, &ev);
        }
        return K93_STREAM_ERR_IO;
    }
#else
    return K93_STREAM_ERR_UNSUPPORTED;
#endif
}

ssize_t k93_stream_write(K93TLSStream *stream, const void *buf, size_t len) {
    if (!stream || (!buf && len > 0u)) return K93_STREAM_ERR_INVALID_ARG;
    if (len == 0u) return 0;
    if (stream->closed || stream->fd < 0) return K93_STREAM_ERR_CLOSED;

    if (!stream->is_tls) {
        for (;;) {
            ssize_t n = k93_posix_send(stream->fd, buf, len);
            if (n >= 0) return n;
            if (errno == EINTR) continue;
            stream->last_errno = errno;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                k93_set_err(stream, "Socket write timeout");
                return K93_STREAM_ERR_TIMEOUT;
            }
            k93_format_errno_str(errno, stream->last_error, sizeof(stream->last_error));
            if (k93_has_telemetry_sink(stream->telemetry_cb)) {
                K93StreamTelemetryEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.stage = K93_STREAM_STAGE_IO_ERROR;
                ev.status = K93_STREAM_ERR_IO;
                ev.os_errno = stream->last_errno;
                ev.port = stream->remote_port;
                snprintf(ev.host, sizeof(ev.host), "%s", stream->remote_host);
                snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", stream->last_error);
                k93_emit_telemetry(stream->telemetry_cb, stream->telemetry_ctx, &ev);
            }
            return K93_STREAM_ERR_IO;
        }
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    size_t req_len = (len > 16384u) ? 16384u : len;
    for (;;) {
        int rc = mbedtls_ssl_write(&stream->ssl, (const unsigned char *)buf, req_len);
        if (rc > 0) return (ssize_t)rc;
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        stream->last_mbedtls_err = rc;
        if (rc == MBEDTLS_ERR_SSL_TIMEOUT) {
            k93_set_err(stream, "TLS write timeout");
            return K93_STREAM_ERR_TIMEOUT;
        }
        k93_format_mbedtls_err(rc, stream->last_error, sizeof(stream->last_error));
        if (k93_has_telemetry_sink(stream->telemetry_cb)) {
            K93StreamTelemetryEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.stage = K93_STREAM_STAGE_IO_ERROR;
            ev.status = K93_STREAM_ERR_IO;
            ev.os_errno = stream->last_errno;
            ev.mbedtls_err = rc;
            ev.port = stream->remote_port;
            ev.is_tls = true;
            snprintf(ev.host, sizeof(ev.host), "%s", stream->remote_host);
            snprintf(ev.tls_version, sizeof(ev.tls_version), "%s", stream->tls_version);
            snprintf(ev.tls_cipher, sizeof(ev.tls_cipher), "%s", stream->tls_cipher);
            snprintf(ev.error_detail, sizeof(ev.error_detail), "%s", stream->last_error);
            k93_emit_telemetry(stream->telemetry_cb, stream->telemetry_ctx, &ev);
        }
        return K93_STREAM_ERR_IO;
    }
#else
    return K93_STREAM_ERR_UNSUPPORTED;
#endif
}

int k93_stream_write_all(K93TLSStream *stream, const void *buf, size_t len) {
    if (!stream || (!buf && len > 0u)) return K93_STREAM_ERR_INVALID_ARG;
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t rem = len;
    while (rem > 0u) {
        ssize_t w = k93_stream_write(stream, ptr, rem);
        if (w <= 0) {
            return (w < 0) ? (int)w : K93_STREAM_ERR_IO;
        }
        ptr += (size_t)w;
        rem -= (size_t)w;
    }
    return K93_STREAM_OK;
}

void k93_stream_close(K93TLSStream *stream) {
    if (!stream) return;

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (stream->mbedtls_active) {
        if (stream->handshake_done && !stream->closed && stream->fd >= 0) {
            /* Never block for the full 20s socket timeout while closing dead/evicted connections */
            struct pollfd pfd;
            pfd.fd = stream->fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            if (poll(&pfd, 1, 0) > 0 &&
                (pfd.revents & POLLOUT) != 0 &&
                (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0) {
                struct timeval short_tv;
                short_tv.tv_sec = 0;
                short_tv.tv_usec = 150000;
                (void)setsockopt(stream->fd, SOL_SOCKET, SO_SNDTIMEO, &short_tv, sizeof(short_tv));
                (void)mbedtls_ssl_close_notify(&stream->ssl);
            }
        }
        mbedtls_ssl_free(&stream->ssl);
        mbedtls_ssl_config_free(&stream->conf);
        mbedtls_ctr_drbg_free(&stream->ctr_drbg);
        mbedtls_entropy_free(&stream->entropy);
#if defined(MBEDTLS_SSL_SRV_C)
        if (stream->srv_creds_active) {
            mbedtls_x509_crt_free(&stream->srv_cert);
            mbedtls_pk_free(&stream->srv_key);
        }
#endif
        stream->mbedtls_active = false;
    }
    if (stream->owned_ca) {
        k93_tls_ca_free(stream->owned_ca);
        stream->owned_ca = NULL;
    }
#endif

    if (stream->peer_pk_der) {
        free(stream->peer_pk_der);
        stream->peer_pk_der = NULL;
        stream->peer_pk_der_len = 0u;
    }

    if (stream->fd >= 0 && stream->owns_fd) {
        close(stream->fd);
    }
    stream->fd = -1;
    stream->closed = true;
    free(stream);
}

/* ---------------- Inspection Helpers ---------------- */

int k93_stream_get_fd(const K93TLSStream *stream) {
    return stream ? stream->fd : -1;
}

bool k93_stream_is_tls(const K93TLSStream *stream) {
    return stream ? stream->is_tls : false;
}

bool k93_stream_has_pending(const K93TLSStream *stream) {
    if (!stream || stream->closed || !stream->is_tls) return false;
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (stream->mbedtls_active && stream->handshake_done) {
        return (mbedtls_ssl_get_bytes_avail(&stream->ssl) > 0u ||
                mbedtls_ssl_check_pending(&stream->ssl) != 0);
    }
#endif
    return false;
}

const char *k93_stream_get_tls_version(const K93TLSStream *stream) {
    return (stream && stream->tls_version[0]) ? stream->tls_version : "";
}

const char *k93_stream_get_tls_cipher(const K93TLSStream *stream) {
    return (stream && stream->tls_cipher[0]) ? stream->tls_cipher : "";
}

const char *k93_stream_get_alpn(const K93TLSStream *stream) {
    return (stream && stream->alpn_negotiated[0]) ? stream->alpn_negotiated : "";
}

bool k93_stream_was_session_resumed(const K93TLSStream *stream) {
    return stream ? stream->metrics.session_resumed : false;
}

bool k93_stream_get_peer_sha256(const K93TLSStream *stream, uint8_t out_sha256[32]) {
    if (!stream || !stream->has_peer_sha256 || !out_sha256) return false;
    memcpy(out_sha256, stream->peer_sha256, 32u);
    return true;
}

int k93_stream_get_peer_pk_der(const K93TLSStream *stream,
                               uint8_t *out_buf,
                               size_t out_cap,
                               size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!stream || !stream->peer_pk_der || stream->peer_pk_der_len == 0u) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    if (out_len) *out_len = stream->peer_pk_der_len;
    if (!out_buf || out_cap < stream->peer_pk_der_len) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    memcpy(out_buf, stream->peer_pk_der, stream->peer_pk_der_len);
    return K93_STREAM_OK;
}

bool k93_stream_get_metrics(const K93TLSStream *stream, K93StreamMetrics *out_metrics) {
    if (!stream || !out_metrics) return false;
    *out_metrics = stream->metrics;
    return true;
}

int k93_stream_last_mbedtls_error(const K93TLSStream *stream) {
    return stream ? stream->last_mbedtls_err : 0;
}

int k93_stream_last_errno(const K93TLSStream *stream) {
    return stream ? stream->last_errno : 0;
}

const char *k93_stream_last_error(const K93TLSStream *stream) {
    return (stream && stream->last_error[0]) ? stream->last_error : "";
}

/* ---------------- TLS Session Ticket / Resumption Cache (Pure C99) ---------------- */

static void k93_session_entry_wipe(K93TLSSessionEntry *e) {
    if (!e) return;
    if (e->blob) {
        k93_tls_secure_zero(e->blob, e->blob_len);
        free(e->blob);
        e->blob = NULL;
    }
    e->blob_len = 0u;
    e->key[0] = '\0';
    e->created_ms = 0u;
    e->expires_ms = 0u;
    e->access_seq = 0u;
    e->in_use = false;
}

static size_t k93_session_cache_prune_locked(K93TLSSessionCache *cache, uint64_t now_ms) {
    size_t pruned = 0u;
    for (size_t i = 0u; i < cache->max_entries; i++) {
        K93TLSSessionEntry *e = &cache->entries[i];
        if (!e->in_use) continue;
        if (now_ms + 1000u < e->created_ms) {
            /* Wall clock jumped backwards: clamp expiry relative to current time */
            e->created_ms = now_ms;
            e->expires_ms = now_ms + (uint64_t)cache->ttl_ms;
        }
        if (now_ms >= e->expires_ms) {
            k93_session_entry_wipe(e);
            if (cache->entry_count > 0u) cache->entry_count--;
            cache->expirations++;
            pruned++;
        }
    }
    return pruned;
}

K93TLSSessionCache *k93_tls_session_cache_create(size_t max_entries, uint32_t ttl_sec) {
    size_t eff_max = (max_entries == 0u) ? K93_TLS_SESSION_CACHE_DEFAULT_MAX_ENTRIES : max_entries;
    if (eff_max > K93_TLS_SESSION_CACHE_HARD_MAX) eff_max = K93_TLS_SESSION_CACHE_HARD_MAX;

    uint32_t eff_sec = (ttl_sec == 0u) ? K93_TLS_SESSION_CACHE_DEFAULT_TTL_SEC : ttl_sec;
    uint64_t ttl_ms64 = (uint64_t)eff_sec * 1000u;
    if (ttl_ms64 > (uint64_t)UINT32_MAX) ttl_ms64 = (uint64_t)UINT32_MAX;

    K93TLSSessionCache *cache = (K93TLSSessionCache *)calloc(1u, sizeof(K93TLSSessionCache));
    if (!cache) return NULL;
    cache->entries = (K93TLSSessionEntry *)calloc(eff_max, sizeof(K93TLSSessionEntry));
    if (!cache->entries) {
        free(cache);
        return NULL;
    }
    if (pthread_mutex_init(&cache->mu, NULL) != 0) {
        free(cache->entries);
        free(cache);
        return NULL;
    }
    cache->max_entries = eff_max;
    cache->ttl_ms = (uint32_t)ttl_ms64;
    return cache;
}

void k93_tls_session_cache_set_ttl_ms(K93TLSSessionCache *cache, uint32_t ttl_ms) {
    if (!cache) return;
    uint32_t eff = (ttl_ms == 0u) ? (K93_TLS_SESSION_CACHE_DEFAULT_TTL_SEC * 1000u) : ttl_ms;
    pthread_mutex_lock(&cache->mu);
    cache->ttl_ms = eff;
    uint64_t now_ms = k93_tls_now_ms();
    for (size_t i = 0u; i < cache->max_entries; i++) {
        K93TLSSessionEntry *e = &cache->entries[i];
        if (!e->in_use) continue;
        uint64_t cap_exp = e->created_ms + (uint64_t)eff;
        if (e->expires_ms > cap_exp) {
            e->expires_ms = cap_exp;
        }
    }
    (void)k93_session_cache_prune_locked(cache, now_ms);
    pthread_mutex_unlock(&cache->mu);
}

void k93_tls_session_cache_clear(K93TLSSessionCache *cache) {
    if (!cache) return;
    pthread_mutex_lock(&cache->mu);
    for (size_t i = 0u; i < cache->max_entries; i++) {
        if (cache->entries[i].in_use) {
            k93_session_entry_wipe(&cache->entries[i]);
        }
    }
    cache->entry_count = 0u;
    pthread_mutex_unlock(&cache->mu);
}

void k93_tls_session_cache_free(K93TLSSessionCache *cache) {
    if (!cache) return;
    k93_tls_session_cache_clear(cache);
    pthread_mutex_destroy(&cache->mu);
    free(cache->entries);
    free(cache);
}

size_t k93_tls_session_cache_prune_expired(K93TLSSessionCache *cache) {
    if (!cache) return 0u;
    pthread_mutex_lock(&cache->mu);
    size_t pruned = k93_session_cache_prune_locked(cache, k93_tls_now_ms());
    pthread_mutex_unlock(&cache->mu);
    return pruned;
}

void k93_tls_session_cache_stats(K93TLSSessionCache *cache, K93TLSSessionCacheStats *out_stats) {
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!cache) return;
    pthread_mutex_lock(&cache->mu);
    out_stats->entry_count = cache->entry_count;
    out_stats->max_entries = cache->max_entries;
    out_stats->ttl_ms = cache->ttl_ms;
    out_stats->hits = cache->hits;
    out_stats->misses = cache->misses;
    out_stats->stores = cache->stores;
    out_stats->evictions = cache->evictions;
    out_stats->expirations = cache->expirations;
    pthread_mutex_unlock(&cache->mu);
}

int k93_tls_session_make_key(const char *host,
                             uint16_t port,
                             const char *sni,
                             bool allow_self_signed,
                             const char *auth_tag,
                             char *out_key,
                             size_t out_cap) {
    if (!host || host[0] == '\0' || !out_key || out_cap < 16u) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    const char *eff_sni = (sni && sni[0] != '\0') ? sni : host;
    const char *eff_tag = (auth_tag && auth_tag[0] != '\0') ? auth_tag : "default";

    char hlow[128];
    char slow[128];
    size_t hlen = strlen(host);
    size_t slen = strlen(eff_sni);
    if (hlen >= sizeof(hlow) || slen >= sizeof(slow)) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    for (size_t i = 0u; i < hlen; i++) hlow[i] = k93_tls_ascii_lower(host[i]);
    hlow[hlen] = '\0';
    for (size_t i = 0u; i < slen; i++) slow[i] = k93_tls_ascii_lower(eff_sni[i]);
    slow[slen] = '\0';

    int n = snprintf(out_key, out_cap, "%s:%u|%s|%u|%s",
                     hlow,
                     (unsigned int)port,
                     slow,
                     allow_self_signed ? 1u : 0u,
                     eff_tag);
    if (n < 0 || (size_t)n >= out_cap) {
        out_key[0] = '\0';
        return K93_STREAM_ERR_INVALID_ARG;
    }
    return K93_STREAM_OK;
}

int k93_tls_session_cache_put(K93TLSSessionCache *cache,
                              const char *key,
                              const uint8_t *blob,
                              size_t blob_len,
                              uint32_t ttl_override_ms) {
    if (!cache || !key || key[0] == '\0' || !blob ||
        blob_len == 0u || blob_len > K93_TLS_SESSION_MAX_BLOB_BYTES) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    if (strlen(key) >= K93_TLS_SESSION_KEY_CAP) {
        return K93_STREAM_ERR_INVALID_ARG;
    }

    uint8_t *copy = (uint8_t *)malloc(blob_len);
    if (!copy) return K93_STREAM_ERR_OOM;
    memcpy(copy, blob, blob_len);

    pthread_mutex_lock(&cache->mu);
    uint64_t now_ms = k93_tls_now_ms();
    (void)k93_session_cache_prune_locked(cache, now_ms);

    uint32_t eff_ttl = cache->ttl_ms;
    if (ttl_override_ms > 0u && ttl_override_ms < eff_ttl) {
        eff_ttl = ttl_override_ms;
    }

    ssize_t match_idx = -1;
    ssize_t free_idx = -1;
    ssize_t lru_idx = -1;
    uint64_t lru_seq = UINT64_MAX;

    for (size_t i = 0u; i < cache->max_entries; i++) {
        K93TLSSessionEntry *e = &cache->entries[i];
        if (e->in_use) {
            if (strcmp(e->key, key) == 0) {
                match_idx = (ssize_t)i;
                break;
            }
            if (e->access_seq < lru_seq) {
                lru_seq = e->access_seq;
                lru_idx = (ssize_t)i;
            }
        } else if (free_idx < 0) {
            free_idx = (ssize_t)i;
        }
    }

    ssize_t slot = match_idx;
    if (slot >= 0) {
        k93_session_entry_wipe(&cache->entries[slot]);
        if (cache->entry_count > 0u) cache->entry_count--;
    } else if (free_idx >= 0) {
        slot = free_idx;
    } else if (lru_idx >= 0) {
        slot = lru_idx;
        k93_session_entry_wipe(&cache->entries[slot]);
        if (cache->entry_count > 0u) cache->entry_count--;
        cache->evictions++;
    } else {
        pthread_mutex_unlock(&cache->mu);
        k93_tls_secure_zero(copy, blob_len);
        free(copy);
        return K93_STREAM_ERR_OOM;
    }

    K93TLSSessionEntry *dst = &cache->entries[slot];
    dst->in_use = true;
    snprintf(dst->key, sizeof(dst->key), "%s", key);
    dst->blob = copy;
    dst->blob_len = blob_len;
    dst->created_ms = now_ms;
    dst->expires_ms = now_ms + (uint64_t)eff_ttl;
    dst->access_seq = ++cache->seq;
    cache->entry_count++;
    cache->stores++;

    pthread_mutex_unlock(&cache->mu);
    return K93_STREAM_OK;
}

int k93_tls_session_cache_get(K93TLSSessionCache *cache,
                              const char *key,
                              uint8_t *out_blob,
                              size_t out_cap,
                              size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!cache || !key || key[0] == '\0') {
        return K93_STREAM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&cache->mu);
    uint64_t now_ms = k93_tls_now_ms();
    (void)k93_session_cache_prune_locked(cache, now_ms);

    for (size_t i = 0u; i < cache->max_entries; i++) {
        K93TLSSessionEntry *e = &cache->entries[i];
        if (!e->in_use) continue;
        if (strcmp(e->key, key) == 0) {
            if (out_len) *out_len = e->blob_len;
            if (!out_blob || out_cap < e->blob_len) {
                pthread_mutex_unlock(&cache->mu);
                return K93_STREAM_ERR_INVALID_ARG;
            }
            memcpy(out_blob, e->blob, e->blob_len);
            e->access_seq = ++cache->seq;
            cache->hits++;
            pthread_mutex_unlock(&cache->mu);
            return K93_STREAM_OK;
        }
    }

    cache->misses++;
    pthread_mutex_unlock(&cache->mu);
    return 1; /* Cache miss */
}

bool k93_tls_session_cache_remove(K93TLSSessionCache *cache, const char *key) {
    if (!cache || !key || key[0] == '\0') return false;
    bool removed = false;
    pthread_mutex_lock(&cache->mu);
    for (size_t i = 0u; i < cache->max_entries; i++) {
        K93TLSSessionEntry *e = &cache->entries[i];
        if (e->in_use && strcmp(e->key, key) == 0) {
            k93_session_entry_wipe(e);
            if (cache->entry_count > 0u) cache->entry_count--;
            removed = true;
            break;
        }
    }
    pthread_mutex_unlock(&cache->mu);
    return removed;
}

/* ---------------- Bounded HTTP/1.1 Keep-Alive Stream Pool (Pure C99) ---------------- */

bool k93_stream_is_idle_healthy(const K93TLSStream *stream) {
    if (!stream || stream->closed || stream->fd < 0) return false;
    if (k93_stream_has_pending(stream)) return false;

    struct pollfd pfd;
    pfd.fd = stream->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int pr = poll(&pfd, 1, 0);
    if (pr < 0) {
        return (errno == EINTR);
    }
    if (pr == 0) {
        return true; /* No pending EOF/error/data: clean idle socket */
    }
    if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        return false;
    }
    if ((pfd.revents & POLLIN) != 0) {
        uint8_t peek = 0u;
        ssize_t n = recv(stream->fd, &peek, 1u, MSG_PEEK | MSG_DONTWAIT);
        if (n == 0) {
            return false; /* Peer sent TCP FIN */
        }
        if (n < 0) {
            return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        }
        /* For plain TCP, unexpected bytes on an idle HTTP/1.1 socket mean desync -> evict.
         * For TLS, server may push post-handshake NewSessionTicket records asynchronously,
         * so allow through and let caller handle EOF/close_notify retry cleanly. */
        return stream->is_tls;
    }
    return true;
}

static size_t k93_pool_detach_expired_locked(K93StreamPool *pool,
                                             uint64_t now_ms,
                                             bool also_check_health,
                                             K93TLSStream **to_close,
                                             size_t to_close_cap) {
    size_t n = 0u;
    for (size_t i = 0u; i < K93_STREAM_POOL_HARD_MAX; i++) {
        K93StreamPoolEntry *e = &pool->entries[i];
        if (!e->in_use) continue;
        if (now_ms < e->last_used_ms) {
            e->last_used_ms = now_ms;
        }
        bool expired = (k93_elapsed_ms(e->last_used_ms, now_ms) >= pool->idle_ttl_ms);
        bool dead = (!expired && also_check_health && !k93_stream_is_idle_healthy(e->stream));
        if (expired || dead) {
            if (n < to_close_cap) {
                to_close[n++] = e->stream;
            }
            e->stream = NULL;
            e->key[0] = '\0';
            e->in_use = false;
            if (pool->idle_count > 0u) pool->idle_count--;
            if (expired) {
                pool->expirations++;
            } else {
                pool->stale_evictions++;
            }
        }
    }
    return n;
}

static void k93_pool_close_list(K93TLSStream **list, size_t count) {
    for (size_t i = 0u; i < count; i++) {
        k93_stream_close(list[i]);
    }
}

K93StreamPool *k93_stream_pool_create(size_t max_idle, uint32_t idle_ttl_ms) {
    size_t eff_max = (max_idle == 0u) ? K93_STREAM_POOL_DEFAULT_MAX_IDLE : max_idle;
    if (eff_max > K93_STREAM_POOL_HARD_MAX) eff_max = K93_STREAM_POOL_HARD_MAX;
    uint32_t eff_ttl = (idle_ttl_ms == 0u) ? K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS : idle_ttl_ms;

    K93StreamPool *pool = (K93StreamPool *)calloc(1u, sizeof(K93StreamPool));
    if (!pool) return NULL;
    if (pthread_mutex_init(&pool->mu, NULL) != 0) {
        free(pool);
        return NULL;
    }
    pool->max_idle = eff_max;
    pool->idle_ttl_ms = eff_ttl;
    return pool;
}

void k93_stream_pool_free(K93StreamPool *pool) {
    if (!pool) return;
    (void)k93_stream_pool_drain(pool);
    pthread_mutex_destroy(&pool->mu);
    free(pool);
}

int k93_stream_pool_make_key(const char *host,
                             uint16_t port,
                             bool use_tls,
                             bool allow_self_signed,
                             const char *auth_tag,
                             char *out_key,
                             size_t out_cap) {
    if (!host || host[0] == '\0' || port == 0u || !out_key || out_cap < 16u) {
        return K93_STREAM_ERR_INVALID_ARG;
    }
    const char *eff_tag = (auth_tag && auth_tag[0] != '\0') ? auth_tag : "default";
    char hlow[128];
    size_t hlen = strlen(host);
    if (hlen >= sizeof(hlow)) return K93_STREAM_ERR_INVALID_ARG;
    for (size_t i = 0u; i < hlen; i++) hlow[i] = k93_tls_ascii_lower(host[i]);
    hlow[hlen] = '\0';

    int n = snprintf(out_key, out_cap, "%u|%s:%u|%u|%s",
                     use_tls ? 1u : 0u,
                     hlow,
                     (unsigned int)port,
                     allow_self_signed ? 1u : 0u,
                     eff_tag);
    if (n < 0 || (size_t)n >= out_cap) {
        out_key[0] = '\0';
        return K93_STREAM_ERR_INVALID_ARG;
    }
    return K93_STREAM_OK;
}

K93TLSStream *k93_stream_pool_acquire(K93StreamPool *pool, const char *key) {
    if (!pool || !key || key[0] == '\0') return NULL;

    for (;;) {
        K93TLSStream *to_close[K93_STREAM_POOL_HARD_MAX];
        size_t n_close = 0u;
        K93TLSStream *candidate = NULL;

        pthread_mutex_lock(&pool->mu);
        uint64_t now_ms = k93_tls_now_ms();
        n_close = k93_pool_detach_expired_locked(pool, now_ms, false, to_close, K93_STREAM_POOL_HARD_MAX);

        /* Checkout MRU matching socket (warmest, least likely closed by server) */
        ssize_t best_idx = -1;
        uint64_t best_seq = 0u;
        for (size_t i = 0u; i < K93_STREAM_POOL_HARD_MAX; i++) {
            K93StreamPoolEntry *e = &pool->entries[i];
            if (e->in_use && strcmp(e->key, key) == 0 && e->access_seq >= best_seq) {
                best_seq = e->access_seq;
                best_idx = (ssize_t)i;
            }
        }

        if (best_idx >= 0) {
            candidate = pool->entries[best_idx].stream;
            pool->entries[best_idx].stream = NULL;
            pool->entries[best_idx].key[0] = '\0';
            pool->entries[best_idx].in_use = false;
            if (pool->idle_count > 0u) pool->idle_count--;
        } else {
            pool->misses++;
        }
        pthread_mutex_unlock(&pool->mu);

        k93_pool_close_list(to_close, n_close);

        if (!candidate) {
            return NULL;
        }
        if (k93_stream_is_idle_healthy(candidate)) {
            pthread_mutex_lock(&pool->mu);
            pool->hits++;
            pthread_mutex_unlock(&pool->mu);
            return candidate;
        }
        /* Stale/closed socket found on checkout -> evict and try next matching socket */
        k93_stream_close(candidate);
        pthread_mutex_lock(&pool->mu);
        pool->stale_evictions++;
        pthread_mutex_unlock(&pool->mu);
    }
}

bool k93_stream_pool_release(K93StreamPool *pool, const char *key, K93TLSStream *stream) {
    if (!stream) return false;
    if (!pool || !key || key[0] == '\0' || strlen(key) >= K93_STREAM_POOL_KEY_CAP ||
        !k93_stream_is_idle_healthy(stream)) {
        k93_stream_close(stream);
        return false;
    }

    /* Detach any request-scoped telemetry context before parking stream in pool */
    stream->telemetry_cb = NULL;
    stream->telemetry_ctx = NULL;

    K93TLSStream *to_close[K93_STREAM_POOL_HARD_MAX];
    size_t n_close = 0u;
    bool stored = false;

    pthread_mutex_lock(&pool->mu);
    uint64_t now_ms = k93_tls_now_ms();
    n_close = k93_pool_detach_expired_locked(pool, now_ms, false, to_close, K93_STREAM_POOL_HARD_MAX);

    if (pool->max_idle > 0u) {
        /* Evict LRU sockets until space is available */
        while (pool->idle_count >= pool->max_idle) {
            ssize_t lru_idx = -1;
            uint64_t lru_seq = UINT64_MAX;
            for (size_t i = 0u; i < K93_STREAM_POOL_HARD_MAX; i++) {
                if (pool->entries[i].in_use && pool->entries[i].access_seq < lru_seq) {
                    lru_seq = pool->entries[i].access_seq;
                    lru_idx = (ssize_t)i;
                }
            }
            if (lru_idx < 0) break;
            if (n_close < K93_STREAM_POOL_HARD_MAX) {
                to_close[n_close++] = pool->entries[lru_idx].stream;
            }
            pool->entries[lru_idx].stream = NULL;
            pool->entries[lru_idx].key[0] = '\0';
            pool->entries[lru_idx].in_use = false;
            pool->idle_count--;
            pool->evictions++;
        }

        for (size_t i = 0u; i < K93_STREAM_POOL_HARD_MAX; i++) {
            if (!pool->entries[i].in_use) {
                pool->entries[i].in_use = true;
                snprintf(pool->entries[i].key, sizeof(pool->entries[i].key), "%s", key);
                pool->entries[i].stream = stream;
                pool->entries[i].last_used_ms = now_ms;
                pool->entries[i].access_seq = ++pool->seq;
                pool->idle_count++;
                pool->releases++;
                stored = true;
                break;
            }
        }
    }
    pthread_mutex_unlock(&pool->mu);

    k93_pool_close_list(to_close, n_close);
    if (!stored) {
        k93_stream_close(stream);
    }
    return stored;
}

size_t k93_stream_pool_drain(K93StreamPool *pool) {
    if (!pool) return 0u;
    K93TLSStream *to_close[K93_STREAM_POOL_HARD_MAX];
    size_t n_close = 0u;

    pthread_mutex_lock(&pool->mu);
    for (size_t i = 0u; i < K93_STREAM_POOL_HARD_MAX; i++) {
        if (pool->entries[i].in_use) {
            if (n_close < K93_STREAM_POOL_HARD_MAX) {
                to_close[n_close++] = pool->entries[i].stream;
            }
            pool->entries[i].stream = NULL;
            pool->entries[i].key[0] = '\0';
            pool->entries[i].in_use = false;
        }
    }
    pool->idle_count = 0u;
    pthread_mutex_unlock(&pool->mu);

    k93_pool_close_list(to_close, n_close);
    return n_close;
}

size_t k93_stream_pool_prune_expired(K93StreamPool *pool) {
    if (!pool) return 0u;
    K93TLSStream *to_close[K93_STREAM_POOL_HARD_MAX];
    size_t n_close = 0u;

    pthread_mutex_lock(&pool->mu);
    n_close = k93_pool_detach_expired_locked(pool, k93_tls_now_ms(), true, to_close, K93_STREAM_POOL_HARD_MAX);
    pthread_mutex_unlock(&pool->mu);

    k93_pool_close_list(to_close, n_close);
    return n_close;
}

void k93_stream_pool_set_limits(K93StreamPool *pool, size_t max_idle, uint32_t idle_ttl_ms) {
    if (!pool) return;
    if (max_idle > K93_STREAM_POOL_HARD_MAX) max_idle = K93_STREAM_POOL_HARD_MAX;
    uint32_t eff_ttl = (idle_ttl_ms == 0u) ? K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS : idle_ttl_ms;

    K93TLSStream *to_close[K93_STREAM_POOL_HARD_MAX];
    size_t n_close = 0u;

    pthread_mutex_lock(&pool->mu);
    pool->max_idle = max_idle;
    pool->idle_ttl_ms = eff_ttl;
    n_close = k93_pool_detach_expired_locked(pool, k93_tls_now_ms(), false, to_close, K93_STREAM_POOL_HARD_MAX);

    while (pool->idle_count > pool->max_idle) {
        ssize_t lru_idx = -1;
        uint64_t lru_seq = UINT64_MAX;
        for (size_t i = 0u; i < K93_STREAM_POOL_HARD_MAX; i++) {
            if (pool->entries[i].in_use && pool->entries[i].access_seq < lru_seq) {
                lru_seq = pool->entries[i].access_seq;
                lru_idx = (ssize_t)i;
            }
        }
        if (lru_idx < 0) break;
        if (n_close < K93_STREAM_POOL_HARD_MAX) {
            to_close[n_close++] = pool->entries[lru_idx].stream;
        }
        pool->entries[lru_idx].stream = NULL;
        pool->entries[lru_idx].key[0] = '\0';
        pool->entries[lru_idx].in_use = false;
        pool->idle_count--;
        pool->evictions++;
    }
    pthread_mutex_unlock(&pool->mu);

    k93_pool_close_list(to_close, n_close);
}

void k93_stream_pool_stats(K93StreamPool *pool, K93StreamPoolStats *out_stats) {
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!pool) return;
    pthread_mutex_lock(&pool->mu);
    out_stats->idle_count = pool->idle_count;
    out_stats->max_idle = pool->max_idle;
    out_stats->idle_ttl_ms = pool->idle_ttl_ms;
    out_stats->hits = pool->hits;
    out_stats->misses = pool->misses;
    out_stats->releases = pool->releases;
    out_stats->evictions = pool->evictions;
    out_stats->expirations = pool->expirations;
    out_stats->stale_evictions = pool->stale_evictions;
    pthread_mutex_unlock(&pool->mu);
}
