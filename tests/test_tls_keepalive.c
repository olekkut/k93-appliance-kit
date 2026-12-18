#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "net/K93TLSStream.h"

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

static void sleep_ms(int ms) {
    if (ms <= 0) return;
    (void)poll(NULL, 0, ms);
}

static uint64_t now_ms_test(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return 0u;
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)(tv.tv_usec / 1000);
}

static int make_stream_pair(K93TLSStream **out_stream, int *out_peer_fd) {
    int sv[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    K93TLSStream *s = NULL;
    if (k93_stream_attach_fd(sv[0], true, 1000u, &s) != K93_STREAM_OK || !s) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    *out_stream = s;
    *out_peer_fd = sv[1];
    return 0;
}

/* =========================================================================
 * 1. k93_stream_wait_readable() & Plain I/O / Inspection Edge Cases
 * ========================================================================= */

typedef struct {
    int fd;
    int delay_ms;
    const char *payload;
} DelayedWriteCtx;

static void *delayed_writer_thread(void *arg) {
    DelayedWriteCtx *ctx = (DelayedWriteCtx *)arg;
    sleep_ms(ctx->delay_ms);
    size_t len = strlen(ctx->payload);
    size_t off = 0u;
    while (off < len) {
        ssize_t n = write(ctx->fd, ctx->payload + off, len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
    return NULL;
}

static void test_wait_readable_and_io(void) {
    CHECK(k93_stream_wait_readable(NULL, 0) == K93_STREAM_ERR_INVALID_ARG,
          "wait_readable(NULL) returns INVALID_ARG");
    CHECK(k93_stream_get_tls_cipher(NULL)[0] == '\0', "get_tls_cipher(NULL) returns empty string");
    CHECK(k93_stream_was_session_resumed(NULL) == false, "was_session_resumed(NULL) false");
    CHECK(k93_stream_last_mbedtls_error(NULL) == 0, "last_mbedtls_error(NULL) == 0");
    CHECK(k93_stream_last_errno(NULL) == 0, "last_errno(NULL) == 0");

    K93StreamMetrics metrics;
    CHECK(k93_stream_get_metrics(NULL, &metrics) == false, "get_metrics(NULL) false");

    K93TLSStream *s = NULL;
    int peer = -1;
    CHECK(make_stream_pair(&s, &peer) == 0, "socketpair attach_fd succeeded");
    if (!s) return;

    CHECK(k93_stream_is_tls(s) == false, "plain stream is_tls == false");
    CHECK(k93_stream_has_pending(s) == false, "plain stream has_pending == false");
    CHECK(strcmp(k93_stream_get_tls_version(s), "plain-tcp") == 0, "plain stream version == plain-tcp");
    CHECK(k93_stream_get_tls_cipher(s)[0] == '\0', "plain stream cipher empty");
    CHECK(k93_stream_was_session_resumed(s) == false, "plain stream not resumed");

    uint8_t pk_buf[64];
    size_t pk_len = 99u;
    CHECK(k93_stream_get_peer_pk_der(s, pk_buf, sizeof(pk_buf), &pk_len) == K93_STREAM_ERR_INVALID_ARG &&
          pk_len == 0u,
          "plain stream has no peer SPKI DER");

    /* Immediate non-blocking poll when no data */
    CHECK(k93_stream_wait_readable(s, 0) == 0, "wait_readable(0) returns 0 when idle");

    /* Bounded timeout poll when no data */
    uint64_t t0 = now_ms_test();
    int wr = k93_stream_wait_readable(s, 35);
    uint64_t elapsed = now_ms_test() - t0;
    CHECK(wr == 0, "wait_readable(35ms) times out with 0");
    CHECK(elapsed >= 20u && elapsed < 1000u, "wait_readable(35ms) waited approximately timeout");

    /* Immediate data readiness */
    const char *msg1 = "K93_PING";
    CHECK(write(peer, msg1, strlen(msg1)) == (ssize_t)strlen(msg1), "peer write succeeded");
    CHECK(k93_stream_wait_readable(s, 0) == 1, "wait_readable(0) returns 1 when bytes available");
    CHECK(k93_stream_wait_readable(s, 500) == 1, "wait_readable(500) returns 1 immediately");

    char rbuf[32];
    memset(rbuf, 0, sizeof(rbuf));
    ssize_t got = k93_stream_read(s, rbuf, sizeof(rbuf));
    CHECK(got == (ssize_t)strlen(msg1) && memcmp(rbuf, msg1, strlen(msg1)) == 0,
          "stream read returned exact payload");
    CHECK(k93_stream_wait_readable(s, 0) == 0, "wait_readable(0) returns 0 after draining");

    /* Delayed background write wakes wait_readable promptly */
    DelayedWriteCtx wctx = { peer, 25, "WAKEUP_OK" };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, delayed_writer_thread, &wctx) == 0, "spawned delayed writer");
    uint64_t tw0 = now_ms_test();
    int wr2 = k93_stream_wait_readable(s, 1000);
    uint64_t tw_elapsed = now_ms_test() - tw0;
    pthread_join(th, NULL);
    CHECK(wr2 == 1, "wait_readable woke up on delayed write");
    CHECK(tw_elapsed < 800u, "wait_readable woke up well before timeout");
    memset(rbuf, 0, sizeof(rbuf));
    got = k93_stream_read(s, rbuf, sizeof(rbuf));
    CHECK(got == 9 && memcmp(rbuf, "WAKEUP_OK", 9u) == 0, "read delayed write bytes");

    /* Peer close triggers readable=1 followed by EOF=0 */
    close(peer);
    peer = -1;
    CHECK(k93_stream_wait_readable(s, 500) == 1, "wait_readable returns 1 on peer EOF");
    CHECK(k93_stream_read(s, rbuf, sizeof(rbuf)) == 0, "stream read returns 0 on clean EOF");
    k93_stream_close(s);

    /* Closed fd behind non-owning stream returns K93_STREAM_ERR_CLOSED (POLLNVAL) */
    int sv2[2] = {-1, -1};
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv2) == 0, "second socketpair created");
    K93TLSStream *s2 = NULL;
    CHECK(k93_stream_attach_fd(sv2[0], false, 500u, &s2) == K93_STREAM_OK && s2 != NULL,
          "non-owning attach_fd succeeded");
    close(sv2[0]);
    CHECK(k93_stream_wait_readable(s2, 100) == K93_STREAM_ERR_CLOSED,
          "wait_readable on closed fd returns K93_STREAM_ERR_CLOSED");
    CHECK(k93_stream_last_errno(s2) == EBADF, "POLLNVAL sets last_errno=EBADF");
    k93_stream_close(s2);
    close(sv2[1]);
}

