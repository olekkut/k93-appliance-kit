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

#define K93_TLS_DEFAULT_TIMEOUT_MS 20000u
#define K93_TLS_MAX_ALPN_PROTOS    8u
#define K93_TLS_MAX_ALPN_LEN       32u

struct K93TLSCAContext {
    size_t loaded_count;
    size_t skipped_count;
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_x509_crt crt;
    bool initialized;
#endif
};

struct K93TLSStream {
    int fd;
    bool owns_fd;
    bool is_tls;
    bool closed;
    uint32_t timeout_ms;
    bool has_peer_sha256;
    uint8_t peer_sha256[32];
    char tls_version[32];
    char alpn_negotiated[K93_TLS_MAX_ALPN_LEN];
    char last_error[160];

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    K93TLSCAContext *owned_ca;
    bool mbedtls_active;
    bool handshake_done;
    char alpn_storage[K93_TLS_MAX_ALPN_PROTOS][K93_TLS_MAX_ALPN_LEN];
    const char *alpn_ptrs[K93_TLS_MAX_ALPN_PROTOS + 1u];
#if defined(MBEDTLS_SSL_SRV_C)
    mbedtls_x509_crt srv_cert;
    mbedtls_pk_context srv_key;
    bool srv_creds_active;
#endif
#endif
};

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

static void k93_set_err(K93TLSStream *s, const char *msg) {
    if (!s || !msg) return;
    snprintf(s->last_error, sizeof(s->last_error), "%s", msg);
}

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS && defined(MBEDTLS_SSL_SRV_C)
static void k93_tls_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) {
        *p++ = 0u;
    }
}
#endif

static uint64_t k93_tls_now_ms(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return 0u;
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)(tv.tv_usec / 1000);
}

static uint32_t k93_clamp_timeout_ms(uint32_t timeout_ms) {
    if (timeout_ms == 0u) return K93_TLS_DEFAULT_TIMEOUT_MS;
    if (timeout_ms > 600000u) return 600000u;
    return timeout_ms;
}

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
                                   int *out_fd) {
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

    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, port_str, &hints, &res);
    if (gai != 0 || !res) {
        return K93_STREAM_ERR_RESOLVE;
    }

    uint32_t eff_ms = k93_clamp_timeout_ms(timeout_ms);
    uint64_t deadline = k93_tls_now_ms() + (uint64_t)eff_ms;
    int last_err = K93_STREAM_ERR_CONNECT;

    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        uint64_t now = k93_tls_now_ms();
        if (now >= deadline) {
            last_err = K93_STREAM_ERR_TIMEOUT;
            break;
        }
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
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
            *out_fd = fd;
            return K93_STREAM_OK;
        }

        if (errno == EINPROGRESS) {
            for (;;) {
                now = k93_tls_now_ms();
                if (now >= deadline) {
                    last_err = K93_STREAM_ERR_TIMEOUT;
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
                    break;
                }
                if (pr == 0) {
                    last_err = K93_STREAM_ERR_TIMEOUT;
                    break;
                }
                int so_err = 0;
                socklen_t so_len = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) == 0 && so_err == 0) {
                    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl);
                    k93_apply_socket_options(fd, eff_ms);
                    freeaddrinfo(res);
                    *out_fd = fd;
                    return K93_STREAM_OK;
                }
                break;
            }
        }

        close(fd);
    }

    freeaddrinfo(res);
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

/* ---------------- Mbed TLS Custom BIO ---------------- */

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
static int k93_tls_bio_send(void *ctx, const unsigned char *buf, size_t len) {
    K93TLSStream *s = (K93TLSStream *)ctx;
    if (!s || s->fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    if (len > (size_t)INT_MAX) len = (size_t)INT_MAX;

    for (;;) {
        ssize_t n = k93_posix_send(s->fd, buf, len);
        if (n >= 0) return (int)n;
        if (errno == EINTR) continue;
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
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_TIMEOUT;
        return MBEDTLS_ERR_SSL_CONN_EOF;
    }
}
#endif

/* ---------------- Connect & Attach ---------------- */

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

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)
    if (local_cfg.use_tls) {
        return K93_STREAM_ERR_UNSUPPORTED;
    }
