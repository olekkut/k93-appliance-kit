#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#endif

#include "net/K93UDPSocket.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef IPV6_JOIN_GROUP
#ifdef IPV6_ADD_MEMBERSHIP
#define IPV6_JOIN_GROUP IPV6_ADD_MEMBERSHIP
#endif
#endif

#ifndef IPV6_LEAVE_GROUP
#ifdef IPV6_DROP_MEMBERSHIP
#define IPV6_LEAVE_GROUP IPV6_DROP_MEMBERSHIP
#endif
#endif

struct K93UDPSocket {
    int fd;
    K93UDPFamily family;
    bool non_blocking;
    bool bound;
    bool connected;
    uint16_t local_port;
    K93UDPAddress peer_addr;
    int last_errno;
    char last_error[160];
};

static uint64_t k93_udp_now_ms(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0 || tv.tv_sec < 0) {
        return 0u;
    }
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static void k93_udp_clear_err(K93UDPSocket *sock) {
    if (!sock) return;
    sock->last_errno = 0;
    sock->last_error[0] = '\0';
}

static void k93_udp_set_err(K93UDPSocket *sock, int err_num, const char *ctx) {
    if (!sock) return;
    sock->last_errno = err_num;
    if (ctx && err_num != 0) {
        snprintf(sock->last_error, sizeof(sock->last_error), "%s (errno=%d)", ctx, err_num);
    } else if (ctx) {
        snprintf(sock->last_error, sizeof(sock->last_error), "%s", ctx);
    } else {
        sock->last_error[0] = '\0';
    }
}

static int k93_udp_af_for_family(K93UDPFamily family) {
    if (family == K93_UDP_FAMILY_IPV4) return AF_INET;
    if (family == K93_UDP_FAMILY_IPV6) return AF_INET6;
    return -1;
}

static int k93_udp_sockaddr_to_address(const struct sockaddr_storage *ss,
                                       socklen_t ss_len,
                                       K93UDPAddress *out_addr) {
    if (!ss || !out_addr) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    memset(out_addr, 0, sizeof(*out_addr));

    if (ss->ss_family == AF_INET) {
        if ((size_t)ss_len < sizeof(struct sockaddr_in)) {
            return K93_UDP_ERR_IO;
        }
        struct sockaddr_in sin;
        memcpy(&sin, ss, sizeof(sin));
        if (!inet_ntop(AF_INET, &sin.sin_addr, out_addr->ip, (socklen_t)sizeof(out_addr->ip))) {
            return K93_UDP_ERR_IO;
        }
        out_addr->family = K93_UDP_FAMILY_IPV4;
        out_addr->port = ntohs(sin.sin_port);
        out_addr->scope_id = 0u;
        return K93_UDP_OK;
    }

    if (ss->ss_family == AF_INET6) {
        if ((size_t)ss_len < sizeof(struct sockaddr_in6)) {
            return K93_UDP_ERR_IO;
        }
        struct sockaddr_in6 sin6;
        memcpy(&sin6, ss, sizeof(sin6));
        if (!inet_ntop(AF_INET6, &sin6.sin6_addr, out_addr->ip, (socklen_t)sizeof(out_addr->ip))) {
            return K93_UDP_ERR_IO;
        }
        out_addr->family = K93_UDP_FAMILY_IPV6;
        out_addr->port = ntohs(sin6.sin6_port);
        out_addr->scope_id = (uint32_t)sin6.sin6_scope_id;
        return K93_UDP_OK;
    }

    return K93_UDP_ERR_UNSUPPORTED;
}

static int k93_udp_address_to_sockaddr(const K93UDPAddress *addr,
                                       struct sockaddr_storage *out_ss,
                                       socklen_t *out_len) {
    if (!addr || !out_ss || !out_len || addr->ip[0] == '\0' ||
        !memchr(addr->ip, '\0', sizeof(addr->ip))) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    memset(out_ss, 0, sizeof(*out_ss));

    if (addr->family == K93_UDP_FAMILY_IPV4) {
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons(addr->port);
        if (inet_pton(AF_INET, addr->ip, &sin.sin_addr) != 1) {
            return K93_UDP_ERR_INVALID_ARG;
        }
        memcpy(out_ss, &sin, sizeof(sin));
        *out_len = (socklen_t)sizeof(sin);
        return K93_UDP_OK;
    }

    if (addr->family == K93_UDP_FAMILY_IPV6) {
        struct sockaddr_in6 sin6;
        memset(&sin6, 0, sizeof(sin6));
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = htons(addr->port);
        sin6.sin6_scope_id = addr->scope_id;
        if (inet_pton(AF_INET6, addr->ip, &sin6.sin6_addr) != 1) {
            return K93_UDP_ERR_INVALID_ARG;
        }
        memcpy(out_ss, &sin6, sizeof(sin6));
        *out_len = (socklen_t)sizeof(sin6);
        return K93_UDP_OK;
    }

    return K93_UDP_ERR_INVALID_ARG;
}

