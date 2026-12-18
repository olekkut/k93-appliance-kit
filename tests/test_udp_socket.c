#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net/K93UDPSocket.h"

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

/* =========================================================================
 * 1. Invalid Arguments, NULL Guards & Bounds Checks
 * ========================================================================= */

static void test_invalid_args(void) {
    /* NULL-safe config init and close */
    k93_udp_config_init(NULL, K93_UDP_FAMILY_IPV4);
    k93_udp_close(NULL);

    CHECK(k93_udp_open(NULL, NULL) == K93_UDP_ERR_INVALID_ARG, "open rejects NULL out_sock");

    K93UDPSocketConfig bad_cfg;
    k93_udp_config_init(&bad_cfg, K93_UDP_FAMILY_IPV4);
    bad_cfg.family = (K93UDPFamily)99;
    K93UDPSocket *s = (K93UDPSocket *)(uintptr_t)0x1;
    CHECK(k93_udp_open(&bad_cfg, &s) == K93_UDP_ERR_INVALID_ARG, "open rejects invalid family");
    CHECK(s == NULL, "open clears out_sock on error");

    /* NULL handle guards */
    CHECK(k93_udp_bind(NULL, "127.0.0.1", 0) == K93_UDP_ERR_INVALID_ARG, "bind rejects NULL sock");
    CHECK(k93_udp_connect(NULL, "127.0.0.1", 9999) == K93_UDP_ERR_INVALID_ARG, "connect rejects NULL sock");
    CHECK(k93_udp_disconnect(NULL) == K93_UDP_ERR_INVALID_ARG, "disconnect rejects NULL sock");
    CHECK(k93_udp_set_nonblocking(NULL, true) == K93_UDP_ERR_INVALID_ARG, "set_nonblocking rejects NULL");
    CHECK(k93_udp_set_reuse_addr(NULL, true) == K93_UDP_ERR_INVALID_ARG, "set_reuse_addr rejects NULL");
    CHECK(k93_udp_set_broadcast(NULL, true) == K93_UDP_ERR_INVALID_ARG, "set_broadcast rejects NULL");
    CHECK(k93_udp_set_ttl(NULL, 64) == K93_UDP_ERR_INVALID_ARG, "set_ttl rejects NULL");
    CHECK(k93_udp_set_multicast_ttl(NULL, 1) == K93_UDP_ERR_INVALID_ARG, "set_multicast_ttl rejects NULL");
    CHECK(k93_udp_set_multicast_loop(NULL, true) == K93_UDP_ERR_INVALID_ARG, "set_multicast_loop rejects NULL");
    CHECK(k93_udp_set_buffer_sizes(NULL, 4096u, 4096u) == K93_UDP_ERR_INVALID_ARG, "set_buffer_sizes rejects NULL");
    CHECK(k93_udp_join_multicast(NULL, "239.1.2.3", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "join_multicast rejects NULL");
    CHECK(k93_udp_leave_multicast(NULL, "239.1.2.3", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "leave_multicast rejects NULL");
    CHECK(k93_udp_wait_readable(NULL, 0) == K93_UDP_ERR_INVALID_ARG, "wait_readable rejects NULL");
    CHECK(k93_udp_wait_writable(NULL, 0) == K93_UDP_ERR_INVALID_ARG, "wait_writable rejects NULL");
    CHECK(k93_udp_sendto(NULL, "a", 1u, "127.0.0.1", 1234) == K93_UDP_ERR_INVALID_ARG, "sendto rejects NULL sock");
    CHECK(k93_udp_sendto_addr(NULL, "a", 1u, NULL) == K93_UDP_ERR_INVALID_ARG, "sendto_addr rejects NULL");
    CHECK(k93_udp_recvfrom(NULL, NULL, 0u, NULL, 0) == K93_UDP_ERR_INVALID_ARG, "recvfrom rejects NULL sock");
    CHECK(k93_udp_send(NULL, "a", 1u) == K93_UDP_ERR_INVALID_ARG, "send rejects NULL sock");
    CHECK(k93_udp_recv(NULL, NULL, 0u, 0) == K93_UDP_ERR_INVALID_ARG, "recv rejects NULL sock");
    CHECK(k93_udp_get_fd(NULL) == -1, "get_fd(NULL) == -1");
    CHECK(k93_udp_is_bound(NULL) == false, "is_bound(NULL) == false");
    CHECK(k93_udp_is_connected(NULL) == false, "is_connected(NULL) == false");
    CHECK(k93_udp_is_nonblocking(NULL) == false, "is_nonblocking(NULL) == false");
    CHECK(k93_udp_local_port(NULL) == 0u, "local_port(NULL) == 0");
    CHECK(k93_udp_last_errno(NULL) == 0, "last_errno(NULL) == 0");
    CHECK(strcmp(k93_udp_last_error(NULL), "") == 0, "last_error(NULL) == empty");

    /* Valid IPv4 socket argument bounds */
    CHECK(k93_udp_open(NULL, &s) == K93_UDP_OK && s != NULL, "default open creates IPv4 socket");
    CHECK(k93_udp_bind(s, "999.1.2.3", 0) == K93_UDP_ERR_INVALID_ARG, "bind rejects invalid IPv4 string");
    CHECK(k93_udp_bind(s, "::1", 0) == K93_UDP_ERR_INVALID_ARG, "IPv4 bind rejects IPv6 literal");
    CHECK(k93_udp_connect(s, NULL, 9999) == K93_UDP_ERR_INVALID_ARG, "connect rejects NULL host");
    CHECK(k93_udp_connect(s, "", 9999) == K93_UDP_ERR_INVALID_ARG, "connect rejects empty host");
    CHECK(k93_udp_connect(s, "127.0.0.1", 0) == K93_UDP_ERR_INVALID_ARG, "connect rejects port 0");
    CHECK(k93_udp_send(s, "hi", 2u) == K93_UDP_ERR_CONNECT, "send rejects unconnected socket");
    CHECK(k93_udp_sendto(s, NULL, 4u, "127.0.0.1", 9999) == K93_UDP_ERR_INVALID_ARG, "sendto rejects NULL data with len>0");
    CHECK(k93_udp_sendto(s, "a", 1u, "127.0.0.1", 0) == K93_UDP_ERR_INVALID_ARG, "sendto rejects port 0");
    CHECK(k93_udp_sendto(s, "a", 1u, "", 9999) == K93_UDP_ERR_INVALID_ARG, "sendto rejects empty dst_host");
    CHECK(k93_udp_recvfrom(s, NULL, 16u, NULL, 0) == K93_UDP_ERR_INVALID_ARG, "recvfrom rejects NULL buf with cap>0");

    K93UDPAddress v6_addr;
    memset(&v6_addr, 0, sizeof(v6_addr));
    v6_addr.family = K93_UDP_FAMILY_IPV6;
    snprintf(v6_addr.ip, sizeof(v6_addr.ip), "::1");
    v6_addr.port = 12345u;
    CHECK(k93_udp_sendto_addr(s, "x", 1u, &v6_addr) == K93_UDP_ERR_INVALID_ARG, "sendto_addr rejects family mismatch");

    CHECK(k93_udp_set_ttl(s, 0) == K93_UDP_ERR_INVALID_ARG, "set_ttl rejects 0");
    CHECK(k93_udp_set_ttl(s, -5) == K93_UDP_ERR_INVALID_ARG, "set_ttl rejects negative");
    CHECK(k93_udp_set_ttl(s, 256) == K93_UDP_ERR_INVALID_ARG, "set_ttl rejects >255");
    CHECK(k93_udp_set_multicast_ttl(s, -1) == K93_UDP_ERR_INVALID_ARG, "set_multicast_ttl rejects negative");
    CHECK(k93_udp_set_multicast_ttl(s, 256) == K93_UDP_ERR_INVALID_ARG, "set_multicast_ttl rejects >255");

    /* Non-multicast IPv4 rejected cleanly */
    CHECK(k93_udp_join_multicast(s, "127.0.0.1", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "join rejects loopback as multicast");
    CHECK(k93_udp_join_multicast(s, "192.0.2.1", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "join rejects unicast as multicast");
    CHECK(k93_udp_join_multicast(s, "not-an-ip", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "join rejects malformed group");
    CHECK(k93_udp_join_multicast(s, "239.255.1.1", "bad-iface", 0u) == K93_UDP_ERR_INVALID_ARG, "join rejects bad iface");
    CHECK(k93_udp_leave_multicast(s, "10.0.0.1", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "leave rejects unicast");

    /* Address resolver checks */
    K93UDPAddress resolved;
    CHECK(k93_udp_resolve_address(NULL, 80, K93_UDP_FAMILY_IPV4, &resolved) == K93_UDP_ERR_INVALID_ARG, "resolve rejects NULL host");
    CHECK(k93_udp_resolve_address("127.0.0.1", 8080, K93_UDP_FAMILY_IPV4, NULL) == K93_UDP_ERR_INVALID_ARG, "resolve rejects NULL out");
    CHECK(k93_udp_resolve_address("127.0.0.1", 8080, K93_UDP_FAMILY_IPV4, &resolved) == K93_UDP_OK, "resolve numeric IPv4");
    CHECK(resolved.family == K93_UDP_FAMILY_IPV4 && strcmp(resolved.ip, "127.0.0.1") == 0 && resolved.port == 8080u,
          "resolve numeric IPv4 fields");
    CHECK(k93_udp_resolve_address("::1", 9090, K93_UDP_FAMILY_IPV6, &resolved) == K93_UDP_OK, "resolve numeric IPv6");
    CHECK(resolved.family == K93_UDP_FAMILY_IPV6 && strcmp(resolved.ip, "::1") == 0 && resolved.port == 9090u,
          "resolve numeric IPv6 fields");

    k93_udp_close(s);
}

/* =========================================================================
 * 2. IPv4 Loopback Unconnected Send/Recv & Non-Blocking Poll Timeout
 * ========================================================================= */

static void test_ipv4_unconnected_loopback(void) {
    K93UDPSocketConfig cfg;
    k93_udp_config_init(&cfg, K93_UDP_FAMILY_IPV4);

    K93UDPSocket *rx = NULL;
    K93UDPSocket *tx = NULL;
    CHECK(k93_udp_open(&cfg, &rx) == K93_UDP_OK && rx != NULL, "open IPv4 rx");
    CHECK(k93_udp_open(&cfg, &tx) == K93_UDP_OK && tx != NULL, "open IPv4 tx");

    CHECK(k93_udp_get_fd(rx) >= 0, "rx fd valid");
    CHECK(k93_udp_get_family(rx) == K93_UDP_FAMILY_IPV4, "rx family IPv4");
    CHECK(k93_udp_is_nonblocking(rx) == true, "rx defaults to non-blocking");
    CHECK(k93_udp_is_bound(rx) == false, "rx not bound yet");

    CHECK(k93_udp_bind(rx, "127.0.0.1", 0u) == K93_UDP_OK, "bind rx to 127.0.0.1:0");
    CHECK(k93_udp_bind(tx, "127.0.0.1", 0u) == K93_UDP_OK, "bind tx to 127.0.0.1:0");
    CHECK(k93_udp_is_bound(rx) == true, "rx marked bound");

    uint16_t rx_port = k93_udp_local_port(rx);
    uint16_t tx_port = k93_udp_local_port(tx);
    CHECK(rx_port > 0u && tx_port > 0u && rx_port != tx_port, "distinct ephemeral ports bound");

    K93UDPAddress local_addr;
    CHECK(k93_udp_local_address(rx, &local_addr) == K93_UDP_OK, "query rx local address");
    CHECK(local_addr.family == K93_UDP_FAMILY_IPV4 && strcmp(local_addr.ip, "127.0.0.1") == 0 && local_addr.port == rx_port,
          "rx local address matches 127.0.0.1:rx_port");

    /* Non-blocking poll timeout & WOULD_BLOCK checks */
    CHECK(k93_udp_wait_readable(rx, 0) == 0, "immediate poll on empty rx returns 0");
    CHECK(k93_udp_wait_readable(rx, 25) == 0, "25ms poll timeout on empty rx returns 0");
    CHECK(k93_udp_wait_writable(tx, 50) == 1, "tx socket is writable");

    uint8_t buf[512];
    K93UDPAddress src;
    CHECK(k93_udp_recvfrom(rx, buf, sizeof(buf), &src, 0) == K93_UDP_ERR_WOULD_BLOCK,
          "immediate recvfrom returns WOULD_BLOCK");
    CHECK(k93_udp_recvfrom(rx, buf, sizeof(buf), &src, 25) == K93_UDP_ERR_TIMEOUT,
          "timed recvfrom returns TIMEOUT");

    /* Send datagram and verify sender metadata + exact payload */
    const char *msg = "K93ApplianceKit-UDP-v2.0.0-loopback";
    size_t msg_len = strlen(msg);
    CHECK(k93_udp_sendto(tx, msg, msg_len, "127.0.0.1", rx_port) == (ssize_t)msg_len,
          "sendto full payload");
    CHECK(k93_udp_wait_readable(rx, 200) == 1, "rx becomes readable");

    memset(buf, 0, sizeof(buf));
    memset(&src, 0, sizeof(src));
    ssize_t got = k93_udp_recvfrom(rx, buf, sizeof(buf), &src, 200);
    CHECK(got == (ssize_t)msg_len, "recvfrom byte count matches");
    CHECK(memcmp(buf, msg, msg_len) == 0, "recvfrom payload matches");
    CHECK(src.family == K93_UDP_FAMILY_IPV4 && strcmp(src.ip, "127.0.0.1") == 0 && src.port == tx_port,
          "recvfrom populates sender IPv4 and port");

    /* Reply via k93_udp_sendto_addr using discovered sender address */
    const char *reply = "PONG-93";
    CHECK(k93_udp_sendto_addr(rx, reply, strlen(reply), &src) == (ssize_t)strlen(reply),
          "sendto_addr reply succeeds");
    memset(buf, 0, sizeof(buf));
    K93UDPAddress reply_src;
    ssize_t rgot = k93_udp_recvfrom(tx, buf, sizeof(buf), &reply_src, 200);
    CHECK(rgot == (ssize_t)strlen(reply) && memcmp(buf, reply, strlen(reply)) == 0,
          "tx receives reply payload");
    CHECK(reply_src.port == rx_port, "reply sender port matches rx_port");

    /* Zero-length datagram roundtrip */
    CHECK(k93_udp_sendto(tx, NULL, 0u, "127.0.0.1", rx_port) == 0, "send zero-byte datagram");
    CHECK(k93_udp_recvfrom(rx, buf, sizeof(buf), &src, 200) == 0, "recv zero-byte datagram");

    /* Binary 0x00..0xFF payload integrity */
    uint8_t bin_tx[256];
    uint8_t bin_rx[256];
    for (size_t i = 0u; i < 256u; i++) {
        bin_tx[i] = (uint8_t)i;
    }
    CHECK(k93_udp_sendto(tx, bin_tx, sizeof(bin_tx), "127.0.0.1", rx_port) == 256,
          "send 256-byte binary datagram");
    memset(bin_rx, 0, sizeof(bin_rx));
    CHECK(k93_udp_recvfrom(rx, bin_rx, sizeof(bin_rx), NULL, 200) == 256,
          "recv 256-byte binary datagram");
    CHECK(memcmp(bin_tx, bin_rx, sizeof(bin_tx)) == 0, "binary datagram byte-exact");

    /* Blocking socket still honors timeout_ms == 0 (WOULD_BLOCK) and timeout_ms > 0 (TIMEOUT) */
    CHECK(k93_udp_set_nonblocking(rx, false) == K93_UDP_OK, "switch rx to blocking");
    CHECK(k93_udp_recvfrom(rx, buf, sizeof(buf), NULL, 0) == K93_UDP_ERR_WOULD_BLOCK,
          "blocking socket recvfrom(timeout=0) returns WOULD_BLOCK");
    CHECK(k93_udp_recvfrom(rx, buf, sizeof(buf), NULL, 20) == K93_UDP_ERR_TIMEOUT,
          "blocking socket recvfrom(timeout=20) returns TIMEOUT");
    CHECK(k93_udp_set_nonblocking(rx, true) == K93_UDP_OK, "restore rx to non-blocking");

    k93_udp_close(tx);
    k93_udp_close(rx);
}

/* =========================================================================
 * 3. Connected UDP Send/Recv & Disconnect
 * ========================================================================= */

static void test_ipv4_connected_and_disconnect(void) {
    K93UDPSocket *rx1 = NULL;
    K93UDPSocket *rx2 = NULL;
    K93UDPSocket *tx = NULL;

    CHECK(k93_udp_open(NULL, &rx1) == K93_UDP_OK, "open rx1");
    CHECK(k93_udp_open(NULL, &rx2) == K93_UDP_OK, "open rx2");
    CHECK(k93_udp_open(NULL, &tx) == K93_UDP_OK, "open tx");
    CHECK(k93_udp_bind(rx1, "127.0.0.1", 0u) == K93_UDP_OK, "bind rx1");
    CHECK(k93_udp_bind(rx2, "127.0.0.1", 0u) == K93_UDP_OK, "bind rx2");

    uint16_t port1 = k93_udp_local_port(rx1);
    uint16_t port2 = k93_udp_local_port(rx2);

    CHECK(k93_udp_connect(tx, "127.0.0.1", port1) == K93_UDP_OK, "connect tx to rx1");
    CHECK(k93_udp_is_connected(tx) == true, "tx reports connected");

    const char *cmsg = "connected-udp-frame";
    CHECK(k93_udp_send(tx, cmsg, strlen(cmsg)) == (ssize_t)strlen(cmsg), "connected send succeeds");

    char buf[128];
    memset(buf, 0, sizeof(buf));
    CHECK(k93_udp_recv(rx1, buf, sizeof(buf), 200) == (ssize_t)strlen(cmsg), "rx1 receives connected frame");
    CHECK(memcmp(buf, cmsg, strlen(cmsg)) == 0, "connected payload matches");

    /* Disconnect and verify unconnected sendto to a different peer works */
    CHECK(k93_udp_disconnect(tx) == K93_UDP_OK, "disconnect tx");
    CHECK(k93_udp_is_connected(tx) == false, "tx reports disconnected");
    CHECK(k93_udp_disconnect(tx) == K93_UDP_OK, "second disconnect is idempotent");
    CHECK(k93_udp_send(tx, "x", 1u) == K93_UDP_ERR_CONNECT, "send after disconnect returns ERR_CONNECT");

    const char *umsg = "after-disconnect-to-rx2";
    CHECK(k93_udp_sendto(tx, umsg, strlen(umsg), "127.0.0.1", port2) == (ssize_t)strlen(umsg),
          "sendto rx2 after disconnect");
    memset(buf, 0, sizeof(buf));
    CHECK(k93_udp_recv(rx2, buf, sizeof(buf), 200) == (ssize_t)strlen(umsg), "rx2 receives post-disconnect frame");
    CHECK(memcmp(buf, umsg, strlen(umsg)) == 0, "post-disconnect payload matches");

    k93_udp_close(tx);
    k93_udp_close(rx2);
    k93_udp_close(rx1);
}

/* =========================================================================
 * 4. Socket Option Helpers & Multicast Membership
 * ========================================================================= */

static void test_socket_options_and_multicast(void) {
    K93UDPSocket *s = NULL;
    CHECK(k93_udp_open(NULL, &s) == K93_UDP_OK && s != NULL, "open option test socket");

    int fd = k93_udp_get_fd(s);
    CHECK((fcntl(fd, F_GETFL, 0) & O_NONBLOCK) != 0, "O_NONBLOCK active by default");

    CHECK(k93_udp_set_nonblocking(s, false) == K93_UDP_OK, "disable nonblocking");
    CHECK(k93_udp_is_nonblocking(s) == false, "is_nonblocking false");
    CHECK((fcntl(fd, F_GETFL, 0) & O_NONBLOCK) == 0, "O_NONBLOCK cleared in kernel");

    CHECK(k93_udp_set_nonblocking(s, true) == K93_UDP_OK, "re-enable nonblocking");
    CHECK(k93_udp_is_nonblocking(s) == true, "is_nonblocking true");
    CHECK((fcntl(fd, F_GETFL, 0) & O_NONBLOCK) != 0, "O_NONBLOCK restored in kernel");

    CHECK(k93_udp_set_reuse_addr(s, false) == K93_UDP_OK, "disable SO_REUSEADDR");
    CHECK(k93_udp_set_reuse_addr(s, true) == K93_UDP_OK, "enable SO_REUSEADDR");
    int opt_val = 0;
    socklen_t opt_len = (socklen_t)sizeof(opt_val);
    CHECK(getsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt_val, &opt_len) == 0 && opt_val != 0,
          "SO_REUSEADDR verified via getsockopt");

    CHECK(k93_udp_set_broadcast(s, true) == K93_UDP_OK, "enable SO_BROADCAST");
    opt_val = 0;
    opt_len = (socklen_t)sizeof(opt_val);
    CHECK(getsockopt(fd, SOL_SOCKET, SO_BROADCAST, &opt_val, &opt_len) == 0 && opt_val != 0,
          "SO_BROADCAST verified via getsockopt");
    CHECK(k93_udp_set_broadcast(s, false) == K93_UDP_OK, "disable SO_BROADCAST");

    CHECK(k93_udp_set_ttl(s, 32) == K93_UDP_OK, "set IPv4 TTL=32");
    opt_val = 0;
    opt_len = (socklen_t)sizeof(opt_val);
    CHECK(getsockopt(fd, IPPROTO_IP, IP_TTL, &opt_val, &opt_len) == 0 && opt_val == 32,
          "IP_TTL verified via getsockopt");

    CHECK(k93_udp_set_multicast_ttl(s, 0) == K93_UDP_OK, "set multicast TTL=0");
    CHECK(k93_udp_set_multicast_ttl(s, 2) == K93_UDP_OK, "set multicast TTL=2");
    CHECK(k93_udp_set_multicast_loop(s, true) == K93_UDP_OK, "enable multicast loop");
    CHECK(k93_udp_set_multicast_loop(s, false) == K93_UDP_OK, "disable multicast loop");
    CHECK(k93_udp_set_buffer_sizes(s, 65536u, 65536u) == K93_UDP_OK, "set rcvbuf/sndbuf 64KB");

    /* Attempt IPv4 multicast join/leave on loopback (skip only if sandbox lacks multicast route). */
    int jrc = k93_udp_join_multicast(s, "239.255.93.93", "127.0.0.1", 0u);
    if (jrc == K93_UDP_OK) {
        CHECK(k93_udp_leave_multicast(s, "239.255.93.93", "127.0.0.1", 0u) == K93_UDP_OK,
              "IPv4 multicast leave succeeds after join");
    } else {
        CHECK(jrc == K93_UDP_ERR_MULTICAST && k93_udp_last_errno(s) != 0,
              "IPv4 multicast join error records errno cleanly");
    }

    k93_udp_close(s);

    /* Config-driven open with broadcast + buffers */
    K93UDPSocketConfig cfg;
    k93_udp_config_init(&cfg, K93_UDP_FAMILY_IPV4);
    cfg.broadcast = true;
    cfg.rcvbuf_bytes = 32768u;
    cfg.sndbuf_bytes = 32768u;
    CHECK(k93_udp_open(&cfg, &s) == K93_UDP_OK && s != NULL, "open with broadcast+buffer config");
    k93_udp_close(s);
}

/* =========================================================================
 * 5. IPv6 Loopback & Validation
 * ========================================================================= */

static void test_ipv6_loopback(void) {
    K93UDPSocketConfig cfg;
    k93_udp_config_init(&cfg, K93_UDP_FAMILY_IPV6);

    K93UDPSocket *rx = NULL;
    int rc = k93_udp_open(&cfg, &rx);
    if (rc != K93_UDP_OK || !rx) {
        /* Host container has IPv6 disabled in kernel; do not fail spuriously. */
        return;
    }

    CHECK(k93_udp_get_family(rx) == K93_UDP_FAMILY_IPV6, "IPv6 family reported");
    CHECK(k93_udp_set_broadcast(rx, true) == K93_UDP_ERR_UNSUPPORTED, "SO_BROADCAST unsupported on IPv6");
    CHECK(k93_udp_set_ttl(rx, 16) == K93_UDP_OK, "IPv6 unicast hop limit");
    CHECK(k93_udp_set_multicast_ttl(rx, 1) == K93_UDP_OK, "IPv6 multicast hop limit");
    CHECK(k93_udp_set_multicast_loop(rx, true) == K93_UDP_OK, "IPv6 multicast loop");
    CHECK(k93_udp_join_multicast(rx, "::1", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "IPv6 join rejects ::1");
    CHECK(k93_udp_join_multicast(rx, "fe80::1", NULL, 0u) == K93_UDP_ERR_INVALID_ARG, "IPv6 join rejects fe80::1");

    if (k93_udp_bind(rx, "::1", 0u) == K93_UDP_OK) {
        K93UDPSocket *tx = NULL;
        CHECK(k93_udp_open(&cfg, &tx) == K93_UDP_OK && tx != NULL, "open IPv6 tx");
        CHECK(k93_udp_bind(tx, "::1", 0u) == K93_UDP_OK, "bind IPv6 tx");

        uint16_t rx_port = k93_udp_local_port(rx);
        uint16_t tx_port = k93_udp_local_port(tx);
        CHECK(rx_port > 0u && tx_port > 0u, "IPv6 ephemeral ports bound");

        const char *v6msg = "ipv6-loopback-ok";
        CHECK(k93_udp_sendto(tx, v6msg, strlen(v6msg), "::1", rx_port) == (ssize_t)strlen(v6msg),
              "IPv6 loopback sendto");

        char buf[64];
        memset(buf, 0, sizeof(buf));
        K93UDPAddress src;
        ssize_t n = k93_udp_recvfrom(rx, buf, sizeof(buf), &src, 200);
        CHECK(n == (ssize_t)strlen(v6msg) && memcmp(buf, v6msg, strlen(v6msg)) == 0,
              "IPv6 loopback recvfrom payload matches");
        CHECK(src.family == K93_UDP_FAMILY_IPV6 && strcmp(src.ip, "::1") == 0 && src.port == tx_port,
              "IPv6 sender address matches ::1:tx_port");

        k93_udp_close(tx);
    }

    k93_udp_close(rx);
}

/* =========================================================================
 * 6. Wake-on-LAN MAC Parser, Magic Packet Validation & Loopback Sender
 * ========================================================================= */

static void test_wol_parser_packet_and_send(void) {
    uint8_t mac[K93_UDP_WOL_MAC_LEN];
    const uint8_t expected_mac[K93_UDP_WOL_MAC_LEN] = {0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0x11u};

    /* Valid MAC string formats */
    CHECK(k93_udp_parse_mac("AA:BB:CC:DD:EE:11", mac) == K93_UDP_OK && memcmp(mac, expected_mac, 6u) == 0,
          "parse colon uppercase MAC");
    CHECK(k93_udp_parse_mac("aa:bb:cc:dd:ee:11", mac) == K93_UDP_OK && memcmp(mac, expected_mac, 6u) == 0,
          "parse colon lowercase MAC");
    CHECK(k93_udp_parse_mac("aA-bB-Cc-dD-Ee-11", mac) == K93_UDP_OK && memcmp(mac, expected_mac, 6u) == 0,
          "parse dash mixed-case MAC");
    CHECK(k93_udp_parse_mac("aabb.ccdd.ee11", mac) == K93_UDP_OK && memcmp(mac, expected_mac, 6u) == 0,
          "parse Cisco dotted MAC");
    CHECK(k93_udp_parse_mac("AABBCCDDEE11", mac) == K93_UDP_OK && memcmp(mac, expected_mac, 6u) == 0,
          "parse bare 12-hex MAC");

    /* Format MAC */
    char formatted[32];
    CHECK(k93_udp_format_mac(expected_mac, formatted, sizeof(formatted)) == K93_UDP_OK, "format MAC");
    CHECK(strcmp(formatted, "AA:BB:CC:DD:EE:11") == 0, "formatted MAC matches uppercase colon form");
    CHECK(k93_udp_format_mac(expected_mac, formatted, 17u) == K93_UDP_ERR_INVALID_ARG,
          "format MAC rejects out_cap < 18");
    CHECK(k93_udp_format_mac(NULL, formatted, sizeof(formatted)) == K93_UDP_ERR_INVALID_ARG,
          "format MAC rejects NULL mac");
    CHECK(k93_udp_format_mac(expected_mac, NULL, sizeof(formatted)) == K93_UDP_ERR_INVALID_ARG,
          "format MAC rejects NULL out_str");

    /* MAC parser edge cases and rejections (must NOT clobber out_mac on failure) */
    const uint8_t sentinel[K93_UDP_WOL_MAC_LEN] = {0x12u, 0x34u, 0x56u, 0x78u, 0x9Au, 0xBCu};
    const char *invalid_macs[] = {
        NULL,
        "",
        "00:00:00:00:00:00",
        "00-00-00-00-00-00",
        "0000.0000.0000",
        "000000000000",
        "FF:FF:FF:FF:FF:FF",
        "ff-ff-ff-ff-ff-ff",
        "ffff.ffff.ffff",
        "ffffffffffff",
        "AA:BB-CC:DD:EE:11",
        "AA-BB:CC-DD-EE-11",
        "AA:BB:CC:DD:EE",
        "AA:BB:CC:DD:EE:11:22",
        "AA:BB:CC:DD:EE:GG",
        " AA:BB:CC:DD:EE:11",
        "AA:BB:CC:DD:EE:11 ",
        "AA.BB.CC.DD.EE.11",
        "AABB.CCDD.EE.1",
        "AABBCCDDEE1",
        "AABBCCDDEE112"
    };
    for (size_t i = 0u; i < sizeof(invalid_macs) / sizeof(invalid_macs[0]); i++) {
        memcpy(mac, sentinel, sizeof(mac));
        CHECK(k93_udp_parse_mac(invalid_macs[i], mac) == K93_UDP_ERR_INVALID_ARG,
              "reject invalid/broadcast/zero MAC string");
        CHECK(memcmp(mac, sentinel, sizeof(mac)) == 0,
              "failed parse_mac preserves caller buffer");
    }
    CHECK(k93_udp_parse_mac("AA:BB:CC:DD:EE:11", NULL) == K93_UDP_ERR_INVALID_ARG,
          "parse_mac rejects NULL out_mac");

    /* Magic packet format validation: 6x 0xFF + 16x MAC = 102 bytes */
    uint8_t pkt[K93_UDP_WOL_PACKET_LEN];
    memset(pkt, 0, sizeof(pkt));
    CHECK(k93_udp_build_wol_packet(expected_mac, pkt) == K93_UDP_OK, "build WOL packet from raw MAC");

    bool header_ok = true;
    for (size_t i = 0u; i < 6u; i++) {
        if (pkt[i] != 0xFFu) header_ok = false;
    }
    CHECK(header_ok, "WOL header is 6x 0xFF");

    bool reps_ok = true;
    for (size_t rep = 0u; rep < 16u; rep++) {
        if (memcmp(pkt + 6u + rep * 6u, expected_mac, 6u) != 0) {
            reps_ok = false;
            break;
        }
    }
    CHECK(reps_ok, "WOL body contains 16 exact repetitions of target MAC");

    uint8_t pkt_str[K93_UDP_WOL_PACKET_LEN];
    CHECK(k93_udp_build_wol_packet_from_str("aa-bb-cc-dd-ee-11", pkt_str) == K93_UDP_OK,
          "build WOL packet from string");
    CHECK(memcmp(pkt, pkt_str, sizeof(pkt)) == 0, "WOL string builder matches raw builder");

    const uint8_t zero_mac[6] = {0, 0, 0, 0, 0, 0};
    const uint8_t bcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(k93_udp_build_wol_packet(NULL, pkt) == K93_UDP_ERR_INVALID_ARG, "build WOL rejects NULL mac");
    CHECK(k93_udp_build_wol_packet(expected_mac, NULL) == K93_UDP_ERR_INVALID_ARG, "build WOL rejects NULL out");
    CHECK(k93_udp_build_wol_packet(zero_mac, pkt) == K93_UDP_ERR_INVALID_ARG, "build WOL rejects all-zero MAC");
    CHECK(k93_udp_build_wol_packet(bcast_mac, pkt) == K93_UDP_ERR_INVALID_ARG, "build WOL rejects all-FF MAC");
    CHECK(k93_udp_build_wol_packet_from_str("00:00:00:00:00:00", pkt) == K93_UDP_ERR_INVALID_ARG,
          "build WOL from string rejects all-zero MAC");

    /* End-to-end WOL UDP transmission test over loopback */
    K93UDPSocket *rx = NULL;
    CHECK(k93_udp_open(NULL, &rx) == K93_UDP_OK && rx != NULL, "open WOL loopback receiver");
    CHECK(k93_udp_bind(rx, "127.0.0.1", 0u) == K93_UDP_OK, "bind WOL loopback receiver");
    uint16_t wol_port = k93_udp_local_port(rx);

    CHECK(k93_udp_send_wol("AA:BB:CC:DD:EE:11", "127.0.0.1", wol_port) == K93_UDP_OK,
          "k93_udp_send_wol transmits to loopback");

    uint8_t rx_pkt[256];
    K93UDPAddress src;
    ssize_t n = k93_udp_recvfrom(rx, rx_pkt, sizeof(rx_pkt), &src, 200);
    CHECK(n == (ssize_t)K93_UDP_WOL_PACKET_LEN, "received WOL datagram is exactly 102 bytes");
    CHECK(memcmp(rx_pkt, pkt, K93_UDP_WOL_PACKET_LEN) == 0,
          "received WOL datagram matches expected magic packet byte-for-byte");

    /* Invalid send_wol arguments */
    CHECK(k93_udp_send_wol("00:00:00:00:00:00", "127.0.0.1", wol_port) == K93_UDP_ERR_INVALID_ARG,
          "send_wol rejects all-zero MAC");
    CHECK(k93_udp_send_wol("AA:BB:CC:DD:EE:11", "0.0.0.0", wol_port) == K93_UDP_ERR_INVALID_ARG,
          "send_wol rejects 0.0.0.0 target IP");
    CHECK(k93_udp_send_wol("AA:BB:CC:DD:EE:11", "not-an-ip", wol_port) == K93_UDP_ERR_INVALID_ARG,
          "send_wol rejects invalid target IP");
    CHECK(k93_udp_send_wol("AA:BB:CC:DD:EE:11", "::1", wol_port) == K93_UDP_ERR_INVALID_ARG,
          "send_wol rejects IPv6 target IP");

    k93_udp_close(rx);
}

/* =========================================================================
 * 7. v2.0.0 Code-Review Regressions (Negative Poll Timeout, IPv6 Disconnect,
 *    Aliased WOL Builder, Unterminated K93UDPAddress.ip)
 * ========================================================================= */

static void test_v200_review_regressions(void) {
    /* 1. timeout_ms = -2 normalized to -1 (no EINVAL on Darwin poll) */
    K93UDPSocket *rx = NULL, *tx = NULL;
    CHECK(k93_udp_open(NULL, &rx) == K93_UDP_OK && rx != NULL, "reg open rx");
    CHECK(k93_udp_open(NULL, &tx) == K93_UDP_OK && tx != NULL, "reg open tx");
    CHECK(k93_udp_bind(rx, "127.0.0.1", 0u) == K93_UDP_OK, "reg bind rx");
    uint16_t rx_port = k93_udp_local_port(rx);

    const char *msg = "neg-timeout-ok";
    CHECK(k93_udp_sendto(tx, msg, strlen(msg), "127.0.0.1", rx_port) == (ssize_t)strlen(msg),
          "send packet before negative-timeout poll");
    CHECK(k93_udp_wait_readable(rx, -2) == 1, "wait_readable normalizes timeout_ms=-2 cleanly");
    char rbuf[32];
    K93UDPAddress src;
    CHECK(k93_udp_recvfrom(rx, rbuf, sizeof(rbuf), &src, -42) == (ssize_t)strlen(msg) &&
          memcmp(rbuf, msg, strlen(msg)) == 0,
          "recvfrom normalizes timeout_ms=-42 cleanly");

    /* 2. Unterminated K93UDPAddress.ip rejected safely without OOB read */
    K93UDPAddress bad_addr;
    bad_addr.family = K93_UDP_FAMILY_IPV4;
    memset(bad_addr.ip, '1', sizeof(bad_addr.ip));
    bad_addr.port = rx_port;
    CHECK(k93_udp_sendto_addr(tx, "x", 1u, &bad_addr) == K93_UDP_ERR_INVALID_ARG,
          "sendto_addr rejects unterminated K93UDPAddress.ip");

    k93_udp_close(tx);
    k93_udp_close(rx);

    /* 3. Aliased k93_udp_build_wol_packet(buf, buf) overlap safety */
    uint8_t alias_pkt[K93_UDP_WOL_PACKET_LEN];
    const uint8_t mac[6] = { 0x10u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u };
    memset(alias_pkt, 0, sizeof(alias_pkt));
    memcpy(alias_pkt, mac, 6u);
    CHECK(k93_udp_build_wol_packet(alias_pkt, alias_pkt) == K93_UDP_OK, "aliased build_wol_packet ok");
    uint8_t ref_pkt[K93_UDP_WOL_PACKET_LEN];
    CHECK(k93_udp_build_wol_packet(mac, ref_pkt) == K93_UDP_OK, "ref build_wol_packet ok");
    CHECK(memcmp(alias_pkt, ref_pkt, sizeof(alias_pkt)) == 0, "aliased build_wol_packet matches reference");

    /* 4. IPv6 connect + disconnect (sockaddr_storage sizing + local_port refresh) */
    K93UDPSocketConfig v6cfg;
    k93_udp_config_init(&v6cfg, K93_UDP_FAMILY_IPV6);
    K93UDPSocket *v6a = NULL, *v6b = NULL;
    if (k93_udp_open(&v6cfg, &v6a) == K93_UDP_OK && v6a != NULL) {
        if (k93_udp_bind(v6a, "::1", 0u) == K93_UDP_OK &&
            k93_udp_open(&v6cfg, &v6b) == K93_UDP_OK && v6b != NULL &&
            k93_udp_bind(v6b, "::1", 0u) == K93_UDP_OK) {
            uint16_t p_a = k93_udp_local_port(v6a);
            CHECK(k93_udp_connect(v6b, "::1", p_a) == K93_UDP_OK && k93_udp_is_connected(v6b),
                  "IPv6 connect ok");
            CHECK(k93_udp_disconnect(v6b) == K93_UDP_OK && !k93_udp_is_connected(v6b),
                  "IPv6 disconnect succeeds cleanly");
            K93UDPAddress la;
            CHECK(k93_udp_local_address(v6b, &la) == K93_UDP_OK &&
                  k93_udp_local_port(v6b) == la.port,
                  "IPv6 local port accurately matches getsockname after disconnect");
            CHECK(k93_udp_sendto(v6b, "v6post", 6u, "::1", p_a) == 6,
                  "IPv6 socket can sendto after disconnect");
        }
        k93_udp_close(v6b);
        k93_udp_close(v6a);
    }
}

int main(void) {
    test_invalid_args();
    test_ipv4_unconnected_loopback();
    test_ipv4_connected_and_disconnect();
    test_socket_options_and_multicast();
    test_ipv6_loopback();
    test_wol_parser_packet_and_send();
    test_v200_review_regressions();

    printf("test_udp_socket: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
