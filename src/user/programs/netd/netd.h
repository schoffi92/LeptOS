/*
 * netd.h - what the parts of netd share.
 *
 *   netd.c  the loop: frames from eth0, calls from programs, timers
 *   arp.c   ARP: which MAC belongs to an IPv4 address on our cable
 *   ip.c    IPv4 in and out, and ICMP (echo: ping)
 *   udp.c   UDP: datagrams to ports
 *   dhcp.c  DHCP: asking the network for our address
 *   dns.c   DNS: host names to addresses
 *   tcp.c   TCP: reliable byte streams (connections)
 *   fw.c    the firewall: which conversations may start
 *
 * Each layer hands the one above it the bytes after its own header, and
 * the one below it the bytes to wrap in its header: Ethernet carries ARP or
 * IPv4, IPv4 carries ICMP, UDP or TCP, UDP carries DHCP and DNS.
 */
#ifndef NETD_H
#define NETD_H

#include <stdint.h>
#include <stddef.h>

/* Our one interface. Addresses in host order (see <rat/net.h>). */
struct netif {
    uint8_t  mac[6];
    int      link_up;
    uint32_t ip, netmask, router;       /* 0 until DHCP has given us one (or fixed) */
    uint32_t dns;                       /* the DNS server, from DHCP (or /etc/network) */
    uint32_t lease_s;                   /* how long the address is ours */
};
extern struct netif nif;

#define ETH_HDR     14
#define ETH_ARP     0x0806
#define ETH_IPV4    0x0800
#define IP_MTU      1500                /* the most IPv4 bytes in one frame */

extern const uint8_t mac_broadcast[6];

/* Network byte order is big-endian: the most significant byte first. */
static inline void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* netd.c */
uint64_t now_ms(void);
void eth_send(const uint8_t dst[6], uint16_t type, const uint8_t *payload, uint32_t len);
void ping_answered(uint32_t from, uint16_t id, uint16_t seq, uint8_t ttl);
void ping_error(uint32_t from, uint32_t target, uint16_t id, uint16_t seq, uint8_t type,
                uint8_t code, uint8_t ttl);

#include <rat/net.h>
#include "hostname.h"
extern struct net_counters stats;       /* for netstat -s */
uint32_t arp_list(struct net_arp_entry *out, uint32_t max);
uint32_t tcp_list(struct net_sock_info *out, uint32_t max);
uint32_t udp_list(struct net_sock_info *out, uint32_t max);
void want_timer(uint64_t at_ms);        /* call tick() no later than this */

/* arp.c */
void arp_input(const uint8_t *p, uint32_t len);
/* Send an IPv4 packet to the machine `next_hop` on our cable: at once if
   its MAC is known, else after asking for it (the packet waits meanwhile;
   it is dropped if nobody answers). */
void arp_send_ip(uint32_t next_hop, const uint8_t *packet, uint32_t len);
void arp_tick(void);

/* netd.c: the error for a call that needs an address when we have none */
int64_t no_address(void);

/* ip.c */
void ip_input(const uint8_t *p, uint32_t len);
int  ip_send(uint32_t dst, uint8_t proto, const uint8_t *payload, uint32_t len);
int  ip_send_ttl(uint32_t dst, uint8_t proto, const uint8_t *payload, uint32_t len, uint8_t ttl);
uint16_t inet_checksum(const uint8_t *p, uint32_t len);
uint32_t csum_add(uint32_t sum, const uint8_t *p, uint32_t len);   /* for pseudo-headers */
uint16_t csum_fold(uint32_t sum);
int  ip_is_local(uint32_t addr);       /* 127.x.x.x or our address */
int  ip_is_group(uint32_t addr);       /* a multicast group */
uint32_t ip_source(uint32_t dst);
int  ip_loopback_pending(void);
void ip_loopback_drain(void);
uint16_t pseudo_checksum(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t *p, uint32_t len);
int  icmp_echo(uint32_t dst, uint16_t id, uint16_t seq, uint32_t size, uint8_t ttl);

#define IP_ICMP 1
#define IP_TCP  6
#define IP_UDP  17

/* udp.c */
int  udp_send(uint32_t dst, uint16_t sport, uint16_t dport, const uint8_t *data, uint32_t len);
/* Calls of one kind waiting on one socket, answered in the order they came:
   several threads may accept or receive on one. */