/* =========================================================================
 * 2. STARTTLS k93_stream_upgrade_tls() & Plaintext-Mismatch Classifier
 * ========================================================================= */

typedef struct {
    int count;
    K93StreamTelemetryEvent last;
} TelemetryCapture;

static void capture_telemetry_cb(const K93StreamTelemetryEvent *ev, void *ctx) {
    TelemetryCapture *cap = (TelemetryCapture *)ctx;
    if (!cap || !ev) return;
    cap->count++;
    cap->last = *ev;
}

static void test_starttls_upgrade_and_errors(void) {
    CHECK(k93_stream_upgrade_tls(NULL, "host.local", NULL) == K93_STREAM_ERR_INVALID_ARG,
          "upgrade_tls(NULL) returns INVALID_ARG");

    /* Plaintext-vs-TLS Mbed TLS error classifier */
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x7200) == true, "INVALID_RECORD is mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x6E80) == true, "BAD_PROTOCOL_VERSION is mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x7700) == true, "UNEXPECTED_MESSAGE is mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x6700) == true, "UNEXPECTED_RECORD is mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x7300) == true, "DECODE_ERROR is mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x7280) == true, "CONN_EOF on handshake is mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(0) == false, "0 is not mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x6800) == false, "TIMEOUT is not mismatch");
    CHECK(k93_tls_error_is_plaintext_mismatch(-0x2700) == false, "X509_CERT_VERIFY_FAILED is not mismatch");

    K93TLSStream *s = NULL;
    int peer = -1;
    CHECK(make_stream_pair(&s, &peer) == 0, "created stream pair for STARTTLS test");
    if (!s) return;

    TelemetryCapture cap;
    memset(&cap, 0, sizeof(cap));

    K93TLSStreamConfig cfg;
    k93_tls_config_init(&cfg, true);
    cfg.timeout_ms = 500u;
    cfg.telemetry_cb = capture_telemetry_cb;
    cfg.telemetry_ctx = &cap;

    int rc = k93_stream_upgrade_tls(s, "rdp-host.local", &cfg);
    if (!k93_tls_is_available()) {
        CHECK(rc == K93_STREAM_ERR_UNSUPPORTED,
              "upgrade_tls without Mbed TLS returns K93_STREAM_ERR_UNSUPPORTED");
        CHECK(k93_stream_is_tls(s) == false, "stream remains non-TLS on upgrade failure");
        CHECK(k93_stream_get_fd(s) >= 0, "stream fd preserved after failed upgrade_tls");
        CHECK(k93_stream_last_error(s)[0] != '\0', "upgrade_tls sets last_error on failure");
        CHECK(cap.count == 1, "upgrade_tls emitted 1 telemetry event");
        CHECK(cap.last.stage == K93_STREAM_STAGE_STARTTLS, "telemetry stage is STARTTLS");
        CHECK(cap.last.is_starttls == true && cap.last.is_tls == true, "telemetry starttls/tls flags set");
        CHECK(cap.last.status == K93_STREAM_ERR_UNSUPPORTED, "telemetry status matches UNSUPPORTED");
        CHECK(strcmp(cap.last.host, "rdp-host.local") == 0, "telemetry captured SNI host");
        CHECK(cap.last.error_detail[0] != '\0', "telemetry captured error detail");

        /* Stream remains cleanly usable/closable after failed STARTTLS */
        CHECK(k93_stream_write_all(s, "OK", 2u) == K93_STREAM_OK,
              "stream fd still intact after failed STARTTLS");
        char check_buf[4] = {0};
        CHECK(read(peer, check_buf, 2u) == 2 && memcmp(check_buf, "OK", 2u) == 0,
              "peer received bytes after failed STARTTLS");

        /* NULL config also handled safely */
        CHECK(k93_stream_upgrade_tls(s, NULL, NULL) == K93_STREAM_ERR_UNSUPPORTED,
              "upgrade_tls with NULL cfg uses safe defaults");
    } else {
        /* If compiled with HAVE_MBEDTLS=1 against non-TLS peer that closes, expect mismatch/handshake err */
        close(peer);
        peer = -1;
        CHECK(rc < 0, "upgrade_tls against non-TLS peer fails cleanly");
    }

    k93_stream_close(s);
    if (peer >= 0) close(peer);
}

/* =========================================================================
 * 3. Telemetry Hooks (Per-Stream, Global Fallback, Errors) & Metrics
 * ========================================================================= */

typedef struct {
    int listen_fd;
    uint16_t port;
    bool keep_alive_http;
    int max_requests;
    int accept_count;
    int request_count;
    bool close_after_batch;
    pthread_mutex_t mu;
    bool stop;
} LoopbackServer;

static int loopback_server_start(LoopbackServer *srv, bool keep_alive_http, int max_requests) {
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    srv->keep_alive_http = keep_alive_http;
    srv->max_requests = max_requests;
    pthread_mutex_init(&srv->mu, NULL);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return -1;
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(lfd, 8) != 0) {
        close(lfd);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr *)&addr, &alen) != 0) {
        close(lfd);
        return -1;
    }
    srv->listen_fd = lfd;
    srv->port = ntohs(addr.sin_port);
    return 0;
}