static int k93_udp_resolve_to_sockaddr(const char *host,
                                       uint16_t port,
                                       K93UDPFamily family,
                                       struct sockaddr_storage *out_ss,
                                       socklen_t *out_len) {
    if (!host || host[0] == '\0' || !out_ss || !out_len) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int af = k93_udp_af_for_family(family);
    if (af < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    /* Fast path: numeric IPv4 / IPv6 address avoids DNS lookup. */
    memset(out_ss, 0, sizeof(*out_ss));
    if (af == AF_INET) {
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons(port);
        if (inet_pton(AF_INET, host, &sin.sin_addr) == 1) {
            memcpy(out_ss, &sin, sizeof(sin));
            *out_len = (socklen_t)sizeof(sin);
            return K93_UDP_OK;
        }
    } else if (af == AF_INET6) {
        struct sockaddr_in6 sin6;
        memset(&sin6, 0, sizeof(sin6));
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = htons(port);
        if (inet_pton(AF_INET6, host, &sin6.sin6_addr) == 1) {
            memcpy(out_ss, &sin6, sizeof(sin6));
            *out_len = (socklen_t)sizeof(sin6);
            return K93_UDP_OK;
        }
    }

    /* Fallback: getaddrinfo constrained to requested address family. */
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = af;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    struct addrinfo *res = NULL;
    int gai_rc = getaddrinfo(host, port_str, &hints, &res);
    if (gai_rc != 0 || !res) {
        return K93_UDP_ERR_RESOLVE;
    }

    size_t min_len = (af == AF_INET) ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
    int status = K93_UDP_ERR_RESOLVE;
    for (struct addrinfo *it = res; it != NULL; it = it->ai_next) {
        if (it->ai_family == af && it->ai_addr &&
            (size_t)it->ai_addrlen >= min_len &&
            (size_t)it->ai_addrlen <= sizeof(*out_ss)) {
            memcpy(out_ss, it->ai_addr, (size_t)it->ai_addrlen);
            *out_len = (socklen_t)it->ai_addrlen;
            status = K93_UDP_OK;
            break;
        }
    }

    freeaddrinfo(res);
    return status;
}

static void k93_udp_refresh_local_port(K93UDPSocket *sock) {
    if (!sock || sock->fd < 0) return;
    K93UDPAddress local_addr;
    if (k93_udp_local_address(sock, &local_addr) == K93_UDP_OK) {
        sock->local_port = local_addr.port;
    }
}

/* =========================================================================
 * Lifecycle & Options
 * ========================================================================= */

void k93_udp_config_init(K93UDPSocketConfig *cfg, K93UDPFamily family) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->family = (family == K93_UDP_FAMILY_IPV6) ? K93_UDP_FAMILY_IPV6 : K93_UDP_FAMILY_IPV4;
    cfg->non_blocking = true;
    cfg->reuse_addr = true;
    cfg->reuse_port = false;
    cfg->broadcast = false;
    cfg->ipv6_only = true;
    cfg->rcvbuf_bytes = 0u;
    cfg->sndbuf_bytes = 0u;
}

int k93_udp_open(const K93UDPSocketConfig *cfg, K93UDPSocket **out_sock) {
    if (!out_sock) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    *out_sock = NULL;

    K93UDPSocketConfig eff;
    if (cfg) {
        eff = *cfg;
    } else {
        k93_udp_config_init(&eff, K93_UDP_FAMILY_IPV4);
    }

    int af = k93_udp_af_for_family(eff.family);
    if (af < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    K93UDPSocket *sock = (K93UDPSocket *)calloc(1u, sizeof(*sock));
    if (!sock) {
        return K93_UDP_ERR_OOM;
    }
    sock->fd = -1;
    sock->family = eff.family;

    int sock_type = SOCK_DGRAM;
#ifdef SOCK_CLOEXEC
    sock_type |= SOCK_CLOEXEC;
#endif
    int fd = socket(af, sock_type, 0);
    if (fd < 0) {
#ifdef SOCK_CLOEXEC
        if (errno == EINVAL) {
            fd = socket(af, SOCK_DGRAM, 0);
        }
#endif
    }
    if (fd < 0) {
        free(sock);
        return K93_UDP_ERR_SOCKET;
    }
    sock->fd = fd;

    /* Set close-on-exec best effort. */
    int fd_flags = fcntl(fd, F_GETFD, 0);
    if (fd_flags >= 0) {
        (void)fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
    }

#ifdef SO_NOSIGPIPE
    {
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof(one));
    }
#endif

    if (eff.family == K93_UDP_FAMILY_IPV6) {
        int v6only = eff.ipv6_only ? 1 : 0;
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, (socklen_t)sizeof(v6only)) < 0) {
            k93_udp_close(sock);
            return K93_UDP_ERR_OPTION;
        }
    }

    if (eff.reuse_addr) {
        if (k93_udp_set_reuse_addr(sock, true) != K93_UDP_OK) {
            k93_udp_close(sock);
            return K93_UDP_ERR_OPTION;
        }
    }

    if (eff.reuse_port) {
#ifdef SO_REUSEPORT
        int one = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, (socklen_t)sizeof(one)) < 0) {
            k93_udp_close(sock);
            return K93_UDP_ERR_OPTION;
        }
#else
        k93_udp_close(sock);
        return K93_UDP_ERR_UNSUPPORTED;
#endif
    }

    if (eff.broadcast) {
        int rc = k93_udp_set_broadcast(sock, true);
        if (rc != K93_UDP_OK) {
            k93_udp_close(sock);
            return rc;
        }
    }

    if (eff.non_blocking) {
        int rc = k93_udp_set_nonblocking(sock, true);
        if (rc != K93_UDP_OK) {
            k93_udp_close(sock);
            return rc;
        }
    }

    if (eff.rcvbuf_bytes > 0u || eff.sndbuf_bytes > 0u) {
        int rc = k93_udp_set_buffer_sizes(sock, eff.rcvbuf_bytes, eff.sndbuf_bytes);
        if (rc != K93_UDP_OK) {
            k93_udp_close(sock);
            return rc;
        }
    }

    k93_udp_clear_err(sock);
    *out_sock = sock;
    return K93_UDP_OK;
}

