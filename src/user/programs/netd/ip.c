/*
 * ip.c - IPv4 (RFC 791) and ICMP (RFC 792).
 *
 * An IPv4 packet is a 20-byte header (no options from us) and the payload:
 *
 *    0  version 4, header length (in 32-bit words: 5)
 *    1  type of service (0)
 *    2  total length, header included
 *    4  identification, 6 flags and fragment offset
 *    8  time to live (each router takes one off; 0: dropped)
 *    9  protocol: 1 ICMP, 6 TCP, 17 UDP
 *   10  header checksum
 *   12  source address, 16 destination address
 *
 * Routing is one decision: a destination on our own network (same address
 * under the netmask) is sent straight to it; anything else goes to the
 * router, which passes it on. ARP then finds the MAC of whichever it is.
 *
 * We do not reassemble fragments: a packet split on the way is dropped.
 * With our 1500-byte frames that only happens to very large packets.
 *
 * ICMP is IP's own messages. We answer an echo request (someone pings us)
 * with an echo reply holding the same data, and hand echo replies to the
 * pings that are waiting for them.
 */

#include "netd.h"
#include "rat.h"

static uint16_t next_id = 1;            /* identification of the packets we send */

/* The Internet checksum: the 16-bit ones' complement of the ones' complement
   sum of the data, read as big-endian 16-bit words. A header that includes
   its correct checksum sums to 0xFFFF, so checking is: does it come out 0? */
uint32_t csum_add(uint32_t sum, const uint8_t *p, uint32_t len)
{
    for (; len > 1; p += 2, len -= 2)
        sum += (uint32_t)(p[0] << 8 | p[1]);
    if (len)
        sum += (uint32_t)p[0] << 8;     /* an odd last byte, padded with 0 */
    return sum;
}

uint16_t csum_fold(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);     /* the carries go back in */
    return (uint16_t)~sum;
}

uint16_t inet_checksum(const uint8_t *p, uint32_t len) { return csum_fold(csum_add(0, p, len)); }

/* UDP and TCP checksums also cover a "pseudo-header": both addresses, the
   protocol and the length, as IP carries them. A segment delivered to the
   wrong machine (a damaged address) fails the check. */
uint16_t pseudo_checksum(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t *p, uint32_t len)
{
    uint8_t ph[12];
    put32(ph, src);
    put32(ph + 4, dst);
    ph[8] = 0;
    ph[9] = proto;
    put16(ph + 10, (uint16_t)len);
    return csum_fold(csum_add(csum_add(0, ph, 12), p, len));
}

/* ---- loopback ----------------------------------------------------------------
   A packet to ourselves -- 127.x.x.x, or our own address -- never reaches
   the card: it waits in this queue, and the main loop hands it to ip_input
   (ip_loopback_drain). Not at once: answering it would send again, and a
   conversation with ourselves would go ever deeper into the stack. */
#define LOOP_SLOTS 64
static struct { uint32_t len; uint8_t pkt[IP_MTU]; } loopq[LOOP_SLOTS];
static uint32_t loop_head, loop_count;
static int looped;                      /* ip_input is serving the queue: the firewall stands aside */

int ip_is_group(uint32_t a) { return a >> 28 == 0xE; }
int ip_is_local(uint32_t a) { return a >> 24 == 127 || (nif.ip && a == nif.ip); }

/* The source address of what we send to dst: 127.0.0.1 talks to itself. */
uint32_t ip_source(uint32_t dst) { return dst >> 24 == 127 ? dst : nif.ip; }

int ip_loopback_pending(void) { return loop_count != 0; }

void ip_loopback_drain(void)
{
    static uint8_t pkt[IP_MTU];
    while (loop_count) {
        uint32_t len = loopq[loop_head].len;
        memcpy(pkt, loopq[loop_head].pkt, len);     /* the slot may be reused meanwhile */
        loop_head = (loop_head + 1) % LOOP_SLOTS;
        loop_count--;
        looped = 1;
        ip_input(pkt, len);
        looped = 0;
    }
}

int ip_send(uint32_t dst, uint8_t proto, const uint8_t *payload, uint32_t len)
{
    /* Multicast stays on our network: 1, and 255 for the groups that are
       never routed (224.0.0.x: mDNS wants it, RFC 6762). We send to groups,
       to ask who is there; we join none, so answers must come to us. */
    return ip_send_ttl(dst, proto, payload, len, !ip_is_group(dst) ? 64 : dst >> 8 == 0xE00000 ? 255 : 1);
}