static void *loopback_http_server_thread(void *arg) {
    LoopbackServer *srv = (LoopbackServer *)arg;
    for (;;) {
        pthread_mutex_lock(&srv->mu);
        bool done = srv->stop || (srv->max_requests > 0 && srv->request_count >= srv->max_requests);
        pthread_mutex_unlock(&srv->mu);
        if (done) break;

        struct pollfd pfd;
        pfd.fd = srv->listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0) continue;

        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) continue;

        pthread_mutex_lock(&srv->mu);
        srv->accept_count++;
        pthread_mutex_unlock(&srv->mu);

        if (!srv->keep_alive_http) {
            /* Simple echo-ready server: wait briefly for peer to close */
            struct pollfd cpfd = { cfd, POLLIN, 0 };
            (void)poll(&cpfd, 1, 200);
            close(cfd);
            continue;
        }

        /* Serve HTTP/1.1 Keep-Alive requests on this connection */
        int served_on_conn = 0;
        for (;;) {
            struct pollfd cpfd = { cfd, POLLIN, 0 };
            int cpr = poll(&cpfd, 1, 2000);
            if (cpr <= 0) break;

            char req_buf[1024];
            size_t rlen = 0u;
            bool got_hdr = false;
            while (rlen + 1u < sizeof(req_buf)) {
                ssize_t n = recv(cfd, req_buf + rlen, sizeof(req_buf) - 1u - rlen, 0);
                if (n <= 0) break;
                rlen += (size_t)n;
                req_buf[rlen] = '\0';
                if (strstr(req_buf, "\r\n\r\n") != NULL) {
                    got_hdr = true;
                    break;
                }
            }
            if (!got_hdr) break;

            served_on_conn++;
            pthread_mutex_lock(&srv->mu);
            srv->request_count++;
            int total_reqs = srv->request_count;
            int max_reqs = srv->max_requests;
            bool close_batch = srv->close_after_batch && (served_on_conn >= 5);
            pthread_mutex_unlock(&srv->mu);

            char body[64];
            int blen = snprintf(body, sizeof(body), "req=%d;conn_req=%d", total_reqs, served_on_conn);
            char resp[256];
            int hlen = snprintf(resp, sizeof(resp),
                                "HTTP/1.1 200 OK\r\n"
                                "Content-Type: text/plain\r\n"
                                "Content-Length: %d\r\n"
                                "Connection: keep-alive\r\n"
                                "\r\n"
                                "%s",
                                blen, body);
            ssize_t wn = send(cfd, resp, (size_t)hlen, 0);
            if (wn != (ssize_t)hlen) break;

            if (close_batch || (max_reqs > 0 && total_reqs >= max_reqs)) {
                /* Force-close connection so client can test stale-socket recovery on next call */
                break;
            }
        }
        close(cfd);
    }
    return NULL;
}

static void test_telemetry_hooks_and_metrics(void) {
    /* Invalid args rejected cleanly */
    K93TLSStream *s = NULL;
    CHECK(k93_stream_connect(NULL, 80u, NULL, &s) == K93_STREAM_ERR_INVALID_ARG, "connect(NULL host) invalid");
    CHECK(k93_stream_connect("127.0.0.1", 0u, NULL, &s) == K93_STREAM_ERR_INVALID_ARG, "connect(port 0) invalid");
    CHECK(k93_stream_connect("127.0.0.1", 80u, NULL, NULL) == K93_STREAM_ERR_INVALID_ARG, "connect(NULL out) invalid");

    LoopbackServer srv;
    CHECK(loopback_server_start(&srv, false, 0) == 0, "started loopback TCP server");
    pthread_t th;
    CHECK(pthread_create(&th, NULL, loopback_http_server_thread, &srv) == 0, "started loopback thread");

    /* 1. Per-stream telemetry callback on successful plain TCP connect */
    TelemetryCapture per_cap;
    TelemetryCapture glob_cap;
    memset(&per_cap, 0, sizeof(per_cap));
    memset(&glob_cap, 0, sizeof(glob_cap));
    k93_stream_set_global_telemetry_cb(capture_telemetry_cb, &glob_cap);

    K93TLSStreamConfig cfg;
    k93_tls_config_init(&cfg, false);
    cfg.timeout_ms = 2000u;
    cfg.telemetry_cb = capture_telemetry_cb;
    cfg.telemetry_ctx = &per_cap;

    int rc = k93_stream_connect("127.0.0.1", srv.port, &cfg, &s);
    CHECK(rc == K93_STREAM_OK && s != NULL, "plain TCP connect to loopback succeeded");
    CHECK(per_cap.count == 1, "per-stream telemetry callback invoked once");
    CHECK(glob_cap.count == 0, "global telemetry NOT double-invoked when per-stream set");
    CHECK(per_cap.last.stage == K93_STREAM_STAGE_TCP_CONNECT, "telemetry stage TCP_CONNECT");
    CHECK(per_cap.last.status == K93_STREAM_OK, "telemetry status OK");
    CHECK(per_cap.last.port == srv.port, "telemetry port matches server");
    CHECK(strcmp(per_cap.last.host, "127.0.0.1") == 0, "telemetry host matches 127.0.0.1");
    CHECK(strcmp(per_cap.last.tls_version, "plain-tcp") == 0, "telemetry tls_version == plain-tcp");

    K93StreamMetrics sm;
    CHECK(k93_stream_get_metrics(s, &sm) == true, "get_metrics succeeded on connected stream");
    CHECK(strcmp(sm.tls_version, "plain-tcp") == 0, "metrics tls_version matches");
    CHECK(sm.total_ms >= sm.dns_ms && sm.total_ms >= sm.tcp_ms, "metrics total_ms consistent");
    k93_stream_close(s);
    s = NULL;

    /* 2. Global telemetry callback used when per-stream telemetry_cb is NULL */
    K93TLSStreamConfig gcfg;
    k93_tls_config_init(&gcfg, false);
    gcfg.timeout_ms = 2000u;
    rc = k93_stream_connect("127.0.0.1", srv.port, &gcfg, &s);
    CHECK(rc == K93_STREAM_OK && s != NULL, "second connect succeeded");
    CHECK(glob_cap.count == 1 && glob_cap.last.status == K93_STREAM_OK,
          "global telemetry fallback invoked when per-stream cb is NULL");
    k93_stream_close(s);
    s = NULL;

    /* Stop server so its port is closed -> test connect error telemetry */
    uint16_t closed_port = srv.port;
    pthread_mutex_lock(&srv.mu);
    srv.stop = true;
    pthread_mutex_unlock(&srv.mu);
    pthread_join(th, NULL);
    close(srv.listen_fd);
    pthread_mutex_destroy(&srv.mu);

    memset(&per_cap, 0, sizeof(per_cap));
    cfg.timeout_ms = 1000u;
    rc = k93_stream_connect("127.0.0.1", closed_port, &cfg, &s);
    CHECK(rc == K93_STREAM_ERR_CONNECT && s == NULL, "connect to closed port fails with ERR_CONNECT");
    CHECK(per_cap.count == 1, "failed connect emitted telemetry event");
    CHECK(per_cap.last.stage == K93_STREAM_STAGE_TCP_CONNECT, "failed connect stage is TCP_CONNECT");
    CHECK(per_cap.last.status == K93_STREAM_ERR_CONNECT, "failed connect telemetry status matches");
    CHECK(per_cap.last.os_errno != 0, "failed connect captured non-zero POSIX errno");
    CHECK(per_cap.last.error_detail[0] != '\0', "failed connect captured strerror detail");

    /* 3. TLS connect when HAVE_MBEDTLS=0 emits UNSUPPORTED telemetry */
    if (!k93_tls_is_available()) {
        memset(&per_cap, 0, sizeof(per_cap));
        K93TLSStreamConfig tcfg;
        k93_tls_config_init(&tcfg, true);
        tcfg.telemetry_cb = capture_telemetry_cb;
        tcfg.telemetry_ctx = &per_cap;
        rc = k93_stream_connect("127.0.0.1", closed_port, &tcfg, &s);
        CHECK(rc == K93_STREAM_ERR_UNSUPPORTED && s == NULL, "TLS connect without Mbed TLS returns UNSUPPORTED");
        CHECK(per_cap.count == 1 && per_cap.last.stage == K93_STREAM_STAGE_TLS_HANDSHAKE &&
              per_cap.last.is_tls == true && per_cap.last.status == K93_STREAM_ERR_UNSUPPORTED,
              "TLS unsupported connect emitted telemetry");
    }

    k93_stream_set_global_telemetry_cb(NULL, NULL);
}

