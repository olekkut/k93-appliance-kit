#ifndef K93_UDP_SOCKET_H
#define K93_UDP_SOCKET_H

/*
 * K93UDPSocket.h
 * K93ApplianceKit v2.0.0 - Pure-C99 Shared UDP, Multicast & Wake-on-LAN Engine
 *
 * Features:
 *   - IPv4 and IPv6 datagram sockets with SO_REUSEADDR, SO_BROADCAST,
 *     optional SO_REUSEPORT, IPV6_V6ONLY, TTL/hop-limit, and buffer sizing
 *   - Non-blocking I/O with poll() readability/writability wait helpers
 *   - IPv4 (IP_ADD_MEMBERSHIP / IP_DROP_MEMBERSHIP) and IPv6
 *     (IPV6_JOIN_GROUP / IPV6_LEAVE_GROUP) multicast group membership
 *   - Connected (send/recv) and unconnected (sendto/recvfrom) datagram I/O
 *   - Wake-on-LAN IEEE 802 MAC parser/formatter, 102-byte magic packet builder,
 *     and UDP broadcast sender
 *
 * Strictly pure C99 + POSIX sockets: zero UIKit/Foundation/Apple headers.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_UDP_MAX_ADDR_STR       64u
#define K93_UDP_WOL_MAC_LEN        6u
#define K93_UDP_WOL_PACKET_LEN     102u
#define K93_UDP_WOL_DEFAULT_PORT   9u
#define K93_UDP_WOL_DEFAULT_BCAST  "255.255.255.255"

typedef enum {
    K93_UDP_OK               = 0,
    K93_UDP_ERR_INVALID_ARG  = -1,
    K93_UDP_ERR_OOM          = -2,
    K93_UDP_ERR_SOCKET       = -3,
    K93_UDP_ERR_BIND         = -4,
    K93_UDP_ERR_CONNECT      = -5,
    K93_UDP_ERR_RESOLVE      = -6,
    K93_UDP_ERR_OPTION       = -7,
    K93_UDP_ERR_MULTICAST    = -8,
    K93_UDP_ERR_TIMEOUT      = -9,
    K93_UDP_ERR_WOULD_BLOCK  = -10,
    K93_UDP_ERR_IO           = -11,
    K93_UDP_ERR_UNSUPPORTED  = -12
} K93UDPStatus;

typedef enum {
    K93_UDP_FAMILY_IPV4 = 4,
    K93_UDP_FAMILY_IPV6 = 6
} K93UDPFamily;

/* Opaque UDP socket handle. */
typedef struct K93UDPSocket K93UDPSocket;

/* Numeric endpoint address (IPv4 or IPv6). */
typedef struct {
    K93UDPFamily family;
    char ip[K93_UDP_MAX_ADDR_STR]; /* NUL-terminated numeric IPv4 or IPv6 string */
    uint16_t port;                 /* Host byte order */
    uint32_t scope_id;             /* IPv6 scope/interface index (0 if unused) */
} K93UDPAddress;

/* Socket creation options. */
typedef struct {
    K93UDPFamily family;   /* K93_UDP_FAMILY_IPV4 (default) or K93_UDP_FAMILY_IPV6 */
    bool non_blocking;     /* Default true */
    bool reuse_addr;       /* SO_REUSEADDR (default true) */
    bool reuse_port;       /* SO_REUSEPORT if available (default false) */
    bool broadcast;        /* SO_BROADCAST for IPv4 (default false) */
    bool ipv6_only;        /* IPV6_V6ONLY when family == IPv6 (default true) */
    uint32_t rcvbuf_bytes; /* Optional SO_RCVBUF (0 = OS default) */
    uint32_t sndbuf_bytes; /* Optional SO_SNDBUF (0 = OS default) */
} K93UDPSocketConfig;

/* Initializes config to safe defaults (non_blocking=true, reuse_addr=true, ipv6_only=true). */
void k93_udp_config_init(K93UDPSocketConfig *cfg, K93UDPFamily family);

/*
 * Opens a UDP socket with the given configuration (cfg == NULL defaults to IPv4).
 * Returns K93_UDP_OK and stores handle in *out_sock, or a negative K93UDPStatus.
 */
int k93_udp_open(const K93UDPSocketConfig *cfg, K93UDPSocket **out_sock);

/*
 * Binds the UDP socket to bind_ip:port.
 *   bind_ip: NULL or "" binds the wildcard address ("0.0.0.0" or "::")
 *   port:    0 binds an OS-assigned ephemeral port
 * Returns K93_UDP_OK or a negative K93UDPStatus.
 */