int k93_udp_bind(K93UDPSocket *sock, const char *bind_ip, uint16_t port) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    struct sockaddr_storage ss;
    socklen_t ss_len = 0;
    memset(&ss, 0, sizeof(ss));

    if (sock->family == K93_UDP_FAMILY_IPV4) {
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons(port);
        if (!bind_ip || bind_ip[0] == '\0') {
            sin.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, bind_ip, &sin.sin_addr) != 1) {
            k93_udp_set_err(sock, EINVAL, "invalid IPv4 bind address");
            return K93_UDP_ERR_INVALID_ARG;
        }
        memcpy(&ss, &sin, sizeof(sin));
        ss_len = (socklen_t)sizeof(sin);
    } else if (sock->family == K93_UDP_FAMILY_IPV6) {
        struct sockaddr_in6 sin6;
        memset(&sin6, 0, sizeof(sin6));
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = htons(port);
        if (!bind_ip || bind_ip[0] == '\0') {
            sin6.sin6_addr = in6addr_any;
        } else if (inet_pton(AF_INET6, bind_ip, &sin6.sin6_addr) != 1) {
            k93_udp_set_err(sock, EINVAL, "invalid IPv6 bind address");
            return K93_UDP_ERR_INVALID_ARG;
        }
        memcpy(&ss, &sin6, sizeof(sin6));
        ss_len = (socklen_t)sizeof(sin6);
    } else {
        return K93_UDP_ERR_INVALID_ARG;
    }

    if (bind(sock->fd, (const struct sockaddr *)&ss, ss_len) < 0) {
        k93_udp_set_err(sock, errno, "bind failed");
        return K93_UDP_ERR_BIND;
    }

    sock->bound = true;
    k93_udp_refresh_local_port(sock);
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_connect(K93UDPSocket *sock, const char *host, uint16_t port) {
    if (!sock || sock->fd < 0 || !host || host[0] == '\0' || port == 0u) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    struct sockaddr_storage ss;
    socklen_t ss_len = 0;
    int rrc = k93_udp_resolve_to_sockaddr(host, port, sock->family, &ss, &ss_len);
    if (rrc != K93_UDP_OK) {
        k93_udp_set_err(sock, 0, "failed to resolve UDP peer");
        return rrc;
    }

    int rc = -1;
    do {
        rc = connect(sock->fd, (const struct sockaddr *)&ss, ss_len);
    } while (rc < 0 && errno == EINTR);

    if (rc < 0) {
        k93_udp_set_err(sock, errno, "UDP connect failed");
        return K93_UDP_ERR_CONNECT;
    }

    sock->connected = true;
    (void)k93_udp_sockaddr_to_address(&ss, ss_len, &sock->peer_addr);
    k93_udp_refresh_local_port(sock);
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_disconnect(K93UDPSocket *sock) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (!sock->connected) {
        return K93_UDP_OK;
    }

    struct sockaddr_storage unspec;
    memset(&unspec, 0, sizeof(unspec));
    unspec.ss_family = AF_UNSPEC;
    socklen_t unspec_len = (sock->family == K93_UDP_FAMILY_IPV6)
        ? (socklen_t)sizeof(struct sockaddr_in6)
        : (socklen_t)sizeof(struct sockaddr_in);
#ifdef __APPLE__
    unspec.ss_len = (uint8_t)unspec_len;
#endif

    int rc = -1;
    do {
        rc = connect(sock->fd, (const struct sockaddr *)&unspec, unspec_len);
    } while (rc < 0 && errno == EINTR);

    int disconnect_err = (rc < 0) ? errno : 0;
    bool ignored_err = (disconnect_err == EAFNOSUPPORT);
#ifdef __APPLE__
    if (disconnect_err == EADDRNOTAVAIL) {
        ignored_err = true;
    }
#endif
    if (rc < 0 && !ignored_err) {
        k93_udp_set_err(sock, disconnect_err, "UDP disconnect failed");
        return K93_UDP_ERR_CONNECT;
    }

    sock->connected = false;
    memset(&sock->peer_addr, 0, sizeof(sock->peer_addr));
    if (!sock->bound) {
        sock->local_port = 0u;
    }
    k93_udp_refresh_local_port(sock);
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

void k93_udp_close(K93UDPSocket *sock) {
    if (!sock) return;
    if (sock->fd >= 0) {
        (void)close(sock->fd);
        sock->fd = -1;
    }
    free(sock);
}

/* =========================================================================
 * Socket Option Helpers
 * ========================================================================= */

int k93_udp_set_nonblocking(K93UDPSocket *sock, bool enabled) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int flags = fcntl(sock->fd, F_GETFL, 0);
    if (flags < 0) {
        k93_udp_set_err(sock, errno, "fcntl(F_GETFL) failed");
        return K93_UDP_ERR_OPTION;
    }
    int next = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    if (fcntl(sock->fd, F_SETFL, next) < 0) {
        k93_udp_set_err(sock, errno, "fcntl(F_SETFL) failed");
        return K93_UDP_ERR_OPTION;
    }
    sock->non_blocking = enabled;
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_set_reuse_addr(K93UDPSocket *sock, bool enabled) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int val = enabled ? 1 : 0;
    if (setsockopt(sock->fd, SOL_SOCKET, SO_REUSEADDR, &val, (socklen_t)sizeof(val)) < 0) {
        k93_udp_set_err(sock, errno, "setsockopt(SO_REUSEADDR) failed");
        return K93_UDP_ERR_OPTION;
    }
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_set_broadcast(K93UDPSocket *sock, bool enabled) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (sock->family != K93_UDP_FAMILY_IPV4) {
        k93_udp_set_err(sock, EAFNOSUPPORT, "SO_BROADCAST requires IPv4 socket");
        return K93_UDP_ERR_UNSUPPORTED;
    }
    int val = enabled ? 1 : 0;
    if (setsockopt(sock->fd, SOL_SOCKET, SO_BROADCAST, &val, (socklen_t)sizeof(val)) < 0) {
        k93_udp_set_err(sock, errno, "setsockopt(SO_BROADCAST) failed");
        return K93_UDP_ERR_OPTION;
    }
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_set_ttl(K93UDPSocket *sock, int ttl) {
    if (!sock || sock->fd < 0 || ttl < 1 || ttl > 255) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int rc = -1;
    if (sock->family == K93_UDP_FAMILY_IPV4) {
        rc = setsockopt(sock->fd, IPPROTO_IP, IP_TTL, &ttl, (socklen_t)sizeof(ttl));
    } else if (sock->family == K93_UDP_FAMILY_IPV6) {
        rc = setsockopt(sock->fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &ttl, (socklen_t)sizeof(ttl));
    } else {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (rc < 0) {
        k93_udp_set_err(sock, errno, "setsockopt(TTL) failed");
        return K93_UDP_ERR_OPTION;
    }
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_set_multicast_ttl(K93UDPSocket *sock, int ttl) {
    if (!sock || sock->fd < 0 || ttl < 0 || ttl > 255) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int rc = -1;
    if (sock->family == K93_UDP_FAMILY_IPV4) {
        unsigned char uc_ttl = (unsigned char)ttl;
        rc = setsockopt(sock->fd, IPPROTO_IP, IP_MULTICAST_TTL, &uc_ttl, (socklen_t)sizeof(uc_ttl));
    } else if (sock->family == K93_UDP_FAMILY_IPV6) {
        rc = setsockopt(sock->fd, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &ttl, (socklen_t)sizeof(ttl));
    } else {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (rc < 0) {
        k93_udp_set_err(sock, errno, "setsockopt(multicast TTL) failed");
        return K93_UDP_ERR_OPTION;
    }
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_set_multicast_loop(K93UDPSocket *sock, bool enabled) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int rc = -1;
    if (sock->family == K93_UDP_FAMILY_IPV4) {
        unsigned char uc_loop = enabled ? 1u : 0u;
        rc = setsockopt(sock->fd, IPPROTO_IP, IP_MULTICAST_LOOP, &uc_loop, (socklen_t)sizeof(uc_loop));
    } else if (sock->family == K93_UDP_FAMILY_IPV6) {
        int val = enabled ? 1 : 0;
        rc = setsockopt(sock->fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &val, (socklen_t)sizeof(val));
    } else {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (rc < 0) {
        k93_udp_set_err(sock, errno, "setsockopt(multicast loop) failed");
        return K93_UDP_ERR_OPTION;
    }
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

int k93_udp_set_buffer_sizes(K93UDPSocket *sock, uint32_t rcvbuf_bytes, uint32_t sndbuf_bytes) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (rcvbuf_bytes > (uint32_t)INT_MAX || sndbuf_bytes > (uint32_t)INT_MAX) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    if (rcvbuf_bytes > 0u) {
        int val = (int)rcvbuf_bytes;
        if (setsockopt(sock->fd, SOL_SOCKET, SO_RCVBUF, &val, (socklen_t)sizeof(val)) < 0) {
            k93_udp_set_err(sock, errno, "setsockopt(SO_RCVBUF) failed");
            return K93_UDP_ERR_OPTION;
        }
    }
    if (sndbuf_bytes > 0u) {
        int val = (int)sndbuf_bytes;
        if (setsockopt(sock->fd, SOL_SOCKET, SO_SNDBUF, &val, (socklen_t)sizeof(val)) < 0) {
            k93_udp_set_err(sock, errno, "setsockopt(SO_SNDBUF) failed");
            return K93_UDP_ERR_OPTION;
        }
    }
    k93_udp_clear_err(sock);
    return K93_UDP_OK;
}

/* =========================================================================
 * Multicast Group Membership
 * ========================================================================= */

static int k93_udp_multicast_membership(K93UDPSocket *sock,
                                        bool join,
                                        const char *group_ip,
                                        const char *iface_ip,
                                        uint32_t ipv6_ifindex) {
    if (!sock || sock->fd < 0 || !group_ip || group_ip[0] == '\0') {
        return K93_UDP_ERR_INVALID_ARG;
    }

    if (sock->family == K93_UDP_FAMILY_IPV4) {
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        if (inet_pton(AF_INET, group_ip, &mreq.imr_multiaddr) != 1) {
            k93_udp_set_err(sock, EINVAL, "invalid IPv4 multicast group");
            return K93_UDP_ERR_INVALID_ARG;
        }
        /* Validate IPv4 multicast range 224.0.0.0/4. */
        uint32_t host_addr = ntohl(mreq.imr_multiaddr.s_addr);
        if ((host_addr & 0xF0000000u) != 0xE0000000u) {
            k93_udp_set_err(sock, EINVAL, "IPv4 address is not in 224.0.0.0/4 multicast range");
            return K93_UDP_ERR_INVALID_ARG;
        }

        if (!iface_ip || iface_ip[0] == '\0') {
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, iface_ip, &mreq.imr_interface) != 1) {
            k93_udp_set_err(sock, EINVAL, "invalid IPv4 multicast interface");
            return K93_UDP_ERR_INVALID_ARG;
        }

        int opt = join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP;
        if (setsockopt(sock->fd, IPPROTO_IP, opt, &mreq, (socklen_t)sizeof(mreq)) < 0) {
            k93_udp_set_err(sock, errno, join ? "IP_ADD_MEMBERSHIP failed" : "IP_DROP_MEMBERSHIP failed");
            return K93_UDP_ERR_MULTICAST;
        }
        k93_udp_clear_err(sock);
        return K93_UDP_OK;
    }

    if (sock->family == K93_UDP_FAMILY_IPV6) {
#if defined(IPV6_JOIN_GROUP) && defined(IPV6_LEAVE_GROUP)
        struct ipv6_mreq mreq6;
        memset(&mreq6, 0, sizeof(mreq6));
        if (inet_pton(AF_INET6, group_ip, &mreq6.ipv6mr_multiaddr) != 1) {
            k93_udp_set_err(sock, EINVAL, "invalid IPv6 multicast group");
            return K93_UDP_ERR_INVALID_ARG;
        }
        if (!IN6_IS_ADDR_MULTICAST(&mreq6.ipv6mr_multiaddr)) {
            k93_udp_set_err(sock, EINVAL, "IPv6 address is not in ff00::/8 multicast range");
            return K93_UDP_ERR_INVALID_ARG;
        }
        mreq6.ipv6mr_interface = ipv6_ifindex;

        int opt = join ? IPV6_JOIN_GROUP : IPV6_LEAVE_GROUP;
        if (setsockopt(sock->fd, IPPROTO_IPV6, opt, &mreq6, (socklen_t)sizeof(mreq6)) < 0) {
            k93_udp_set_err(sock, errno, join ? "IPV6_JOIN_GROUP failed" : "IPV6_LEAVE_GROUP failed");
            return K93_UDP_ERR_MULTICAST;
        }
        k93_udp_clear_err(sock);
        return K93_UDP_OK;
#else
        (void)ipv6_ifindex;
        k93_udp_set_err(sock, ENOSYS, "IPv6 multicast unsupported on platform");
        return K93_UDP_ERR_UNSUPPORTED;
#endif
    }

    return K93_UDP_ERR_INVALID_ARG;
}

int k93_udp_join_multicast(K93UDPSocket *sock,
                           const char *group_ip,
                           const char *iface_ip,
                           uint32_t ipv6_ifindex) {
    return k93_udp_multicast_membership(sock, true, group_ip, iface_ip, ipv6_ifindex);
}

int k93_udp_leave_multicast(K93UDPSocket *sock,
                            const char *group_ip,
                            const char *iface_ip,
                            uint32_t ipv6_ifindex) {
    return k93_udp_multicast_membership(sock, false, group_ip, iface_ip, ipv6_ifindex);
}

/* =========================================================================
 * Non-Blocking poll() Wait Helpers
 * ========================================================================= */

static int k93_udp_poll_fd(K93UDPSocket *sock, short events, int timeout_ms) {
    if (!sock || sock->fd < 0) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    uint64_t deadline_ms = 0u;
    if (timeout_ms > 0) {
        deadline_ms = k93_udp_now_ms() + (uint64_t)timeout_ms;
    }

    for (;;) {
        int wait_ms = (timeout_ms < 0) ? -1 : timeout_ms;
        if (timeout_ms > 0) {
            uint64_t now = k93_udp_now_ms();
            if (now >= deadline_ms) {
                return 0;
            }
            uint64_t rem = deadline_ms - now;
            if (rem > (uint64_t)timeout_ms) {
                rem = (uint64_t)timeout_ms;
                deadline_ms = now + rem;
            }
            wait_ms = (rem > (uint64_t)INT_MAX) ? INT_MAX : (int)rem;
        }

        struct pollfd pfd;
        pfd.fd = sock->fd;
        pfd.events = events;
        pfd.revents = 0;

        int rc = poll(&pfd, 1u, wait_ms);
        if (rc > 0) {
            if ((pfd.revents & POLLNVAL) != 0) {
                k93_udp_set_err(sock, EBADF, "poll reported invalid fd");
                return K93_UDP_ERR_IO;
            }
            return 1;
        }
        if (rc == 0) {
            return 0;
        }
        if (errno == EINTR) {
            if (timeout_ms == 0) {
                return 0;
            }
            continue;
        }
        k93_udp_set_err(sock, errno, "poll failed");
        return K93_UDP_ERR_IO;
    }
}

int k93_udp_wait_readable(K93UDPSocket *sock, int timeout_ms) {
    return k93_udp_poll_fd(sock, POLLIN, timeout_ms);
}

int k93_udp_wait_writable(K93UDPSocket *sock, int timeout_ms) {
    return k93_udp_poll_fd(sock, POLLOUT, timeout_ms);
}

/* =========================================================================
 * Address Resolution & Datagram I/O
 * ========================================================================= */

int k93_udp_resolve_address(const char *host,
                            uint16_t port,
                            K93UDPFamily preferred_family,
                            K93UDPAddress *out_addr) {
    if (!host || host[0] == '\0' || !out_addr) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    struct sockaddr_storage ss;
    socklen_t ss_len = 0;
    int rc = k93_udp_resolve_to_sockaddr(host, port, preferred_family, &ss, &ss_len);
    if (rc != K93_UDP_OK) {
        return rc;
    }
    return k93_udp_sockaddr_to_address(&ss, ss_len, out_addr);
}

static ssize_t k93_udp_sendto_raw(K93UDPSocket *sock,
                                  const void *data,
                                  size_t len,
                                  const struct sockaddr *dst,
                                  socklen_t dst_len) {
    if (!sock || sock->fd < 0 || !dst || dst_len == 0) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (len > 0u && !data) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (len > (size_t)INT_MAX) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }

    static const uint8_t k93_empty_byte = 0u;
    const void *payload = (len > 0u) ? data : (const void *)&k93_empty_byte;

    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif

    ssize_t sent = -1;
    do {
        sent = sendto(sock->fd, payload, len, flags, dst, dst_len);
    } while (sent < 0 && errno == EINTR);

    if (sent < 0) {
        int err = errno;
        if (err == EAGAIN || err == EWOULDBLOCK) {
            return (ssize_t)K93_UDP_ERR_WOULD_BLOCK;
        }
        k93_udp_set_err(sock, err, "sendto failed");
        return (ssize_t)K93_UDP_ERR_IO;
    }

    if (sock->local_port == 0u) {
        k93_udp_refresh_local_port(sock);
    }
    k93_udp_clear_err(sock);
    return sent;
}

ssize_t k93_udp_sendto(K93UDPSocket *sock,
                       const void *data,
                       size_t len,
                       const char *dst_host,
                       uint16_t dst_port) {
    if (!sock || sock->fd < 0 || !dst_host || dst_host[0] == '\0' || dst_port == 0u) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (len > 0u && !data) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }

    struct sockaddr_storage ss;
    socklen_t ss_len = 0;
    int rrc = k93_udp_resolve_to_sockaddr(dst_host, dst_port, sock->family, &ss, &ss_len);
    if (rrc != K93_UDP_OK) {
        k93_udp_set_err(sock, 0, "failed to resolve UDP destination");
        return (ssize_t)rrc;
    }

    return k93_udp_sendto_raw(sock, data, len, (const struct sockaddr *)&ss, ss_len);
}

ssize_t k93_udp_sendto_addr(K93UDPSocket *sock,
                            const void *data,
                            size_t len,
                            const K93UDPAddress *dst_addr) {
    if (!sock || sock->fd < 0 || !dst_addr || dst_addr->port == 0u) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (dst_addr->family != sock->family) {
        k93_udp_set_err(sock, EAFNOSUPPORT, "destination address family mismatch");
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }

    struct sockaddr_storage ss;
    socklen_t ss_len = 0;
    int rc = k93_udp_address_to_sockaddr(dst_addr, &ss, &ss_len);
    if (rc != K93_UDP_OK) {
        return (ssize_t)rc;
    }
    return k93_udp_sendto_raw(sock, data, len, (const struct sockaddr *)&ss, ss_len);
}

ssize_t k93_udp_recvfrom(K93UDPSocket *sock,
                         void *buf,
                         size_t cap,
                         K93UDPAddress *out_src,
                         int timeout_ms) {
    if (!sock || sock->fd < 0) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (cap > 0u && !buf) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (cap > (size_t)INT_MAX) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }

    uint64_t deadline_ms = 0u;
    if (timeout_ms > 0) {
        deadline_ms = k93_udp_now_ms() + (uint64_t)timeout_ms;
    }

    uint8_t dummy = 0u;
    void *target_buf = (cap > 0u) ? buf : (void *)&dummy;

    for (;;) {
        if (timeout_ms != 0) {
            int rem_ms = timeout_ms;
            if (timeout_ms > 0) {
                uint64_t now = k93_udp_now_ms();
                if (now >= deadline_ms) {
                    return (ssize_t)K93_UDP_ERR_TIMEOUT;
                }
                uint64_t diff = deadline_ms - now;
                if (diff > (uint64_t)timeout_ms) {
                    diff = (uint64_t)timeout_ms;
                    deadline_ms = now + diff;
                }
                rem_ms = (diff > (uint64_t)INT_MAX) ? INT_MAX : (int)diff;
            }
            int wrc = k93_udp_wait_readable(sock, rem_ms);
            if (wrc == 0) {
                return (ssize_t)K93_UDP_ERR_TIMEOUT;
            }
            if (wrc < 0) {
                return (ssize_t)wrc;
            }
        } else if (!sock->non_blocking) {
            /* Guarantee non-blocking poll semantics for timeout_ms == 0 on blocking sockets. */
            int wrc = k93_udp_wait_readable(sock, 0);
            if (wrc == 0) {
                return (ssize_t)K93_UDP_ERR_WOULD_BLOCK;
            }
            if (wrc < 0) {
                return (ssize_t)wrc;
            }
        }

        struct sockaddr_storage src;
        socklen_t src_len = (socklen_t)sizeof(src);
        memset(&src, 0, sizeof(src));

        int recv_flags = 0;
#ifdef MSG_DONTWAIT
        if (timeout_ms >= 0) {
            recv_flags |= MSG_DONTWAIT;
        }
#endif

        ssize_t n = -1;
        do {
            n = recvfrom(sock->fd, target_buf, cap, recv_flags, (struct sockaddr *)&src, &src_len);
        } while (n < 0 && errno == EINTR);

        if (n >= 0) {
            if (out_src) {
                if (k93_udp_sockaddr_to_address(&src, src_len, out_src) != K93_UDP_OK) {
                    memset(out_src, 0, sizeof(*out_src));
                }
            }
            k93_udp_clear_err(sock);
            return n;
        }

        int err = errno;
        if (err == EAGAIN || err == EWOULDBLOCK) {
            if (timeout_ms == 0) {
                return (ssize_t)K93_UDP_ERR_WOULD_BLOCK;
            }
            /* Spurious readability wakeup on non-blocking socket: re-poll until deadline. */
            continue;
        }

        k93_udp_set_err(sock, err, "recvfrom failed");
        return (ssize_t)K93_UDP_ERR_IO;
    }
}

ssize_t k93_udp_send(K93UDPSocket *sock, const void *data, size_t len) {
    if (!sock || sock->fd < 0) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (!sock->connected) {
        k93_udp_set_err(sock, ENOTCONN, "UDP socket is not connected");
        return (ssize_t)K93_UDP_ERR_CONNECT;
    }
    if (len > 0u && !data) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }
    if (len > (size_t)INT_MAX) {
        return (ssize_t)K93_UDP_ERR_INVALID_ARG;
    }

    static const uint8_t k93_empty_byte = 0u;
    const void *payload = (len > 0u) ? data : (const void *)&k93_empty_byte;

    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif

    ssize_t sent = -1;
    do {
        sent = send(sock->fd, payload, len, flags);
    } while (sent < 0 && errno == EINTR);

    if (sent < 0) {
        int err = errno;
        if (err == EAGAIN || err == EWOULDBLOCK) {
            return (ssize_t)K93_UDP_ERR_WOULD_BLOCK;
        }
        k93_udp_set_err(sock, err, "send failed");
        return (ssize_t)K93_UDP_ERR_IO;
    }

    k93_udp_clear_err(sock);
    return sent;
}