/* =========================================================================
 * 4. K93TLSSessionCache (Storage, Lookup, Isolation, LRU, TTL Expiry)
 * ========================================================================= */

static void test_session_cache_storage_lru_ttl(void) {
    /* Key isolation & canonicalization */
    char k_a[256], k_b[256], k_c[256], k_d[256], k_small[8];
    CHECK(k93_tls_session_make_key("Example.COM", 443u, "API.Example.COM", false, "ca1|nopin", k_a, sizeof(k_a)) == K93_STREAM_OK,
          "make_key uppercase host/sni");
    CHECK(k93_tls_session_make_key("example.com", 443u, "api.example.com", false, "ca1|nopin", k_b, sizeof(k_b)) == K93_STREAM_OK,
          "make_key lowercase host/sni");
    CHECK(strcmp(k_a, k_b) == 0, "session keys normalize host/sni case");

    CHECK(k93_tls_session_make_key("example.com", 443u, "api.example.com", true, "ca1|nopin", k_c, sizeof(k_c)) == K93_STREAM_OK,
          "make_key self-signed");
    CHECK(strcmp(k_a, k_c) != 0, "session keys isolate strict vs allow_self_signed");

    CHECK(k93_tls_session_make_key("example.com", 443u, "api.example.com", false, "ca2|nopin", k_d, sizeof(k_d)) == K93_STREAM_OK,
          "make_key different CA tag");
    CHECK(strcmp(k_a, k_d) != 0, "session keys isolate CA generation / pin auth tag");

    CHECK(k93_tls_session_make_key("example.com", 443u, NULL, false, NULL, k_small, sizeof(k_small)) == K93_STREAM_ERR_INVALID_ARG,
          "make_key rejects undersized output buffer");
    CHECK(k93_tls_session_make_key(NULL, 443u, NULL, false, NULL, k_a, sizeof(k_a)) == K93_STREAM_ERR_INVALID_ARG,
          "make_key rejects NULL host");

    /* Default sizing check */
    K93TLSSessionCache *def_cache = k93_tls_session_cache_create(0u, 0u);
    CHECK(def_cache != NULL, "default session cache created");
    K93TLSSessionCacheStats dst;
    k93_tls_session_cache_stats(def_cache, &dst);
    CHECK(dst.max_entries == K93_TLS_SESSION_CACHE_DEFAULT_MAX_ENTRIES &&
          dst.ttl_ms == K93_TLS_SESSION_CACHE_DEFAULT_TTL_SEC * 1000u,
          "default session cache limits match constants");
    k93_tls_session_cache_free(def_cache);

    /* LRU eviction & lookup behavior */
    K93TLSSessionCache *cache = k93_tls_session_cache_create(3u, 10u);
    CHECK(cache != NULL, "bounded session cache (max=3) created");

    const uint8_t b1[] = {0x11, 0x22, 0x33, 0x44};
    const uint8_t b2[] = {0x55, 0x66, 0x77, 0x88, 0x99};
    const uint8_t b3[] = {0xAA, 0xBB, 0xCC};
    const uint8_t b4[] = {0xDE, 0xAD, 0xBE, 0xEF};
    const uint8_t b1_new[] = {0xFE, 0xED};

    CHECK(k93_tls_session_cache_put(cache, "host1:443", b1, sizeof(b1), 0u) == K93_STREAM_OK, "put host1");
    CHECK(k93_tls_session_cache_put(cache, "host2:443", b2, sizeof(b2), 0u) == K93_STREAM_OK, "put host2");
    CHECK(k93_tls_session_cache_put(cache, "host3:443", b3, sizeof(b3), 0u) == K93_STREAM_OK, "put host3");

    /* Oversized / empty / invalid put checks */
    CHECK(k93_tls_session_cache_put(cache, "bad", b1, 0u, 0u) == K93_STREAM_ERR_INVALID_ARG, "reject 0-len blob");
    CHECK(k93_tls_session_cache_put(cache, "bad", b1, K93_TLS_SESSION_MAX_BLOB_BYTES + 1u, 0u) == K93_STREAM_ERR_INVALID_ARG,
          "reject oversized session blob");

    /* Buffer-too-small query returns INVALID_ARG and reports needed length */
    uint8_t tiny[2];
    size_t out_len = 0u;
    CHECK(k93_tls_session_cache_get(cache, "host1:443", tiny, sizeof(tiny), &out_len) == K93_STREAM_ERR_INVALID_ARG &&
          out_len == sizeof(b1),
          "undersized get reports exact required blob length");

    /* Promote host1 to MRU via lookup */
    uint8_t got[32];
    CHECK(k93_tls_session_cache_get(cache, "host1:443", got, sizeof(got), &out_len) == K93_STREAM_OK &&
          out_len == sizeof(b1) && memcmp(got, b1, sizeof(b1)) == 0,
          "get host1 hit & exact bytes match");

    /* Insert host4 -> must evict host2 (LRU), preserving host1 (promoted) and host3 */
    CHECK(k93_tls_session_cache_put(cache, "host4:443", b4, sizeof(b4), 0u) == K93_STREAM_OK, "put host4 triggers LRU eviction");

    K93TLSSessionCacheStats st;
    k93_tls_session_cache_stats(cache, &st);
    CHECK(st.entry_count == 3u && st.evictions == 1u && st.stores == 4u && st.hits == 1u,
          "LRU eviction stats accurate");

    CHECK(k93_tls_session_cache_get(cache, "host2:443", got, sizeof(got), &out_len) == 1,
          "LRU host2 was evicted (cache miss returns 1)");
    CHECK(k93_tls_session_cache_get(cache, "host1:443", got, sizeof(got), &out_len) == K93_STREAM_OK,
          "MRU-promoted host1 survived eviction");
    CHECK(k93_tls_session_cache_get(cache, "host4:443", got, sizeof(got), &out_len) == K93_STREAM_OK &&
          out_len == sizeof(b4) && memcmp(got, b4, sizeof(b4)) == 0,
          "host4 present with exact payload");

    /* Overwrite existing key in-place without extra eviction */
    CHECK(k93_tls_session_cache_put(cache, "host1:443", b1_new, sizeof(b1_new), 0u) == K93_STREAM_OK,
          "overwrite host1 in-place");
    CHECK(k93_tls_session_cache_get(cache, "host1:443", got, sizeof(got), &out_len) == K93_STREAM_OK &&
          out_len == sizeof(b1_new) && memcmp(got, b1_new, sizeof(b1_new)) == 0,
          "overwritten host1 returns new payload");
    k93_tls_session_cache_stats(cache, &st);
    CHECK(st.entry_count == 3u && st.evictions == 1u, "overwrite did not grow entry_count or evict");

    /* Explicit remove */
    CHECK(k93_tls_session_cache_remove(cache, "host3:443") == true, "remove host3 returns true");
    CHECK(k93_tls_session_cache_remove(cache, "host3:443") == false, "second remove host3 returns false");
    CHECK(k93_tls_session_cache_get(cache, "host3:443", got, sizeof(got), &out_len) == 1,
          "removed host3 misses");

    /* Clear & TTL expiry */
    k93_tls_session_cache_clear(cache);
    k93_tls_session_cache_stats(cache, &st);
    CHECK(st.entry_count == 0u, "clear emptied session cache");

    k93_tls_session_cache_set_ttl_ms(cache, 45u);
    CHECK(k93_tls_session_cache_put(cache, "ttl_def", b1, sizeof(b1), 0u) == K93_STREAM_OK, "put ttl_def (45ms)");
    CHECK(k93_tls_session_cache_put(cache, "ttl_short", b2, sizeof(b2), 20u) == K93_STREAM_OK, "put ttl_short (20ms)");
    CHECK(k93_tls_session_cache_get(cache, "ttl_def", got, sizeof(got), &out_len) == K93_STREAM_OK,
          "ttl_def hits immediately");

    sleep_ms(70);
    size_t pruned = k93_tls_session_cache_prune_expired(cache);
    CHECK(pruned == 2u, "prune_expired removed both expired session entries");
    CHECK(k93_tls_session_cache_get(cache, "ttl_def", got, sizeof(got), &out_len) == 1, "ttl_def expired");
    CHECK(k93_tls_session_cache_get(cache, "ttl_short", got, sizeof(got), &out_len) == 1, "ttl_short expired");
    k93_tls_session_cache_stats(cache, &st);
    CHECK(st.entry_count == 0u && st.expirations >= 2u, "expiration counter incremented");

    k93_tls_session_cache_free(cache);
}