#define WAITERS_MAX 16
struct waiter { int64_t client; uint32_t size; uint64_t deadline; };    /* deadline 0: none */
struct waiters { uint32_t n; struct waiter w[WAITERS_MAX]; };
int waiter_add(struct waiters *q, int64_t client, uint32_t size, uint32_t timeout_ms);   /* 0: full */
struct waiter waiter_next(struct waiters *q);               /* the first one, taken out */
int64_t waiter_late(struct waiters *q, uint64_t now);       /* one whose time is up, taken out; or -1 */
int waiter_drop(struct waiters *q, int64_t client, uint32_t *size);     /* 1: it was there */

void udp_input(uint32_t src, uint32_t dst, const uint8_t *p, uint32_t len);

/* dhcp.c */
#define DHCP_CLIENT_PORT 68
#define DHCP_SERVER_PORT 67
void dhcp_start(void);
void dhcp_renew(void);                  /* now: our name has changed */
extern char host_name[HOSTNAME_LEN + 1];    /* /etc/hostname */
void dhcp_stop(void);                   /* gives back the lease, if we hold one */
extern uint32_t dns_override;           /* /etc/network's dns=: used instead of DHCP's */
void dhcp_input(uint32_t src, const uint8_t *p, uint32_t len);
void dhcp_tick(void);

/* dns.c */
#define DNS_PORT        53
#define DNS_LOCAL_PORT  49153           /* our end of the queries */
void dns_input(uint32_t src, uint16_t sport, const uint8_t *p, uint32_t len);
void dns_resolve(int64_t client, const char *name);     /* answers with reply_resolved */
void dns_tick(void);

/* Socket handles: the kind in the top byte, then a generation (a closed
   handle's number does not fit the next socket in its slot), then the slot. */
#define HANDLE_TCP 1
#define HANDLE_UDP 2
/* Who made the call being served. `client` in the functions below is not the
   process but its call: what sys_reply takes to answer exactly that one,
   also later, when other threads of the program have made calls too. */
extern uint64_t caller_pid;
extern uint32_t caller_uid;

/* tcp.c */
struct net_request;
void tcp_input(uint32_t src, uint32_t dst, const uint8_t *seg, uint32_t len);
void tcp_call(int64_t client, struct net_request *rq, uint64_t len);   /* NET_TCP_* */
void tcp_cancel(int64_t client);        /* a signal for a waiting caller: RAT_EINTR */
int  tcp_poll(uint64_t pid, uint32_t handle, int events);
void tcp_owner_gone(uint64_t pid);
void tcp_tick(void);
int  tcp_known(uint32_t rip, uint16_t rport, uint16_t lport);  /* a connection (not a listener) */
uint64_t tcp_listener(uint16_t lport, uint32_t *uid);   /* who listens on our port: pid, or 0 */
void tcp_refuse(uint32_t src, uint32_t dst, const uint8_t *seg, uint32_t len);  /* a reset for it */

/* udp.c: sockets */
void udp_call(int64_t client, struct net_request *rq, uint64_t len);   /* NET_UDP_* */
void udp_cancel(int64_t client);
int  udp_poll(uint64_t pid, uint32_t handle, int events);
void udp_owner_gone(uint64_t pid);
uint64_t udp_bound(uint16_t lport, uint32_t *uid);      /* whose socket has our port: pid, or 0 */
void udp_tick(void);
extern uint32_t tcp_drop_every;         /* testing: netd --drop N */

/* netd.c */
void reply_resolved(int64_t client, int64_t status, uint32_t ip);
uint32_t random32(void);
int  ping_waiting(uint32_t ip, uint16_t id);   /* a ping to ip with that id waits for its answer */

/* fw.c */
void fw_load(void);                     /* /etc/firewall.conf, at start */
int  fw_in(const uint8_t *h, uint32_t hlen, uint32_t total);   /* 1: let it in */
/* A conversation a program starts: NET_FW_ALLOW, DROP or REJECT.
   icmp_type -1 unless ICMP; len: the bytes, for the counters; pid, uid:
   the program (its per-app rules). */
int  fw_out(uint8_t proto, uint32_t rip, uint16_t rport, uint16_t lport, int icmp_type, uint32_t len,
            uint64_t pid, uint32_t uid);
int64_t fw_status_error(int action);    /* what the program hears: RAT_EPERM, RAT_ECONNREFUSED */
void fw_tcp_closed(uint32_t rip, uint16_t rport, uint16_t lport);  /* tcp.c let one go */
uint32_t fw_dropped_from(uint32_t ip, uint64_t since);  /* TCP segments dropped quietly since then */
struct net_request;
void fw_call(int64_t client, struct net_request *rq, uint64_t len);    /* NET_FW_* */

#endif