int k93_udp_bind(K93UDPSocket *sock, const char *bind_ip, uint16_t port);

/*
 * Connects the UDP socket to a remote peer (numeric IP or hostname matching socket family),
 * enabling k93_udp_send() and filtering incoming datagrams to that peer.
 * Returns K93_UDP_OK or a negative K93UDPStatus.
 */
int k93_udp_connect(K93UDPSocket *sock, const char *host, uint16_t port);

/*
 * Dissociates a previously connected UDP socket (AF_UNSPEC) so it may be used unconnected again.
 * Returns K93_UDP_OK or a negative K93UDPStatus.
 */
int k93_udp_disconnect(K93UDPSocket *sock);

/* Closes the underlying file descriptor and frees handle (NULL-safe). */
void k93_udp_close(K93UDPSocket *sock);

/* ---- Socket Option Helpers ---- */

int k93_udp_set_nonblocking(K93UDPSocket *sock, bool enabled);
int k93_udp_set_reuse_addr(K93UDPSocket *sock, bool enabled);
int k93_udp_set_broadcast(K93UDPSocket *sock, bool enabled);
int k93_udp_set_ttl(K93UDPSocket *sock, int ttl);
int k93_udp_set_multicast_ttl(K93UDPSocket *sock, int ttl);
int k93_udp_set_multicast_loop(K93UDPSocket *sock, bool enabled);
int k93_udp_set_buffer_sizes(K93UDPSocket *sock, uint32_t rcvbuf_bytes, uint32_t sndbuf_bytes);

/* ---- Multicast Group Membership ---- */

/*
 * Joins a multicast group:
 *   - IPv4 socket: IP_ADD_MEMBERSHIP; group_ip must be 224.0.0.0/4;
 *     iface_ip may be NULL or "" for INADDR_ANY; ipv6_ifindex is ignored.
 *   - IPv6 socket: IPV6_JOIN_GROUP; group_ip must be ff00::/8;
 *     iface_ip is ignored; ipv6_ifindex == 0 selects the default interface.
 * Returns K93_UDP_OK or a negative K93UDPStatus.
 */
int k93_udp_join_multicast(K93UDPSocket *sock,
                           const char *group_ip,
                           const char *iface_ip,
                           uint32_t ipv6_ifindex);

/* Leaves a multicast group (IP_DROP_MEMBERSHIP / IPV6_LEAVE_GROUP). */
int k93_udp_leave_multicast(K93UDPSocket *sock,
                            const char *group_ip,
                            const char *iface_ip,
                            uint32_t ipv6_ifindex);

/* ---- Non-Blocking poll() Wait Helpers ---- */

/*
 * Waits for the socket to become readable via poll(POLLIN).
 *   timeout_ms > 0 : wait up to timeout_ms milliseconds
 *   timeout_ms == 0: check immediately without blocking
 *   timeout_ms < 0 : wait indefinitely
 * Returns 1 if readable, 0 on timeout, or negative K93UDPStatus on error.
 */
int k93_udp_wait_readable(K93UDPSocket *sock, int timeout_ms);

/*
 * Waits for the socket to become writable via poll(POLLOUT).
 * Same timeout and return value semantics as k93_udp_wait_readable().
 */
int k93_udp_wait_writable(K93UDPSocket *sock, int timeout_ms);

/* ---- Address Resolution & Datagram I/O ---- */

/*
 * Resolves a numeric IP or hostname into a K93UDPAddress for preferred_family.
 * Numeric IPs bypass DNS via inet_pton(). Returns K93_UDP_OK or negative K93UDPStatus.
 */
int k93_udp_resolve_address(const char *host,
                            uint16_t port,
                            K93UDPFamily preferred_family,
                            K93UDPAddress *out_addr);

/*
 * Sends a datagram to dst_host:dst_port (unconnected sendto).
 * Zero-length payloads are allowed when data != NULL or len == 0.
 * Returns >= 0 bytes sent, or negative K93UDPStatus (e.g. K93_UDP_ERR_WOULD_BLOCK).
 */
ssize_t k93_udp_sendto(K93UDPSocket *sock,
                       const void *data,
                       size_t len,
                       const char *dst_host,
                       uint16_t dst_port);

/* Sends a datagram to a pre-resolved K93UDPAddress (family must match sock). */
ssize_t k93_udp_sendto_addr(K93UDPSocket *sock,
                            const void *data,
                            size_t len,
                            const K93UDPAddress *dst_addr);