/* =========================================================================
 * 5. K93StreamPool (Defaults, Key Isolation, LRU, MRU, Stale Eviction, TTL)
 * ========================================================================= */

static void test_stream_pool_lru_ttl_eviction_limits(void) {
    /* Defaults match spec (6 idle sockets, 30s TTL) */
    K93StreamPool *def_pool = k93_stream_pool_create(0u, 0u);
    CHECK(def_pool != NULL, "default stream pool created");
    K93StreamPoolStats dst;
    k93_stream_pool_stats(def_pool, &dst);
    CHECK(dst.max_idle == 6u && dst.idle_ttl_ms == 30000u && dst.idle_count == 0u,
          "default pool is 6 idle sockets / 30000 ms TTL");
    k93_stream_pool_free(def_pool);

    /* Pool key isolation */
    char pk1[256], pk2[256], pk3[256], pk4[256];
    CHECK(k93_stream_pool_make_key("API.Host.Local", 443u, true, false, "ca1|nopin", pk1, sizeof(pk1)) == K93_STREAM_OK,
          "pool key 1");
    CHECK(k93_stream_pool_make_key("api.host.local", 443u, true, false, "ca1|nopin", pk2, sizeof(pk2)) == K93_STREAM_OK,
          "pool key 2");
    CHECK(strcmp(pk1, pk2) == 0, "pool key normalizes host case");
    CHECK(k93_stream_pool_make_key("api.host.local", 443u, false, false, "ca1|nopin", pk3, sizeof(pk3)) == K93_STREAM_OK,
          "pool key plain");
    CHECK(strcmp(pk1, pk3) != 0, "pool key isolates TLS vs plain");
    CHECK(k93_stream_pool_make_key("api.host.local", 443u, true, true, "ca1|nopin", pk4, sizeof(pk4)) == K93_STREAM_OK,
          "pool key self-signed");
    CHECK(strcmp(pk1, pk4) != 0, "pool key isolates verify mode");

    /* Bounded pool (max_idle = 3): LRU eviction + MRU checkout */
    K93StreamPool *pool = k93_stream_pool_create(3u, 5000u);
    CHECK(pool != NULL, "bounded stream pool (max=3) created");

    K93TLSStream *s1 = NULL, *s2 = NULL, *s3 = NULL, *s4 = NULL;
    int p1 = -1, p2 = -1, p3 = -1, p4 = -1;
    CHECK(make_stream_pair(&s1, &p1) == 0 && make_stream_pair(&s2, &p2) == 0 &&
          make_stream_pair(&s3, &p3) == 0 && make_stream_pair(&s4, &p4) == 0,
          "created 4 live stream pairs");

    CHECK(k93_stream_pool_release(pool, "keyA", s1) == true, "release s1 (keyA)");
    CHECK(k93_stream_pool_release(pool, "keyB", s2) == true, "release s2 (keyB)");
    CHECK(k93_stream_pool_release(pool, "keyC", s3) == true, "release s3 (keyC)");

    K93StreamPoolStats ps;
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.idle_count == 3u && ps.releases == 3u && ps.evictions == 0u, "pool at capacity 3");

    /* Releasing 4th stream evicts LRU (s1 / keyA) */
    CHECK(k93_stream_pool_release(pool, "keyD", s4) == true, "release s4 (keyD) evicts LRU s1");
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.idle_count == 3u && ps.evictions == 1u, "LRU eviction count == 1");
    CHECK(k93_stream_pool_acquire(pool, "keyA") == NULL, "evicted keyA misses");

    /* Shrink max_idle dynamically from 3 -> 2 evicts oldest remaining (keyB) */
    k93_stream_pool_set_limits(pool, 2u, 5000u);
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.idle_count == 2u && ps.max_idle == 2u && ps.evictions == 2u,
          "set_limits(2) immediately evicted 1 LRU socket");
    CHECK(k93_stream_pool_acquire(pool, "keyB") == NULL, "shrunk LRU keyB evicted");

    K93TLSStream *gotC = k93_stream_pool_acquire(pool, "keyC");
    CHECK(gotC == s3, "acquired live keyC stream");
    if (gotC) k93_stream_close(gotC);

    /* Drain remaining */
    CHECK(k93_stream_pool_drain(pool) == 1u, "drain closed remaining 1 idle socket (keyD)");
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.idle_count == 0u, "pool empty after drain");

    close(p1); close(p2); close(p3); close(p4);

    /* MRU checkout + stale peer-closed socket eviction fallthrough */
    k93_stream_pool_set_limits(pool, 4u, 5000u);
    K93TLSStream *s_live = NULL, *s_dead = NULL;
    int p_live = -1, p_dead = -1;
    CHECK(make_stream_pair(&s_live, &p_live) == 0 && make_stream_pair(&s_dead, &p_dead) == 0,
          "created live + dead pair");

    CHECK(k93_stream_pool_release(pool, "keyS", s_live) == true, "release older s_live");
    CHECK(k93_stream_pool_release(pool, "keyS", s_dead) == true, "release newer MRU s_dead");

    /* Close peer of MRU s_dead so it becomes stale while parked in pool */
    close(p_dead);
    p_dead = -1;
    sleep_ms(10);

    K93TLSStream *acquired = k93_stream_pool_acquire(pool, "keyS");
    CHECK(acquired == s_live, "acquire evicted stale MRU s_dead and returned live s_live");
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.stale_evictions >= 1u && ps.hits >= 2u, "stale_evictions incremented and hit succeeded");
    if (acquired) k93_stream_close(acquired);
    close(p_live);

    /* Unsolicited leftover data on plain TCP socket fails idle health probe */
    K93TLSStream *s_dirty = NULL;
    int p_dirty = -1;
    CHECK(make_stream_pair(&s_dirty, &p_dirty) == 0, "created dirty stream pair");
    CHECK(write(p_dirty, "X", 1u) == 1, "wrote unsolicited byte from peer");
    CHECK(k93_stream_is_idle_healthy(s_dirty) == false, "plain stream with unread bytes is unhealthy");
    CHECK(k93_stream_pool_release(pool, "keyDirty", s_dirty) == false,
          "release rejects & closes dirty stream");
    close(p_dirty);

    /* TTL expiration */
    k93_stream_pool_set_limits(pool, 4u, 45u);
    K93TLSStream *st1 = NULL, *st2 = NULL;
    int pt1 = -1, pt2 = -1;
    CHECK(make_stream_pair(&st1, &pt1) == 0 && make_stream_pair(&st2, &pt2) == 0,
          "created TTL test streams");
    CHECK(k93_stream_pool_release(pool, "keyTTL1", st1) == true, "release keyTTL1");
    CHECK(k93_stream_pool_release(pool, "keyTTL2", st2) == true, "release keyTTL2");

    sleep_ms(75);
    size_t expired = k93_stream_pool_prune_expired(pool);
    CHECK(expired == 2u, "prune_expired closed 2 TTL-expired idle streams");
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.idle_count == 0u && ps.expirations >= 2u, "pool idle_count==0 and expirations>=2");
    close(pt1); close(pt2);

    /* Disabling pool via max_idle=0 rejects releases safely */
    k93_stream_pool_set_limits(pool, 0u, 5000u);
    K93TLSStream *s_dis = NULL;
    int p_dis = -1;
    CHECK(make_stream_pair(&s_dis, &p_dis) == 0, "created stream for disabled pool test");
    CHECK(k93_stream_pool_release(pool, "keyDis", s_dis) == false,
          "pool with max_idle=0 closes stream and returns false");
    close(p_dis);

    k93_stream_pool_free(pool);
}