ssize_t k93_udp_recv(K93UDPSocket *sock, void *buf, size_t cap, int timeout_ms) {
    return k93_udp_recvfrom(sock, buf, cap, NULL, timeout_ms);
}

/* =========================================================================
 * Inspection Helpers
 * ========================================================================= */

int k93_udp_get_fd(const K93UDPSocket *sock) {
    return sock ? sock->fd : -1;
}

K93UDPFamily k93_udp_get_family(const K93UDPSocket *sock) {
    return sock ? sock->family : K93_UDP_FAMILY_IPV4;
}

bool k93_udp_is_bound(const K93UDPSocket *sock) {
    return sock ? sock->bound : false;
}

bool k93_udp_is_connected(const K93UDPSocket *sock) {
    return sock ? sock->connected : false;
}

bool k93_udp_is_nonblocking(const K93UDPSocket *sock) {
    return sock ? sock->non_blocking : false;
}

uint16_t k93_udp_local_port(const K93UDPSocket *sock) {
    return sock ? sock->local_port : 0u;
}

int k93_udp_local_address(const K93UDPSocket *sock, K93UDPAddress *out_addr) {
    if (!sock || sock->fd < 0 || !out_addr) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    struct sockaddr_storage ss;
    socklen_t ss_len = (socklen_t)sizeof(ss);
    memset(&ss, 0, sizeof(ss));
    if (getsockname(sock->fd, (struct sockaddr *)&ss, &ss_len) < 0) {
        return K93_UDP_ERR_IO;
    }
    return k93_udp_sockaddr_to_address(&ss, ss_len, out_addr);
}

