/*
 * arp.c - the Address Resolution Protocol (RFC 826).
 *
 * IPv4 names machines by IP address, Ethernet by MAC address. To send an
 * IP packet to a machine on our cable we need its MAC: we broadcast "who
 * has 10.0.2.2? tell 10.0.2.15", and the owner answers "10.0.2.2 is at
 * 52:54:00:12:35:00", to us alone. We keep the answers in a small cache,
 * so this happens once, not for every packet.
 *
 * Packets for a machine whose MAC we are still asking for wait in its
 * cache entry (one packet each -- enough for a ping, and TCP resends
 * anyway). We ask up to three times, a second apart, then give up and drop
 * the packet: "host unreachable".
 *
 * We also answer when someone asks for our own address, and learn the
 * asker's MAC from the question, since a reply to it usually follows.
 */

#include "netd.h"
#include "rat.h"

#define ARP_ENTRIES   16
#define ARP_TRIES     3
#define ARP_RETRY_MS  1000
#define ARP_LIFE_MS   (5 * 60 * 1000)   /* forget after 5 minutes: machines change */

enum { FREE, ASKING, KNOWN };

static struct entry {
    int state;
    uint32_t ip;
    uint8_t mac[6];
    uint64_t when;                      /* ASKING: the last question; KNOWN: the answer */
    int tries;
    uint32_t qlen;                      /* a packet waiting for the answer (0: none) */
    uint8_t queued[IP_MTU];
} cache[ARP_ENTRIES];

static struct entry *find(uint32_t ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (cache[i].state != FREE && cache[i].ip == ip)
            return &cache[i];
    return NULL;
}

/* A free entry, or else the oldest one (it is forgotten). */
static struct entry *take(void)
{
    struct entry *old = &cache[0];
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (cache[i].state == FREE) return &cache[i];
        if (cache[i].when < old->when) old = &cache[i];
    }
    old->state = FREE;
    old->qlen = 0;
    return old;
}

/* An ARP packet: 28 bytes after the Ethernet header. */
static void send_arp(uint16_t op, const uint8_t *to_mac, const uint8_t *target_mac, uint32_t target_ip)
{
    uint8_t a[28];
    put16(a + 0, 1);                    /* hardware: Ethernet */
    put16(a + 2, ETH_IPV4);             /* protocol: IPv4 */
    a[4] = 6;
    a[5] = 4;
    put16(a + 6, op);                   /* 1 = request, 2 = reply */
    memcpy(a + 8, nif.mac, 6);          /* sender: us */
    put32(a + 14, nif.ip);
    memcpy(a + 18, target_mac, 6);
    put32(a + 24, target_ip);
    stats.arp_out++;
    eth_send(to_mac, ETH_ARP, a, sizeof a);
}

uint32_t arp_list(struct net_arp_entry *out, uint32_t max)
{
    uint32_t n = 0;
    uint64_t now = now_ms();
    for (int i = 0; i < ARP_ENTRIES && n < max; i++) {
        struct entry *e = &cache[i];
        if (e->state == FREE) continue;
        out[n].ip = e->ip;
        memcpy(out[n].mac, e->mac, 6);
        out[n].state = e->state == KNOWN ? 2 : 1;
        out[n].tries = (uint8_t)e->tries;
        out[n].age_ms = (uint32_t)(now - e->when);
        out[n].queued = e->qlen;
        n++;
    }
    return n;
}

static void ask(struct entry *e)
{
    static const uint8_t unknown[6];
    send_arp(1, mac_broadcast, unknown, e->ip);
    e->when = now_ms();
    e->tries++;
    want_timer(e->when + ARP_RETRY_MS);
}

/* Remember that `ip` is at `mac`; send what was waiting for it. */
static void learn(uint32_t ip, const uint8_t *mac, int create)
{
    struct entry *e = find(ip);
    if (!e && !create) return;
    if (!e) {
        e = take();
        e->ip = ip;
        e->qlen = 0;
    }
    memcpy(e->mac, mac, 6);
    e->state = KNOWN;
    e->when = now_ms();
    e->tries = 0;
    if (e->qlen) {
        uint32_t n = e->qlen;
        e->qlen = 0;
        eth_send(e->mac, ETH_IPV4, e->queued, n);
    }
}

void arp_input(const uint8_t *a, uint32_t len)
{
    stats.arp_in++;
    if (len < 28 || get16(a) != 1 || get16(a + 2) != ETH_IPV4 || a[4] != 6 || a[5] != 4)
        return;
    uint16_t op = get16(a + 6);
    uint32_t sender_ip = get32(a + 14), target_ip = get32(a + 24);
    int for_us = target_ip == nif.ip && nif.ip;
    if (sender_ip)
        learn(sender_ip, a + 8, for_us);    /* new entries only for those who talk to us */
    if (op == 1 && for_us)
        send_arp(2, a + 8, a + 8, sender_ip);   /* "we are at our MAC" */
}

void arp_send_ip(uint32_t next_hop, const uint8_t *packet, uint32_t len)
{
    if (next_hop == 0xFFFFFFFF || next_hop == (nif.ip | ~nif.netmask)) {
        eth_send(mac_broadcast, ETH_IPV4, packet, len);     /* broadcast: no question needed */
        return;
    }
    if (ip_is_group(next_hop)) {        /* multicast: the MAC follows from the group (RFC 1112) */
        const uint8_t mac[6] = { 0x01, 0x00, 0x5E, (uint8_t)(next_hop >> 16 & 0x7F), (uint8_t)(next_hop >> 8), (uint8_t)next_hop };
        eth_send(mac, ETH_IPV4, packet, len);
        return;
    }
    struct entry *e = find(next_hop);
    if (e && e->state == KNOWN) {
        eth_send(e->mac, ETH_IPV4, packet, len);
        return;
    }
    if (!e) {
        e = take();
        e->state = ASKING;
        e->ip = next_hop;
        e->tries = 0;
        e->qlen = 0;
        ask(e);
    }
    if (len <= IP_MTU) {                /* the newest packet waits; an older one is dropped */
        memcpy(e->queued, packet, len);
        e->qlen = len;
    }
}

void arp_tick(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct entry *e = &cache[i];
        if (e->state == ASKING && now >= e->when + ARP_RETRY_MS) {
            if (e->tries >= ARP_TRIES) {
                e->state = FREE;        /* nobody answered: drop what waited */
                e->qlen = 0;
            } else {
                ask(e);
            }
        } else if (e->state == ASKING) {
            want_timer(e->when + ARP_RETRY_MS);
        } else if (e->state == KNOWN && now >= e->when + ARP_LIFE_MS) {
            e->state = FREE;
        }
    }
}