/* =========================================================================
 * 6. Real Loopback HTTP/1.1 Keep-Alive Reuse + Stale Reconnect Test
 * ========================================================================= */

static int do_pooled_http_get(K93StreamPool *pool,
                              uint16_t port,
                              bool *out_reused,
                              char *body_out,
                              size_t body_cap) {
    char pkey[128];
    if (k93_stream_pool_make_key("127.0.0.1", port, false, false, "http", pkey, sizeof(pkey)) != K93_STREAM_OK) {
        return -1;
    }

    const char *req =
        "GET /ping HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Connection: keep-alive\r\n"
        "\r\n";

    for (int attempt = 0; attempt < 2; attempt++) {
        bool reused = false;
        K93TLSStream *s = (attempt == 0) ? k93_stream_pool_acquire(pool, pkey) : NULL;
        if (s) {
            reused = true;
        } else {
            K93TLSStreamConfig cfg;
            k93_tls_config_init(&cfg, false);
            cfg.timeout_ms = 2000u;
            if (k93_stream_connect("127.0.0.1", port, &cfg, &s) != K93_STREAM_OK || !s) {
                return -1;
            }
        }

        if (k93_stream_write_all(s, req, strlen(req)) != K93_STREAM_OK) {
            k93_stream_close(s);
            if (reused && attempt == 0) continue;
            return -1;
        }

        char buf[512];
        size_t total = 0u;
        bool stale_eof = false;
        while (total + 1u < sizeof(buf)) {
            int wr = k93_stream_wait_readable(s, 2000);
            if (wr <= 0) {
                k93_stream_close(s);
                return -1;
            }
            ssize_t n = k93_stream_read(s, buf + total, sizeof(buf) - 1u - total);
            if (n == 0) {
                if (total == 0u && reused && attempt == 0) {
                    stale_eof = true;
                }
                break;
            }
            if (n < 0) {
                k93_stream_close(s);
                if (total == 0u && reused && attempt == 0) {
                    stale_eof = true;
                    break;
                }
                return -1;
            }
            total += (size_t)n;
            buf[total] = '\0';
            char *sep = strstr(buf, "\r\n\r\n");
            if (sep) {
                char *cl_hdr = strstr(buf, "Content-Length: ");
                if (cl_hdr) {
                    int cl = atoi(cl_hdr + 16);
                    size_t body_have = total - (size_t)((sep + 4) - buf);
                    if (cl >= 0 && body_have >= (size_t)cl) {
                        if (body_out && body_cap > 0u) {
                            size_t cp = ((size_t)cl < body_cap - 1u) ? (size_t)cl : (body_cap - 1u);
                            memcpy(body_out, sep + 4, cp);
                            body_out[cp] = '\0';
                        }
                        if (out_reused) *out_reused = reused;
                        (void)k93_stream_pool_release(pool, pkey, s);
                        return 0;
                    }
                }
            }
        }

        if (stale_eof) {
            k93_stream_close(s);
            continue;
        }
        k93_stream_close(s);
        return -1;
    }
    return -1;
}