/*
 * Receives a datagram and optionally populates *out_src with the sender's address.
 *   timeout_ms > 0 : polls up to timeout_ms before recvfrom(); returns K93_UDP_ERR_TIMEOUT on expiry
 *   timeout_ms == 0: immediate attempt; returns K93_UDP_ERR_WOULD_BLOCK if no datagram ready
 *   timeout_ms < 0 : waits indefinitely for a datagram
 * Returns >= 0 bytes received, or negative K93UDPStatus.
 */
ssize_t k93_udp_recvfrom(K93UDPSocket *sock,
                         void *buf,
                         size_t cap,
                         K93UDPAddress *out_src,
                         int timeout_ms);

/* Connected send(): requires prior k93_udp_connect(). Returns >= 0 bytes sent or negative K93UDPStatus. */
ssize_t k93_udp_send(K93UDPSocket *sock, const void *data, size_t len);

/* Connected/bound recv(): same timeout_ms and return semantics as k93_udp_recvfrom(). */
ssize_t k93_udp_recv(K93UDPSocket *sock, void *buf, size_t cap, int timeout_ms);

/* ---- Inspection Helpers ---- */

int k93_udp_get_fd(const K93UDPSocket *sock);
K93UDPFamily k93_udp_get_family(const K93UDPSocket *sock);
bool k93_udp_is_bound(const K93UDPSocket *sock);
bool k93_udp_is_connected(const K93UDPSocket *sock);
bool k93_udp_is_nonblocking(const K93UDPSocket *sock);
uint16_t k93_udp_local_port(const K93UDPSocket *sock);
int k93_udp_local_address(const K93UDPSocket *sock, K93UDPAddress *out_addr);
int k93_udp_last_errno(const K93UDPSocket *sock);
const char *k93_udp_last_error(const K93UDPSocket *sock);

/* ---- Wake-on-LAN (WOL) Helpers ---- */

/*
 * Parses an IEEE 802 MAC address string in one of the standard formats:
 *   "AA:BB:CC:DD:EE:FF"
 *   "AA-BB-CC-DD-EE-FF"
 *   "AABB.CCDD.EEFF"
 *   "AABBCCDDEEFF"
 * Rejects all-zero (00:00:00:00:00:00) and all-ones (FF:FF:FF:FF:FF:FF) MACs.
 * Returns K93_UDP_OK (0) on success, or negative K93UDPStatus.
 */
int k93_udp_parse_mac(const char *mac_str, uint8_t out_mac[K93_UDP_WOL_MAC_LEN]);

/*
 * Formats a 6-byte MAC into uppercase colon-separated string "AA:BB:CC:DD:EE:FF".
 * Requires out_cap >= 18. Returns K93_UDP_OK (0) on success, or negative K93UDPStatus.
 */
int k93_udp_format_mac(const uint8_t mac[K93_UDP_WOL_MAC_LEN],
                       char *out_str,
                       size_t out_cap);

/*
 * Builds a standard 102-byte Wake-on-LAN magic packet (6x 0xFF + 16x MAC).
 * Rejects NULL pointers, all-zero MACs, and all-FF broadcast MACs.
 * Returns K93_UDP_OK (0) on success, or negative K93UDPStatus.
 */
int k93_udp_build_wol_packet(const uint8_t mac[K93_UDP_WOL_MAC_LEN],
                             uint8_t out_packet[K93_UDP_WOL_PACKET_LEN]);

/* Convenience wrapper: parses mac_str and builds a 102-byte magic packet. */
int k93_udp_build_wol_packet_from_str(const char *mac_str,
                                      uint8_t out_packet[K93_UDP_WOL_PACKET_LEN]);

/*
 * Broadcasts a 102-byte Wake-on-LAN magic packet from a raw 6-byte MAC.
 *   broadcast_ip: IPv4 dotted-quad target (NULL or "" -> "255.255.255.255")
 *   port:         UDP destination port (0 -> 9)
 * Returns K93_UDP_OK (0) on success, or negative K93UDPStatus.
 */
int k93_udp_send_wol_mac(const uint8_t mac[K93_UDP_WOL_MAC_LEN],
                         const char *broadcast_ip,
                         uint16_t port);

/*
 * Parses mac_str and broadcasts a 102-byte Wake-on-LAN UDP magic packet.
 *   broadcast_ip: IPv4 dotted-quad target (NULL or "" -> "255.255.255.255")
 *   port:         UDP destination port (0 -> 9)
 * Returns K93_UDP_OK (0) on success, or negative K93UDPStatus.
 */
int k93_udp_send_wol(const char *mac_str, const char *broadcast_ip, uint16_t port);

#ifdef __cplusplus
}
#endif

#endif /* K93_UDP_SOCKET_H */