int ip_send_ttl(uint32_t dst, uint8_t proto, const uint8_t *payload, uint32_t len, uint8_t ttl)
{
    static uint8_t pkt[IP_MTU];
    int local = ip_is_local(dst);
    if ((!nif.ip && dst != 0xFFFFFFFF && !local) || len > IP_MTU - 20)
        return RAT_EINVAL;              /* without an address only broadcasts (DHCP) */
    uint8_t *h = pkt;
    h[0] = 0x45;                        /* version 4, 5 words of header */
    h[1] = 0;
    put16(h + 2, (uint16_t)(20 + len));
    put16(h + 4, next_id++);
    put16(h + 6, 0);                    /* may be fragmented, is not a fragment */
    h[8] = ttl;                         /* time to live: each router takes one off */
    h[9] = proto;
    put16(h + 10, 0);
    put32(h + 12, ip_source(dst));
    put32(h + 16, dst);
    put16(h + 10, inet_checksum(h, 20));
    memcpy(pkt + 20, payload, len);

    stats.ip_out++;
    if (local) {
        stats.loopback++;
        if (loop_count == LOOP_SLOTS)
            return 0;                   /* the queue is full: lost, as on a busy line */
        uint32_t t = (loop_head + loop_count++) % LOOP_SLOTS;
        loopq[t].len = 20 + len;
        memcpy(loopq[t].pkt, pkt, 20 + len);
        return 0;
    }
    int on_link = (dst & nif.netmask) == (nif.ip & nif.netmask) || dst == 0xFFFFFFFF || ip_is_group(dst);
    arp_send_ip(on_link ? dst : nif.router, pkt, 20 + len);
    /* A broadcast is for us too, as on any host: a game looking for
       servers on the LAN finds one running here. (Not DHCP's, before we
       have an address.) */
    if (nif.ip && (dst == 0xFFFFFFFF || dst == (nif.ip | ~nif.netmask)) && loop_count < LOOP_SLOTS) {
        uint32_t t = (loop_head + loop_count++) % LOOP_SLOTS;
        loopq[t].len = 20 + len;
        memcpy(loopq[t].pkt, pkt, 20 + len);
    }
    return 0;
}

/* ---- ICMP ------------------------------------------------------------------ */
#define ICMP_ECHO_REPLY   0
#define ICMP_ECHO_REQUEST 8

/* Echo request: type, code 0, checksum, identifier, sequence number, data. */
int icmp_echo(uint32_t dst, uint16_t id, uint16_t seq, uint32_t size, uint8_t ttl)
{
    static uint8_t m[8 + 1400];
    if (size > sizeof m - 8)
        return RAT_EINVAL;
    m[0] = ICMP_ECHO_REQUEST;
    m[1] = 0;
    put16(m + 2, 0);
    put16(m + 4, id);
    put16(m + 6, seq);
    for (uint32_t i = 0; i < size; i++)
        m[8 + i] = (uint8_t)(0x20 + i % 64);    /* any data: the answer echoes it */
    put16(m + 2, inet_checksum(m, 8 + size));
    stats.icmp_out++;
    return ip_send_ttl(dst, IP_ICMP, m, 8 + size, ttl ? ttl : 64);
}

static void icmp_input(uint32_t src, const uint8_t *m, uint32_t len, uint8_t ttl)
{
    if (len < 8 || inet_checksum(m, len) != 0)
        return;
    stats.icmp_in++;
    if (m[0] == ICMP_ECHO_REQUEST) {
        static uint8_t r[IP_MTU];
        if (len > IP_MTU - 20) return;
        memcpy(r, m, len);              /* the same identifier, sequence and data */
        r[0] = ICMP_ECHO_REPLY;
        put16(r + 2, 0);
        put16(r + 2, inet_checksum(r, len));
        stats.icmp_out++;
        ip_send(src, IP_ICMP, r, len);
    } else if (m[0] == ICMP_ECHO_REPLY) {
        ping_answered(src, get16(m + 4), get16(m + 6), ttl);
    } else if ((m[0] == NET_ICMP_TIME_EXCEEDED || m[0] == NET_ICMP_UNREACHABLE) && len >= 8 + 20 + 8) {
        /* An error about a packet of ours: after the 8-byte ICMP header
           comes that packet's IP header and its first 8 bytes -- for an
           echo request of ours, its identifier and sequence number. */
        const uint8_t *o = m + 8;
        uint32_t ohl = (uint32_t)(o[0] & 0x0F) * 4;
        if (ohl < 20 || 8 + ohl + 8 > len || o[9] != IP_ICMP) return;
        const uint8_t *oi = o + ohl;
        if (oi[0] != ICMP_ECHO_REQUEST) return;
        ping_error(src, get32(o + 16), get16(oi + 4), get16(oi + 6), m[0], m[1], ttl);
    }
}

void ip_input(const uint8_t *h, uint32_t len)
{
    if (len < 20 || (h[0] >> 4) != 4)
        return;
    uint32_t hlen = (uint32_t)(h[0] & 0x0F) * 4, total = get16(h + 2);
    if (hlen < 20 || total < hlen || total > len || inet_checksum(h, hlen) != 0) {
        stats.ip_dropped++;
        return;                         /* broken, or cut short */
    }
    if (get16(h + 6) & 0x3FFF) {
        stats.ip_dropped++;
        return;                         /* a fragment (more follow, or an offset): dropped */
    }
    uint32_t src = get32(h + 12), dst = get32(h + 16);
    if (!looped && (src >> 24 == 127 || dst >> 24 == 127)) {
        stats.ip_dropped++;             /* 127.x.x.x never comes from outside: who */
        return;                         /* listens there trusts that it is this PC */
    }
    /* For us, or a broadcast. Before DHCP has given us an address we take
       everything: the DHCP server may send its offer to the address it is
       offering. */
    int local = ip_is_local(dst);
    if (nif.ip && !local && dst != 0xFFFFFFFF && dst != (nif.ip | ~nif.netmask)) {
        stats.ip_dropped++;
        return;                         /* not for us (we route nothing) */
    }
    stats.ip_in++;
    if (!looped && !fw_in(h, hlen, total))
        return;                         /* the firewall: not allowed (fw.c) */
    if (h[9] == IP_ICMP && (nif.ip || local))
        icmp_input(src, h + hlen, total - hlen, h[8]);
    else if (h[9] == IP_UDP)
        udp_input(src, dst, h + hlen, total - hlen);
    else if (h[9] == IP_TCP && (nif.ip || local))
        tcp_input(src, dst, h + hlen, total - hlen);
}