#endif

    int fd = -1;
    int rc = k93_tcp_connect_timeout(host, port, local_cfg.timeout_ms, &fd);
    if (rc != K93_STREAM_OK) {
        return rc;
    }

    K93TLSStream *s = (K93TLSStream *)calloc(1u, sizeof(K93TLSStream));
    if (!s) {
        close(fd);
        return K93_STREAM_ERR_OOM;
    }
    s->fd = fd;
    s->owns_fd = true;
    s->is_tls = local_cfg.use_tls;
    s->timeout_ms = local_cfg.timeout_ms;

    if (!local_cfg.use_tls) {
        snprintf(s->tls_version, sizeof(s->tls_version), "plain-tcp");
        *out_stream = s;
        return K93_STREAM_OK;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (!k93_ensure_psa()) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    mbedtls_entropy_init(&s->entropy);
    mbedtls_ctr_drbg_init(&s->ctr_drbg);
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    s->mbedtls_active = true;

    const char *pers = "k93kit_tls_stream";
    int mret = mbedtls_ctr_drbg_seed(&s->ctr_drbg,
                                     mbedtls_entropy_func,
                                     &s->entropy,
                                     (const unsigned char *)pers,
                                     strlen(pers));
    if (mret != 0) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    mret = mbedtls_ssl_config_defaults(&s->conf,
                                       MBEDTLS_SSL_IS_CLIENT,
                                       MBEDTLS_SSL_TRANSPORT_STREAM,
                                       MBEDTLS_SSL_PRESET_DEFAULT);
    if (mret != 0) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    /* Fail-closed verification by default; OPTIONAL when explicitly opted into self-signed
     * so peer certificate is still captured for fingerprint pinning / TOFU. */
    mbedtls_ssl_conf_authmode(&s->conf,
                              local_cfg.allow_self_signed
                                  ? MBEDTLS_SSL_VERIFY_OPTIONAL
                                  : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->ctr_drbg);

    /* Load CA trust store: explicit shared_ca > explicit ca_pem > certs_dir / bundled */
    const K93TLSCAContext *ca_to_use = local_cfg.shared_ca;
    if (!ca_to_use) {
        if (local_cfg.ca_pem && local_cfg.ca_pem_len > 0u) {
            s->owned_ca = k93_tls_ca_create_from_pem(local_cfg.ca_pem, local_cfg.ca_pem_len);
        } else {
            s->owned_ca = k93_tls_ca_create_from_dir(local_cfg.certs_dir);
        }
        ca_to_use = s->owned_ca;
    }

    if (!ca_to_use && !local_cfg.allow_self_signed) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }
    if (ca_to_use) {
        /* mbedtls_ssl_conf_ca_chain takes non-const pointer in Mbed TLS API */
        mbedtls_ssl_conf_ca_chain(&s->conf, (mbedtls_x509_crt *)&ca_to_use->crt, NULL);
    }

    /* Copy ALPN protocol names into stream-owned storage */
    if (local_cfg.alpn_protocols && local_cfg.alpn_protocols[0]) {
        size_t n = 0u;
        for (size_t i = 0u; local_cfg.alpn_protocols[i] != NULL && n < K93_TLS_MAX_ALPN_PROTOS; i++) {
            size_t plen = strlen(local_cfg.alpn_protocols[i]);
            if (plen > 0u && plen < K93_TLS_MAX_ALPN_LEN) {
                memcpy(s->alpn_storage[n], local_cfg.alpn_protocols[i], plen + 1u);
                s->alpn_ptrs[n] = s->alpn_storage[n];
                n++;
            }
        }
        s->alpn_ptrs[n] = NULL;
        if (n > 0u) {
            mret = mbedtls_ssl_conf_alpn_protocols(&s->conf, s->alpn_ptrs);
            if (mret != 0) {
                k93_stream_close(s);
                return K93_STREAM_ERR_TLS_INIT;
            }
        }
    }

    mret = mbedtls_ssl_setup(&s->ssl, &s->conf);
    if (mret != 0) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    const char *sni = (local_cfg.sni_hostname && local_cfg.sni_hostname[0] != '\0')
                          ? local_cfg.sni_hostname
                          : host;
    mret = mbedtls_ssl_set_hostname(&s->ssl, sni);
    if (mret != 0) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_INIT;
    }

    mbedtls_ssl_set_bio(&s->ssl, s, k93_tls_bio_send, k93_tls_bio_recv, NULL);

    while ((mret = mbedtls_ssl_handshake(&s->ssl)) != 0) {
        if (mret != MBEDTLS_ERR_SSL_WANT_READ && mret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            int out_rc = K93_STREAM_ERR_TLS_HANDSHAKE;
            if (mret == MBEDTLS_ERR_SSL_TIMEOUT) {
                out_rc = K93_STREAM_ERR_TIMEOUT;
            } else if (mret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
                out_rc = K93_STREAM_ERR_TLS_VERIFY;
            }
            k93_stream_close(s);
            return out_rc;
        }
    }

    s->handshake_done = true;

    if (!local_cfg.allow_self_signed && mbedtls_ssl_get_verify_result(&s->ssl) != 0u) {
        k93_stream_close(s);
        return K93_STREAM_ERR_TLS_VERIFY;
    }

    /* Extract peer leaf certificate SHA-256 fingerprint */
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&s->ssl);
    if (peer && peer->raw.p && peer->raw.len > 0u) {
        k93_sha256(peer->raw.p, peer->raw.len, s->peer_sha256);
        s->has_peer_sha256 = true;
    }

    if (local_cfg.fingerprint_cb) {
        if (!s->has_peer_sha256) {
            k93_stream_close(s);
            return K93_STREAM_ERR_TLS_PIN;
        }
        char hex[65];
        if (k93_hex_encode(s->peer_sha256, 32u, hex, sizeof(hex)) != 0) {
            k93_stream_close(s);
            return K93_STREAM_ERR_TLS_PIN;
        }
        if (local_cfg.fingerprint_cb(s->peer_sha256, hex, local_cfg.fingerprint_ctx) != 0) {
            k93_stream_close(s);
            return K93_STREAM_ERR_TLS_PIN;
        }
    }

    const char *ver = mbedtls_ssl_get_version(&s->ssl);
    if (ver) {
        snprintf(s->tls_version, sizeof(s->tls_version), "%s", ver);
    }
    const char *alpn = mbedtls_ssl_get_alpn_protocol(&s->ssl);
    if (alpn) {
        snprintf(s->alpn_negotiated, sizeof(s->alpn_negotiated), "%s", alpn);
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
    k93_apply_socket_options(fd, s->timeout_ms);

    *out_stream = s;
    return K93_STREAM_OK;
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

ssize_t k93_stream_read(K93TLSStream *stream, void *buf, size_t len) {
    if (!stream || !buf || len == 0u) return K93_STREAM_ERR_INVALID_ARG;
    if (stream->closed || stream->fd < 0) return K93_STREAM_ERR_CLOSED;

    if (!stream->is_tls) {
        for (;;) {
            ssize_t n = recv(stream->fd, buf, len, 0);
            if (n >= 0) return n;
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                k93_set_err(stream, "Socket read timeout");
                return K93_STREAM_ERR_TIMEOUT;
            }
            k93_set_err(stream, "Socket read error");
            return K93_STREAM_ERR_IO;
        }
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    size_t req_len = (len > 16384u) ? 16384u : len;
    for (;;) {
        int rc = mbedtls_ssl_read(&stream->ssl, (unsigned char *)buf, req_len);
        if (rc > 0) return (ssize_t)rc;
        if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        if (rc == MBEDTLS_ERR_SSL_WANT_READ ||
            rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
            rc == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_TIMEOUT) {
            k93_set_err(stream, "TLS read timeout");
            return K93_STREAM_ERR_TIMEOUT;
        }
        char errbuf[128];
        memset(errbuf, 0, sizeof(errbuf));
        mbedtls_strerror(rc, errbuf, sizeof(errbuf));
        k93_set_err(stream, errbuf);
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
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                k93_set_err(stream, "Socket write timeout");
                return K93_STREAM_ERR_TIMEOUT;
            }
            k93_set_err(stream, "Socket write error");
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
        if (rc == MBEDTLS_ERR_SSL_TIMEOUT) {
            k93_set_err(stream, "TLS write timeout");
            return K93_STREAM_ERR_TIMEOUT;
        }
        char errbuf[128];
        memset(errbuf, 0, sizeof(errbuf));
        mbedtls_strerror(rc, errbuf, sizeof(errbuf));
        k93_set_err(stream, errbuf);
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
            (void)mbedtls_ssl_close_notify(&stream->ssl);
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

    if (stream->fd >= 0 && stream->owns_fd) {
        close(stream->fd);
    }
    stream->fd = -1;
    stream->closed = true;
    free(stream);
}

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
        return mbedtls_ssl_get_bytes_avail(&stream->ssl) > 0u;
    }
#endif
    return false;
}

const char *k93_stream_get_tls_version(const K93TLSStream *stream) {
    return (stream && stream->tls_version[0]) ? stream->tls_version : "";
}

const char *k93_stream_get_alpn(const K93TLSStream *stream) {
    return (stream && stream->alpn_negotiated[0]) ? stream->alpn_negotiated : "";
}

bool k93_stream_get_peer_sha256(const K93TLSStream *stream, uint8_t out_sha256[32]) {
    if (!stream || !stream->has_peer_sha256 || !out_sha256) return false;
    memcpy(out_sha256, stream->peer_sha256, 32u);
    return true;
}

const char *k93_stream_last_error(const K93TLSStream *stream) {
    return (stream && stream->last_error[0]) ? stream->last_error : "";
}