static void test_real_loopback_http_keepalive_reuse(void) {
    LoopbackServer srv;
    CHECK(loopback_server_start(&srv, true, 6) == 0, "started HTTP/1.1 keep-alive loopback server");
    srv.close_after_batch = true;

    pthread_t th;
    CHECK(pthread_create(&th, NULL, loopback_http_server_thread, &srv) == 0,
          "spawned HTTP/1.1 keep-alive server thread");

    K93StreamPool *pool = k93_stream_pool_create(6u, 30000u);
    CHECK(pool != NULL, "created HTTP keep-alive pool");

    char body[128];
    bool reused = false;

    /* Request 1: cold connect */
    CHECK(do_pooled_http_get(pool, srv.port, &reused, body, sizeof(body)) == 0, "HTTP req 1 succeeded");
    CHECK(reused == false, "HTTP req 1 used cold connection");
    CHECK(strcmp(body, "req=1;conn_req=1") == 0, "HTTP req 1 response exact");

    /* Requests 2..5: all reuse the SAME single TCP connection! */
    for (int i = 2; i <= 5; i++) {
        reused = false;
        CHECK(do_pooled_http_get(pool, srv.port, &reused, body, sizeof(body)) == 0,
              "HTTP keep-alive req 2..5 succeeded");
        CHECK(reused == true, "HTTP req 2..5 reused pooled keep-alive socket");
        char expected[64];
        snprintf(expected, sizeof(expected), "req=%d;conn_req=%d", i, i);
        CHECK(strcmp(body, expected) == 0, "HTTP keep-alive req 2..5 ran on same TCP connection");
    }

    /* Server closes socket after req 5; let FIN arrive, then req 6 detects stale & reconnects cleanly */
    sleep_ms(20);
    reused = true;
    CHECK(do_pooled_http_get(pool, srv.port, &reused, body, sizeof(body)) == 0,
          "HTTP req 6 recovered from server-closed idle socket");
    CHECK(reused == false, "HTTP req 6 reconnected on fresh socket after stale eviction");
    CHECK(strcmp(body, "req=6;conn_req=1") == 0, "HTTP req 6 served on second TCP connection");

    K93StreamPoolStats ps;
    k93_stream_pool_stats(pool, &ps);
    CHECK(ps.hits == 4u, "exact 4 keep-alive pool hits across 6 requests");

    pthread_mutex_lock(&srv.mu);
    srv.stop = true;
    int accepts = srv.accept_count;
    int reqs = srv.request_count;
    pthread_mutex_unlock(&srv.mu);

    pthread_join(th, NULL);
    close(srv.listen_fd);
    pthread_mutex_destroy(&srv.mu);
    k93_stream_pool_free(pool);

    CHECK(accepts == 2 && reqs == 6, "server saw exactly 2 TCP accepts for 6 HTTP requests");
}

/* =========================================================================
 * 7. Multi-Threaded Stress Test (Session Cache + Stream Pool)
 * ========================================================================= */

typedef struct {
    int tid;
    K93TLSSessionCache *cache;
    K93StreamPool *pool;
    int errors;
} StressCtx;