int k93_udp_last_errno(const K93UDPSocket *sock) {
    return sock ? sock->last_errno : 0;
}

const char *k93_udp_last_error(const K93UDPSocket *sock) {
    return (sock && sock->last_error[0] != '\0') ? sock->last_error : "";
}

/* =========================================================================
 * Wake-on-LAN (WOL) Helpers
 * ========================================================================= */

static int k93_udp_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
    return -1;
}

static bool k93_udp_is_rejected_mac(const uint8_t mac[K93_UDP_WOL_MAC_LEN]) {
    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0u; i < K93_UDP_WOL_MAC_LEN; i++) {
        if (mac[i] != 0x00u) all_zero = false;
        if (mac[i] != 0xFFu) all_ff = false;
    }
    return all_zero || all_ff;
}

int k93_udp_parse_mac(const char *mac_str, uint8_t out_mac[K93_UDP_WOL_MAC_LEN]) {
    if (!mac_str || !out_mac) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    size_t len = strlen(mac_str);
    uint8_t parsed[K93_UDP_WOL_MAC_LEN];

    if (len == 17u) {
        /* AA:BB:CC:DD:EE:FF or AA-BB-CC-DD-EE-FF (must use uniform separator). */
        char sep = mac_str[2];
        if (sep != ':' && sep != '-') {
            return K93_UDP_ERR_INVALID_ARG;
        }
        for (size_t i = 0u; i < K93_UDP_WOL_MAC_LEN; i++) {
            size_t pos = i * 3u;
            int hi = k93_udp_hex_nibble(mac_str[pos]);
            int lo = k93_udp_hex_nibble(mac_str[pos + 1u]);
            if (hi < 0 || lo < 0) {
                return K93_UDP_ERR_INVALID_ARG;
            }
            if (i < 5u && mac_str[pos + 2u] != sep) {
                return K93_UDP_ERR_INVALID_ARG;
            }
            parsed[i] = (uint8_t)((hi << 4) | lo);
        }
    } else if (len == 14u) {
        /* AABB.CCDD.EEFF (Cisco dotted format). */
        if (mac_str[4] != '.' || mac_str[9] != '.') {
            return K93_UDP_ERR_INVALID_ARG;
        }
        size_t out_idx = 0u;
        for (size_t grp = 0u; grp < 3u; grp++) {
            size_t base = grp * 5u;
            for (size_t b = 0u; b < 2u; b++) {
                int hi = k93_udp_hex_nibble(mac_str[base + b * 2u]);
                int lo = k93_udp_hex_nibble(mac_str[base + b * 2u + 1u]);
                if (hi < 0 || lo < 0) {
                    return K93_UDP_ERR_INVALID_ARG;
                }
                parsed[out_idx++] = (uint8_t)((hi << 4) | lo);
            }
        }
    } else if (len == 12u) {
        /* AABBCCDDEEFF (bare hex). */
        for (size_t i = 0u; i < K93_UDP_WOL_MAC_LEN; i++) {
            int hi = k93_udp_hex_nibble(mac_str[i * 2u]);
            int lo = k93_udp_hex_nibble(mac_str[i * 2u + 1u]);
            if (hi < 0 || lo < 0) {
                return K93_UDP_ERR_INVALID_ARG;
            }
            parsed[i] = (uint8_t)((hi << 4) | lo);
        }
    } else {
        return K93_UDP_ERR_INVALID_ARG;
    }

    if (k93_udp_is_rejected_mac(parsed)) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    memcpy(out_mac, parsed, K93_UDP_WOL_MAC_LEN);
    return K93_UDP_OK;
}

int k93_udp_format_mac(const uint8_t mac[K93_UDP_WOL_MAC_LEN],
                       char *out_str,
                       size_t out_cap) {
    if (!mac || !out_str || out_cap < 18u) {
        return K93_UDP_ERR_INVALID_ARG;
    }
    int n = snprintf(out_str,
                     out_cap,
                     "%02X:%02X:%02X:%02X:%02X:%02X",
                     (unsigned)mac[0],
                     (unsigned)mac[1],
                     (unsigned)mac[2],
                     (unsigned)mac[3],
                     (unsigned)mac[4],
                     (unsigned)mac[5]);
    return (n == 17) ? K93_UDP_OK : K93_UDP_ERR_INVALID_ARG;
}

int k93_udp_build_wol_packet(const uint8_t mac[K93_UDP_WOL_MAC_LEN],
                             uint8_t out_packet[K93_UDP_WOL_PACKET_LEN]) {
    if (!mac || !out_packet || k93_udp_is_rejected_mac(mac)) {
        return K93_UDP_ERR_INVALID_ARG;
    }

    uint8_t mac_copy[K93_UDP_WOL_MAC_LEN];
    memcpy(mac_copy, mac, K93_UDP_WOL_MAC_LEN);

    memset(out_packet, 0xFF, K93_UDP_WOL_MAC_LEN);
    for (size_t i = 0u; i < 16u; i++) {
        memcpy(out_packet + K93_UDP_WOL_MAC_LEN + (i * K93_UDP_WOL_MAC_LEN),
               mac_copy,
               K93_UDP_WOL_MAC_LEN);
    }
    return K93_UDP_OK;
}