static void *stress_worker(void *arg) {
    StressCtx *ctx = (StressCtx *)arg;
    uint8_t blob[64];
    uint8_t out[64];

    for (int i = 0; i < 150; i++) {
        char key[64];
        snprintf(key, sizeof(key), "host-%d-%d:443", ctx->tid, i % 10);
        memset(blob, (int)((ctx->tid * 17 + i) & 0xFF), sizeof(blob));
        if (k93_tls_session_cache_put(ctx->cache, key, blob, sizeof(blob), 0u) != K93_STREAM_OK) {
            ctx->errors++;
        }
        size_t olen = 0u;
        int grc = k93_tls_session_cache_get(ctx->cache, key, out, sizeof(out), &olen);
        if (grc < 0) {
            ctx->errors++;
        }
        if ((i % 7) == 0) {
            (void)k93_tls_session_cache_prune_expired(ctx->cache);
        }
        if ((i % 19) == 0) {
            (void)k93_tls_session_cache_remove(ctx->cache, key);
        }
    }

    for (int i = 0; i < 25; i++) {
        char pkey[64];
        snprintf(pkey, sizeof(pkey), "0|peer-%d:80|0|default", i % 4);
        K93TLSStream *s = k93_stream_pool_acquire(ctx->pool, pkey);
        if (s) {
            (void)k93_stream_pool_release(ctx->pool, pkey, s);
        } else {
            K93TLSStream *ns = NULL;
            int peer = -1;
            if (make_stream_pair(&ns, &peer) == 0) {
                (void)k93_stream_pool_release(ctx->pool, pkey, ns);
                close(peer);
            } else {
                ctx->errors++;
            }
        }
        if ((i % 5) == 0) {
            (void)k93_stream_pool_prune_expired(ctx->pool);
        }
    }

    return NULL;
}

static void test_thread_safety_pool_and_session_cache(void) {
    K93TLSSessionCache *cache = k93_tls_session_cache_create(16u, 5u);
    K93StreamPool *pool = k93_stream_pool_create(6u, 5000u);
    CHECK(cache != NULL && pool != NULL, "created cache & pool for thread-safety stress test");

    pthread_t threads[4];
    StressCtx ctxs[4];
    for (int t = 0; t < 4; t++) {
        ctxs[t].tid = t;
        ctxs[t].cache = cache;
        ctxs[t].pool = pool;
        ctxs[t].errors = 0;
        CHECK(pthread_create(&threads[t], NULL, stress_worker, &ctxs[t]) == 0,
              "spawned stress thread");
    }
    int total_errs = 0;
    for (int t = 0; t < 4; t++) {
        pthread_join(threads[t], NULL);
        total_errs += ctxs[t].errors;
    }
    CHECK(total_errs == 0, "zero errors under 4-thread concurrent cache & pool stress");

    K93TLSSessionCacheStats cst;
    k93_tls_session_cache_stats(cache, &cst);
    CHECK(cst.entry_count <= cst.max_entries, "session cache stayed within max_entries bound");

    K93StreamPoolStats pst;
    k93_stream_pool_stats(pool, &pst);
    CHECK(pst.idle_count <= pst.max_idle, "stream pool stayed within max_idle bound");

    (void)k93_stream_pool_drain(pool);
    k93_stream_pool_stats(pool, &pst);
    CHECK(pst.idle_count == 0u, "stream pool empty after final drain");

    k93_stream_pool_free(pool);
    k93_tls_session_cache_free(cache);
}

/* =========================================================================
 * 8. v2.0.0 Code-Review Regressions (Global IO_ERROR Sink, Key Isolation)
 * ========================================================================= */

static void test_v200_review_regressions(void) {
    /* 1. Global telemetry sink receives IO_ERROR / CLOSE even when per-stream telemetry_cb == NULL */
    TelemetryCapture global_cap;
    memset(&global_cap, 0, sizeof(global_cap));
    k93_stream_set_global_telemetry_cb(capture_telemetry_cb, &global_cap);

    K93TLSStream *client = NULL;
    int peer = -1;
    CHECK(make_stream_pair(&client, &peer) == 0 && client != NULL,
          "create plain stream pair using global telemetry sink only");

    k93_stream_set_timeout(client, 50);

    /* Read with 50ms timeout while peer sends nothing -> triggers TIMEOUT cleanly */
    uint8_t rbuf[16];
    ssize_t rn = k93_stream_read(client, rbuf, sizeof(rbuf));
    CHECK(rn == K93_STREAM_ERR_TIMEOUT, "plain stream read times out cleanly");

    /* Close peer and write to trigger EPIPE -> IO_ERROR routed to global telemetry callback */
    close(peer);
    ssize_t wn = k93_stream_write(client, "trigger-epipe", 13u);
    CHECK(wn == K93_STREAM_ERR_IO, "write to closed peer returns IO error");
    CHECK(global_cap.count > 0 && global_cap.last.stage == K93_STREAM_STAGE_IO_ERROR &&
          global_cap.last.os_errno != 0 && global_cap.last.error_detail[0] != '\0',
          "global telemetry callback received IO_ERROR stage with thread-safe strerror_r detail");

    k93_stream_close(client);
    k93_stream_set_global_telemetry_cb(NULL, NULL);

    /* 2. Session key isolation across port, SNI, allow_self_signed, and auth tag */
    char k1[256], k2[256], k3[256];
    CHECK(k93_tls_session_make_key("api.example.com", 443u, "api.example.com", false, "auto|alpn=h2", k1, sizeof(k1)) == K93_STREAM_OK,
          "make_key h2");
    CHECK(k93_tls_session_make_key("api.example.com", 443u, "api.example.com", false, "auto|alpn=http/1.1", k2, sizeof(k2)) == K93_STREAM_OK,
          "make_key http/1.1");
    CHECK(k93_tls_session_make_key("api.example.com", 8443u, "api.example.com", false, "auto|alpn=h2", k3, sizeof(k3)) == K93_STREAM_OK,
          "make_key port 8443");
    CHECK(strcmp(k1, k2) != 0 && strcmp(k1, k3) != 0,
          "session keys isolate ALPN tags and ports");
}

int main(void) {
    test_wait_readable_and_io();
    test_starttls_upgrade_and_errors();
    test_telemetry_hooks_and_metrics();
    test_session_cache_storage_lru_ttl();
    test_stream_pool_lru_ttl_eviction_limits();
    test_real_loopback_http_keepalive_reuse();
    test_thread_safety_pool_and_session_cache();
    test_v200_review_regressions();

    printf("test_tls_keepalive: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