int k93_udp_build_wol_packet_from_str(const char *mac_str,
                                      uint8_t out_packet[K93_UDP_WOL_PACKET_LEN]) {
    uint8_t mac[K93_UDP_WOL_MAC_LEN];
    int rc = k93_udp_parse_mac(mac_str, mac);
    if (rc != K93_UDP_OK) {
        return rc;
    }
    return k93_udp_build_wol_packet(mac, out_packet);
}

int k93_udp_send_wol_mac(const uint8_t mac[K93_UDP_WOL_MAC_LEN],
                         const char *broadcast_ip,
                         uint16_t port) {
    uint8_t packet[K93_UDP_WOL_PACKET_LEN];
    int rc = k93_udp_build_wol_packet(mac, packet);
    if (rc != K93_UDP_OK) {
        errno = EINVAL;
        return rc;
    }

    const char *target_ip = (broadcast_ip && broadcast_ip[0] != '\0')
        ? broadcast_ip
        : K93_UDP_WOL_DEFAULT_BCAST;
    uint16_t target_port = (port != 0u) ? port : (uint16_t)K93_UDP_WOL_DEFAULT_PORT;

    /* Validate target_ip is a valid non-zero IPv4 numeric address (no unintended DNS lookup). */
    struct in_addr addr4;
    if (inet_pton(AF_INET, target_ip, &addr4) != 1 || addr4.s_addr == htonl(INADDR_ANY)) {
        errno = EINVAL;
        return K93_UDP_ERR_INVALID_ARG;
    }

    K93UDPSocketConfig cfg;
    k93_udp_config_init(&cfg, K93_UDP_FAMILY_IPV4);
    cfg.non_blocking = false;
    cfg.reuse_addr = false;
    cfg.broadcast = true;

    K93UDPSocket *sock = NULL;
    rc = k93_udp_open(&cfg, &sock);
    if (rc != K93_UDP_OK) {
        return rc;
    }

    K93UDPAddress dst;
    memset(&dst, 0, sizeof(dst));
    dst.family = K93_UDP_FAMILY_IPV4;
    snprintf(dst.ip, sizeof(dst.ip), "%s", target_ip);
    dst.port = target_port;

    ssize_t sent = k93_udp_sendto_addr(sock, packet, sizeof(packet), &dst);
    int saved_errno = sock->last_errno;
    k93_udp_close(sock);

    if (sent != (ssize_t)sizeof(packet)) {
        errno = (saved_errno != 0) ? saved_errno : EIO;
        return (sent < 0) ? (int)sent : K93_UDP_ERR_IO;
    }
    return K93_UDP_OK;
}

int k93_udp_send_wol(const char *mac_str, const char *broadcast_ip, uint16_t port) {
    uint8_t mac[K93_UDP_WOL_MAC_LEN];
    int rc = k93_udp_parse_mac(mac_str, mac);
    if (rc != K93_UDP_OK) {
        errno = EINVAL;
        return rc;
    }
    return k93_udp_send_wol_mac(mac, broadcast_ip, port);
}
