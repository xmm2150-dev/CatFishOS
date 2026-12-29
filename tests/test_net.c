/*
 * test_net.c - Host ASan/UBSan test suite for CatFishOS dual-stack lwIP 2.2.1
 * integration (src/kernel/net.c): ARP, IPv4, ICMP, DHCPv4, DNS A, TCPv4,
 * IPv6 link-local/DAD, SLAAC/RA + RDNSS, NDP NS/NA, ICMPv6 ping6, DNS AAAA,
 * and TCP/HTTP over IPv6.
 */
#include "net.h"
#include "wifi.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_local_mac[6] = { 0x00, 0x03, 0x7F, 0x05, 0xC0, 0x06 };
static uint8_t g_gw_mac[6]    = { 0xBE, 0x07, 0x1D, 0xBC, 0x1A, 0x5F };

struct tx_pkt {
    uint8_t  dst[6];
    uint16_t ethertype;
    uint8_t  data[1600];
    uint16_t len;
};

#define TX_RING_CAP 32U
static struct tx_pkt g_tx[TX_RING_CAP];
static uint32_t g_tx_head;
static uint32_t g_tx_tail;

static uint16_t r_be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t r_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
static void w_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void w_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static uint16_t cksum_calc(const uint8_t *d, uint32_t len) {
    uint32_t s = 0U, i = 0U;
    while (i + 1U < len) { s += r_be16(d + i); i += 2U; }
    if (i < len) { s += (uint32_t)d[i] << 8; }
    while (s >> 16) { s = (s & 0xFFFFU) + (s >> 16); }
    return (uint16_t)(~s & 0xFFFFU);
}

static uint16_t cksum_pseudo4(uint32_t src, uint32_t dst, uint8_t proto,
                              const uint8_t *d, uint32_t len) {
    uint32_t s = (src >> 16) + (src & 0xFFFFU) + (dst >> 16) + (dst & 0xFFFFU) + proto + len;
    uint32_t i = 0U;
    while (i + 1U < len) { s += r_be16(d + i); i += 2U; }
    if (i < len) { s += (uint32_t)d[i] << 8; }
    while (s >> 16) { s = (s & 0xFFFFU) + (s >> 16); }
    return (uint16_t)(~s & 0xFFFFU);
}

static uint16_t cksum_pseudo6(const uint8_t src[16], const uint8_t dst[16],
                              uint8_t nh, const uint8_t *d, uint32_t len) {
    uint32_t s = 0U;
    for (uint32_t i = 0U; i < 16U; i += 2U) {
        s += r_be16(src + i);
        s += r_be16(dst + i);
    }
    s += (len >> 16) + (len & 0xFFFFU) + (uint32_t)nh;
    uint32_t i = 0U;
    while (i + 1U < len) { s += r_be16(d + i); i += 2U; }
    if (i < len) { s += (uint32_t)d[i] << 8; }
    while (s >> 16) { s = (s & 0xFFFFU) + (s >> 16); }
    return (uint16_t)(~s & 0xFFFFU);
}

/* Mock Wi-Fi hooks needed by net.c */
void wifi_get_state(struct wifi_state *out) {
    memset(out, 0, sizeof(*out));
    memcpy(out->mac_addr, g_local_mac, 6);
    out->link_state = WIFI_STATE_CONNECTED;
}
void wifi_set_eth_rx_cb(wifi_eth_rx_cb_t cb, void *ctx) { (void)cb; (void)ctx; }
int wifi_send_eth_frame(const uint8_t dst[6], uint16_t ethertype,
                        const uint8_t *payload, uint16_t len) {
    assert(g_tx_tail - g_tx_head < TX_RING_CAP);
    struct tx_pkt *t = &g_tx[g_tx_tail++ % TX_RING_CAP];
    memcpy(t->dst, dst, 6);
    t->ethertype = ethertype;
    memcpy(t->data, payload, len);
    t->len = len;
    return WIFI_OK;
}

static void clear_tx(void) {
    g_tx_head = 0U;
    g_tx_tail = 0U;
}

static struct tx_pkt *pop_tx_match(uint16_t ethertype, uint8_t proto) {
    uint32_t saved = g_tx_head;
    while (g_tx_head < g_tx_tail) {
        struct tx_pkt *t = &g_tx[g_tx_head++ % TX_RING_CAP];
        if (t->ethertype != ethertype) {
            continue;
        }
        if (ethertype == NET_ETH_ARP && proto == 0U) {
            return t;
        }
        if (ethertype == NET_ETH_IPV4 && t->len >= 20U && t->data[9] == proto) {
            return t;
        }
        if (ethertype == NET_ETH_IPV6 && t->len >= 40U && t->data[6] == proto) {
            return t;
        }
    }
    g_tx_head = saved;
    return NULL;
}

static struct tx_pkt *pop_tx_icmp6(uint8_t type) {
    uint32_t saved = g_tx_head;
    while (g_tx_head < g_tx_tail) {
        struct tx_pkt *t = &g_tx[g_tx_head++ % TX_RING_CAP];
        if (t->ethertype == NET_ETH_IPV6 && t->len >= 44U &&
            t->data[6] == NET_PROTO_ICMPV6 && t->data[40] == type) {
            return t;
        }
    }
    g_tx_head = saved;
    return NULL;
}

static void advance_ms(uint32_t *now_ms, uint32_t total_ms, uint32_t step_ms) {
    uint32_t elapsed = 0U;
    while (elapsed < total_ms) {
        uint32_t dt = (total_ms - elapsed < step_ms) ? (total_ms - elapsed) : step_ms;
        *now_ms += dt;
        elapsed += dt;
        net_tick(*now_ms);
    }
}

static void inject_ip4(uint32_t src, uint32_t dst, uint8_t proto, uint8_t ttl,
                       const uint8_t *payld, uint16_t plen) {
    uint8_t ip[1500];
    ip[0] = 0x45; ip[1] = 0;
    w_be16(ip + 2, (uint16_t)(20 + plen));
    w_be16(ip + 4, 1); w_be16(ip + 6, 0);
    ip[8] = ttl; ip[9] = proto; w_be16(ip + 10, 0);
    w_be32(ip + 12, src); w_be32(ip + 16, dst);
    w_be16(ip + 10, cksum_calc(ip, 20));
    memcpy(ip + 20, payld, plen);
    net_rx_eth(g_gw_mac, g_local_mac, NET_ETH_IPV4, ip, (uint16_t)(20 + plen));
}

static void inject_ip6(const uint8_t src[16], const uint8_t dst[16],
                       const uint8_t eth_dst[6], uint8_t nh, uint8_t hlim,
                       const uint8_t *payld, uint16_t plen) {
    uint8_t ip6[1500];
    ip6[0] = 0x60; ip6[1] = 0; ip6[2] = 0; ip6[3] = 0;
    w_be16(ip6 + 4, plen);
    ip6[6] = nh;
    ip6[7] = hlim;
    memcpy(ip6 + 8, src, 16);
    memcpy(ip6 + 24, dst, 16);
    memcpy(ip6 + 40, payld, plen);
    net_rx_eth(g_gw_mac, eth_dst, NET_ETH_IPV6, ip6, (uint16_t)(40 + plen));
}

static void inject_icmp6(const uint8_t src[16], const uint8_t dst[16],
                         const uint8_t eth_dst[6], uint8_t hlim,
                         uint8_t *msg, uint16_t len) {
    w_be16(msg + 2, 0U);
    w_be16(msg + 2, cksum_pseudo6(src, dst, NET_PROTO_ICMPV6, msg, len));
    inject_ip6(src, dst, eth_dst, NET_PROTO_ICMPV6, hlim, msg, len);
}

static void inject_arp(uint16_t op, const uint8_t smac[6], uint32_t sip,
                       const uint8_t tmac[6], uint32_t tip) {
    uint8_t a[28];
    w_be16(a + 0, 1); w_be16(a + 2, 0x0800); a[4] = 6; a[5] = 4; w_be16(a + 6, op);
    memcpy(a + 8, smac, 6); w_be32(a + 14, sip);
    memcpy(a + 18, tmac, 6); w_be32(a + 24, tip);
    net_rx_eth(smac, g_local_mac, NET_ETH_ARP, a, sizeof(a));
}

static void inject_udp4(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport,
                        const uint8_t *d, uint16_t len) {
    uint8_t u[1400];
    w_be16(u + 0, sport); w_be16(u + 2, dport); w_be16(u + 4, (uint16_t)(8 + len));
    w_be16(u + 6, 0);
    memcpy(u + 8, d, len);
    w_be16(u + 6, cksum_pseudo4(src, dst, NET_PROTO_UDP, u, (uint16_t)(8 + len)));
    inject_ip4(src, dst, NET_PROTO_UDP, 64, u, (uint16_t)(8 + len));
}

static void inject_udp6(const uint8_t src[16], uint16_t sport,
                        const uint8_t dst[16], uint16_t dport,
                        const uint8_t *d, uint16_t len) {
    uint8_t u[1400];
    w_be16(u + 0, sport); w_be16(u + 2, dport); w_be16(u + 4, (uint16_t)(8 + len));
    w_be16(u + 6, 0);
    memcpy(u + 8, d, len);
    w_be16(u + 6, cksum_pseudo6(src, dst, NET_PROTO_UDP, u, (uint16_t)(8 + len)));
    inject_ip6(src, dst, g_local_mac, NET_PROTO_UDP, 64, u, (uint16_t)(8 + len));
}

static void test_parse_fmt(void) {
    uint32_t ip = 0U;
    assert(net_parse_ip4("192.168.1.42", &ip) == NET_OK && ip == net_ip4(192, 168, 1, 42));
    assert(net_parse_ip4("256.0.0.1", &ip) == NET_ERR_INVAL);
    assert(net_parse_ip4("1.2.3", &ip) == NET_ERR_INVAL);
    char sbuf[NET_IP6_STR_MAX];
    net_fmt_ip4(ip, sbuf, sizeof(sbuf));
    assert(strcmp(sbuf, "192.168.1.42") == 0);

    uint8_t ip6[16];
    assert(net_parse_ip6("2001:db8::1", ip6) == NET_OK);
    assert(ip6[0] == 0x20U && ip6[1] == 0x01U && ip6[2] == 0x0DU && ip6[3] == 0xB8U && ip6[15] == 0x01U);
    net_fmt_ip6(ip6, sbuf, sizeof(sbuf));
    assert(strcmp(sbuf, "2001:DB8::1") == 0 || strcmp(sbuf, "2001:db8::1") == 0);

    assert(net_parse_ip6("::1", ip6) == NET_OK && ip6[15] == 1U && ip6[0] == 0U);
    assert(net_parse_ip6("2001:db8:::1", ip6) == NET_ERR_INVAL);
    assert(net_parse_ip6("not-an-ip", ip6) == NET_ERR_INVAL);

    struct net_ip_addr addr;
    assert(net_parse_addr("1.1.1.1", &addr) == NET_OK && !addr.is_ip6 && addr.u.ip4 == net_ip4(1, 1, 1, 1));
    assert(net_parse_addr("2606:4700:4700::1111", &addr) == NET_OK && addr.is_ip6);
    net_fmt_addr(&addr, sbuf, sizeof(sbuf));
    assert(strcmp(sbuf, "2606:4700:4700::1111") == 0);
}

static void test_ipv4_stack(void) {
    uint32_t now = 1000U;
    net_init();
    clear_tx();
    net_tick(now);

    /* DHCPv4 full exchange */
    assert(net_dhcp_start(now) == NET_OK);
    struct tx_pkt *disc = pop_tx_match(NET_ETH_IPV4, NET_PROTO_UDP);
    assert(disc != NULL && disc->len >= 28U + 300U);
    assert(disc->data[28 + 240 + 2] == 1U); /* DHCPDISCOVER */
    uint32_t xid = r_be32(disc->data + 28 + 4);

    uint8_t offer[300];
    memset(offer, 0, sizeof(offer));
    offer[0] = 2; offer[1] = 1; offer[2] = 6;
    w_be32(offer + 4, xid);
    w_be32(offer + 16, net_ip4(192, 168, 0, 100));
    memcpy(offer + 28, g_local_mac, 6);
    w_be32(offer + 236, 0x63825363U);
    uint32_t o = 240;
    offer[o++] = 53; offer[o++] = 1; offer[o++] = 2; /* OFFER */
    offer[o++] = 54; offer[o++] = 4; w_be32(offer + o, net_ip4(192, 168, 0, 1)); o += 4;
    offer[o++] = 1;  offer[o++] = 4; w_be32(offer + o, net_ip4(255, 255, 255, 0)); o += 4;
    offer[o++] = 3;  offer[o++] = 4; w_be32(offer + o, net_ip4(192, 168, 0, 1)); o += 4;
    offer[o++] = 6;  offer[o++] = 4; w_be32(offer + o, net_ip4(1, 1, 1, 1)); o += 4;
    offer[o++] = 51; offer[o++] = 4; w_be32(offer + o, 3600U); o += 4;
    offer[o++] = 255;
    inject_udp4(net_ip4(192, 168, 0, 1), 67, 0xFFFFFFFFU, 68, offer, (uint16_t)o);

    struct tx_pkt *req = pop_tx_match(NET_ETH_IPV4, NET_PROTO_UDP);
    assert(req != NULL && req->data[28 + 240 + 2] == 3U); /* DHCPREQUEST */

    offer[242] = 5; /* DHCPACK */
    inject_udp4(net_ip4(192, 168, 0, 1), 67, 0xFFFFFFFFU, 68, offer, (uint16_t)o);

    struct net_state st;
    net_get_state(&st);
    assert(st.dhcp_state == NET_DHCP_BOUND);
    assert(st.ip == net_ip4(192, 168, 0, 100));
    assert(st.gw == net_ip4(192, 168, 0, 1));
    assert(st.dns == net_ip4(1, 1, 1, 1));
    assert(st.lease_s == 3600U);

    /* ARP request -> auto reply + pending ping queued on ARP miss */
    clear_tx();
    uint8_t zero[6] = { 0 };
    inject_arp(1U, g_gw_mac, net_ip4(192, 168, 0, 50), zero, st.ip);
    struct tx_pkt *arpr = pop_tx_match(NET_ETH_ARP, 0U);
    assert(arpr != NULL && r_be16(arpr->data + 6) == 2U);

    assert(net_arp_has(net_ip4(192, 168, 0, 1)) == 0);
    now = 1050U;
    assert(net_ping_start(net_ip4(192, 168, 0, 1), 1U, now) == NET_OK);
    struct tx_pkt *arp_q = pop_tx_match(NET_ETH_ARP, 0U);
    assert(arp_q != NULL && r_be16(arp_q->data + 6) == 1U);

    inject_arp(2U, g_gw_mac, net_ip4(192, 168, 0, 1), g_local_mac, st.ip);
    assert(net_arp_has(net_ip4(192, 168, 0, 1)) == 1);
    struct tx_pkt *echo_tx = pop_tx_match(NET_ETH_IPV4, NET_PROTO_ICMP);
    assert(echo_tx != NULL);

    /* ARP prefetch */
    clear_tx();
    assert(net_arp_prefetch(net_ip4(192, 168, 0, 1)) == NET_OK);
    assert(pop_tx_match(NET_ETH_ARP, 0U) == NULL); /* already cached */
    assert(net_arp_prefetch(net_ip4(192, 168, 0, 2)) == NET_OK);
    struct tx_pkt *pref = pop_tx_match(NET_ETH_ARP, 0U);
    assert(pref != NULL && r_be16(pref->data + 6) == 1U);

    /* Echo Reply */
    uint8_t erep[40];
    memcpy(erep, echo_tx->data + 20, 40);
    erep[0] = 0U; w_be16(erep + 2, 0U); w_be16(erep + 2, cksum_calc(erep, 40));
    now = 1062U;
    net_tick(now);
    inject_ip4(net_ip4(192, 168, 0, 1), st.ip, NET_PROTO_ICMP, 64, erep, 40);
    uint32_t rtt = 0U; uint8_t ttl = 0U;
    assert(net_ping_poll(&rtt, &ttl) == 1 && rtt == 12U && ttl == 64U);

    /* Incoming Echo Request -> auto Echo Reply */
    clear_tx();
    uint8_t ereq[16];
    memset(ereq, 0, sizeof(ereq));
    ereq[0] = 8U; w_be16(ereq + 4, 0x1234U); w_be16(ereq + 6, 7U);
    w_be16(ereq + 2, cksum_calc(ereq, sizeof(ereq)));
    inject_ip4(net_ip4(192, 168, 0, 1), st.ip, NET_PROTO_ICMP, 64, ereq, sizeof(ereq));
    struct tx_pkt *srv_rep = pop_tx_match(NET_ETH_IPV4, NET_PROTO_ICMP);
    assert(srv_rep != NULL && srv_rep->data[20] == 0U && cksum_calc(srv_rep->data + 20, 16) == 0U);

    /* Invalid ARP checks (filtered in net_eth_rx_bridge before lwIP) */
    uint8_t mcast_mac[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
    uint8_t spoof_mac[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01 };
    inject_arp(2U, zero, net_ip4(192, 168, 0, 55), g_local_mac, st.ip);
    assert(net_arp_has(net_ip4(192, 168, 0, 55)) == 0);
    inject_arp(2U, mcast_mac, net_ip4(192, 168, 0, 56), g_local_mac, st.ip);
    assert(net_arp_has(net_ip4(192, 168, 0, 56)) == 0);
    inject_arp(2U, spoof_mac, st.ip, g_local_mac, st.ip);
    assert(net_arp_has(st.ip) == 0);

    /* DNS A query & compressed-name response */
    clear_tx();
    now = 1100U;
    assert(net_dns_start("example.com", now) == NET_OK);
    struct tx_pkt *dnsq = pop_tx_match(NET_ETH_IPV4, NET_PROTO_UDP);
    assert(dnsq != NULL);
    uint16_t dns_sport = r_be16(dnsq->data + 20);
    uint16_t dns_txid = r_be16(dnsq->data + 28);
    uint8_t drep[96];
    memset(drep, 0, sizeof(drep));
    w_be16(drep + 0, dns_txid);
    w_be16(drep + 2, 0x8180U);
    w_be16(drep + 4, 1U); w_be16(drep + 6, 1U);
    uint32_t dlen = dnsq->len - 28U - 12U;
    memcpy(drep + 12, dnsq->data + 40, dlen);
    uint32_t ro = 12U + dlen;
    drep[ro++] = 0xC0U; drep[ro++] = 0x0CU;
    w_be16(drep + ro, 1U); ro += 2; /* A */
    w_be16(drep + ro, 1U); ro += 2; /* IN */
    w_be32(drep + ro, 60U); ro += 4;
    w_be16(drep + ro, 4U); ro += 2;
    w_be32(drep + ro, net_ip4(93, 184, 216, 34)); ro += 4;
    inject_udp4(net_ip4(1, 1, 1, 1), 53, st.ip, dns_sport, drep, (uint16_t)ro);
    uint32_t ans = 0U;
    assert(net_dns_poll(&ans) == 1 && ans == net_ip4(93, 184, 216, 34));

    /* TCPv4 3-way handshake, HTTP GET/200, graceful FIN close */
    clear_tx();
    uint32_t peer_ip = net_ip4(93, 184, 216, 34);
    now = 1200U;
    assert(net_tcp_connect(peer_ip, 80U, now) == NET_OK);
    struct tx_pkt *syn = pop_tx_match(NET_ETH_IPV4, NET_PROTO_TCP);
    assert(syn != NULL && (syn->data[33] & 0x02U) != 0U);
    uint16_t tcp_sport = r_be16(syn->data + 20);
    uint32_t cli_isn = r_be32(syn->data + 24);

    uint8_t seg[128];
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x5000U); w_be32(seg + 8, cli_isn + 1U);
    seg[12] = 0x50U; seg[13] = 0x12U; /* SYN|ACK */
    w_be16(seg + 14, 4096U);
    w_be16(seg + 16, cksum_pseudo4(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip4(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    struct tx_pkt *ack1 = pop_tx_match(NET_ETH_IPV4, NET_PROTO_TCP);
    assert(ack1 != NULL && (ack1->data[33] & 0x10U) != 0U && net_tcp_is_established());

    const char *http_get = "GET / HTTP/1.0\r\n\r\n";
    assert(net_tcp_send((const uint8_t *)http_get, (uint16_t)strlen(http_get), 1210U) ==
           (int)strlen(http_get));
    struct tx_pkt *txd = pop_tx_match(NET_ETH_IPV4, NET_PROTO_TCP);
    assert(txd != NULL && (txd->data[33] & 0x18U) == 0x18U);

    const char *http_ok = "HTTP/1.0 200 OK\r\n\r\nHi";
    uint16_t hlen = (uint16_t)strlen(http_ok);
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x5001U); w_be32(seg + 8, cli_isn + 1U + (uint32_t)strlen(http_get));
    seg[12] = 0x50U; seg[13] = 0x19U; /* FIN|PSH|ACK */
    w_be16(seg + 14, 4096U);
    memcpy(seg + 20, http_ok, hlen);
    w_be16(seg + 16, cksum_pseudo4(peer_ip, st.ip, NET_PROTO_TCP, seg, (uint16_t)(20 + hlen)));
    inject_ip4(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, (uint16_t)(20 + hlen));

    uint8_t rbuf[64];
    uint16_t got = net_tcp_recv(rbuf, sizeof(rbuf));
    assert(got == hlen && memcmp(rbuf, http_ok, hlen) == 0);
    assert(net_tcp_peer_closed() == 1);
    clear_tx();
    net_tcp_close(1220U);
    struct tx_pkt *fin_tx = pop_tx_match(NET_ETH_IPV4, NET_PROTO_TCP);
    assert(fin_tx != NULL && (fin_tx->data[33] & 0x01U) != 0U);
}

static void test_ipv6_stack(void) {
    uint32_t now = 10000U;
    net_init();
    clear_tx();
    net_tick(now);
    net_link_up();

    /* Expect link-local EUI-64 address to become valid after DAD (~1.5s) and RS to be sent (<=4s). */
    advance_ms(&now, 5000U, 250U);
    struct net_state st;
    net_get_state(&st);
    assert(st.ip6_ll_valid == 1U);
    assert(st.ip6_ll[0] == 0xFEU && st.ip6_ll[1] == 0x80U);
    assert(st.ip6_ll[8] == (uint8_t)(g_local_mac[0] ^ 0x02U));
    assert(st.ip6_ll[11] == 0xFFU && st.ip6_ll[12] == 0xFEU);
    assert(pop_tx_icmp6(133U) != NULL); /* Router Solicitation */

    /* Inject Router Advertisement with Prefix Info (2001:db8:1::/64) + RDNSS (2001:db8:1::53). */
    uint8_t gw_ll[16], all_nodes[16], dns6[16], peer6[16];
    assert(net_parse_ip6("fe80::1", gw_ll) == NET_OK);
    assert(net_parse_ip6("ff02::1", all_nodes) == NET_OK);
    assert(net_parse_ip6("2001:db8:1::53", dns6) == NET_OK);
    assert(net_parse_ip6("2001:db8:1::100", peer6) == NET_OK);

    uint8_t ra[80];
    memset(ra, 0, sizeof(ra));
    ra[0] = 134U; /* RA */
    ra[4] = 64U;  /* cur hop limit */
    ra[5] = 0x00U;
    w_be16(ra + 6, 1800U); /* router lifetime */
    /* Option 1: Source Link-Layer Address (8 B) at offset 16 */
    ra[16] = 1U; ra[17] = 1U;
    memcpy(ra + 18, g_gw_mac, 6);
    /* Option 3: Prefix Information (32 B) at offset 24 */
    ra[24] = 3U; ra[25] = 4U;
    ra[26] = 64U;  /* prefix length */
    ra[27] = 0xC0U; /* L=1, A=1 */
    w_be32(ra + 28, 86400U); /* valid lifetime */
    w_be32(ra + 32, 14400U); /* preferred lifetime */
    uint8_t pfx[16];
    assert(net_parse_ip6("2001:db8:1::", pfx) == NET_OK);
    memcpy(ra + 40, pfx, 16);
    /* Option 25: RDNSS (24 B) at offset 56 */
    ra[56] = 25U; ra[57] = 3U;
    w_be32(ra + 60, 600U); /* lifetime */
    memcpy(ra + 64, dns6, 16);

    uint8_t mcast_eth[6] = { 0x33U, 0x33U, 0x00U, 0x00U, 0x00U, 0x01U };
    inject_icmp6(gw_ll, all_nodes, mcast_eth, 255U, ra, sizeof(ra));

    advance_ms(&now, 2500U, 250U);
    net_get_state(&st);
    assert(st.ip6_global_valid == 1U);
    assert(memcmp(st.ip6_global, pfx, 8) == 0);
    assert(st.ip6_dns_valid == 1U);
    assert(memcmp(st.ip6_dns, dns6, 16) == 0);

    /* Incoming Neighbor Solicitation for our global IPv6 -> auto NA. */
    clear_tx();
    uint8_t ns[32];
    memset(ns, 0, sizeof(ns));
    ns[0] = 135U; /* NS */
    memcpy(ns + 8, st.ip6_global, 16);
    ns[24] = 1U; ns[25] = 1U;
    memcpy(ns + 26, g_gw_mac, 6);
    inject_icmp6(peer6, st.ip6_global, g_local_mac, 255U, ns, sizeof(ns));
    struct tx_pkt *na_tx = pop_tx_icmp6(136U);
    assert(na_tx != NULL);

    /* ping6 to peer6 -> Echo Request, reply -> RTT/hop-limit */
    clear_tx();
    uint32_t ping_t0 = now;
    assert(net_ping6_start(peer6, 1U, ping_t0) == NET_OK);
    struct tx_pkt *echo6_tx = pop_tx_icmp6(128U);
    if (echo6_tx == NULL) {
        /* If NDP queued the echo packet, inject NA first. */
        struct tx_pkt *ns_tx = pop_tx_icmp6(135U);
        assert(ns_tx != NULL);
        uint8_t na[32];
        memset(na, 0, sizeof(na));
        na[0] = 136U;
        na[4] = 0x60U; /* S=1, O=1 */
        memcpy(na + 8, peer6, 16);
        na[24] = 2U; na[25] = 1U;
        memcpy(na + 26, g_gw_mac, 6);
        inject_icmp6(peer6, st.ip6_global, g_local_mac, 255U, na, sizeof(na));
        echo6_tx = pop_tx_icmp6(128U);
    }
    assert(echo6_tx != NULL);
    uint8_t erep6[40];
    memcpy(erep6, echo6_tx->data + 40, 40);
    erep6[0] = 129U; /* Echo Reply */
    now = ping_t0 + 18U;
    net_tick(now);
    inject_icmp6(peer6, st.ip6_global, g_local_mac, 64U, erep6, 40);
    uint32_t rtt = 0U; uint8_t hlim = 0U;
    assert(net_ping_poll(&rtt, &hlim) == 1 && rtt == 18U && hlim == 64U);
    net_get_state(&st);
    assert(st.last_ping_ok == 1U && st.last_ping_is_ip6 == 1U);
    assert(memcmp(st.last_ping_ip6, peer6, 16) == 0);

    /* Incoming ICMPv6 Echo Request -> auto Echo Reply */
    clear_tx();
    uint8_t ereq6[16];
    memset(ereq6, 0, sizeof(ereq6));
    ereq6[0] = 128U; w_be16(ereq6 + 4, 0x5678U); w_be16(ereq6 + 6, 3U);
    inject_icmp6(peer6, st.ip6_global, g_local_mac, 64U, ereq6, sizeof(ereq6));
    struct tx_pkt *auto_rep6 = pop_tx_icmp6(129U);
    assert(auto_rep6 != NULL);

    /* DNS AAAA query -> response (reply NA for RDNSS server if queued by NDP) */
    clear_tx();
    assert(net_dns_start_family("ipv6.example.com", 1, now) == NET_OK);
    struct tx_pkt *dns6q = pop_tx_match(NET_ETH_IPV6, NET_PROTO_UDP);
    if (dns6q == NULL) {
        struct tx_pkt *ns_dns = pop_tx_icmp6(135U);
        assert(ns_dns != NULL);
        uint8_t na_dns[32];
        memset(na_dns, 0, sizeof(na_dns));
        na_dns[0] = 136U;
        na_dns[4] = 0x60U; /* S=1, O=1 */
        memcpy(na_dns + 8, dns6, 16);
        na_dns[24] = 2U; na_dns[25] = 1U;
        memcpy(na_dns + 26, g_gw_mac, 6);
        inject_icmp6(dns6, st.ip6_global, g_local_mac, 255U, na_dns, sizeof(na_dns));
        dns6q = pop_tx_match(NET_ETH_IPV6, NET_PROTO_UDP);
    }
    assert(dns6q != NULL);
    uint16_t dns6_sport = r_be16(dns6q->data + 40);
    uint16_t dns6_txid = r_be16(dns6q->data + 48);
    uint8_t drep6[128];
    memset(drep6, 0, sizeof(drep6));
    w_be16(drep6 + 0, dns6_txid);
    w_be16(drep6 + 2, 0x8180U);
    w_be16(drep6 + 4, 1U); w_be16(drep6 + 6, 1U);
    uint32_t dlen = dns6q->len - 48U - 12U;
    memcpy(drep6 + 12, dns6q->data + 60, dlen);
    uint32_t ro = 12U + dlen;
    drep6[ro++] = 0xC0U; drep6[ro++] = 0x0CU;
    w_be16(drep6 + ro, 28U); ro += 2; /* AAAA */
    w_be16(drep6 + ro, 1U); ro += 2;  /* IN */
    w_be32(drep6 + ro, 60U); ro += 4;
    w_be16(drep6 + ro, 16U); ro += 2;
    memcpy(drep6 + ro, peer6, 16); ro += 16;
    inject_udp6(dns6, 53U, st.ip6_global, dns6_sport, drep6, (uint16_t)ro);
    struct net_ip_addr ans6;
    assert(net_dns_poll_addr(&ans6) == 1 && ans6.is_ip6 == 1U &&
           memcmp(ans6.u.ip6, peer6, 16) == 0);

    /* TCP / HTTP over IPv6 */
    clear_tx();
    assert(net_tcp_connect6(peer6, 80U, now) == NET_OK);
    struct tx_pkt *syn6 = pop_tx_match(NET_ETH_IPV6, NET_PROTO_TCP);
    assert(syn6 != NULL && (syn6->data[53] & 0x02U) != 0U);
    uint16_t sport6 = r_be16(syn6->data + 40);
    uint32_t isn6 = r_be32(syn6->data + 44);

    uint8_t seg6[128];
    memset(seg6, 0, 20);
    w_be16(seg6 + 0, 80U); w_be16(seg6 + 2, sport6);
    w_be32(seg6 + 4, 0x9000U); w_be32(seg6 + 8, isn6 + 1U);
    seg6[12] = 0x50U; seg6[13] = 0x12U; /* SYN|ACK */
    w_be16(seg6 + 14, 4096U);
    w_be16(seg6 + 16, cksum_pseudo6(peer6, st.ip6_global, NET_PROTO_TCP, seg6, 20));
    inject_ip6(peer6, st.ip6_global, g_local_mac, NET_PROTO_TCP, 56U, seg6, 20);
    assert(net_tcp_is_established());

    const char *req6 = "GET /v6 HTTP/1.0\r\n\r\n";
    assert(net_tcp_send((const uint8_t *)req6, (uint16_t)strlen(req6), now + 5U) ==
           (int)strlen(req6));
    assert(pop_tx_match(NET_ETH_IPV6, NET_PROTO_TCP) != NULL);

    const char *ok6 = "HTTP/1.0 200 OK\r\n\r\nv6ok";
    uint16_t ok6_len = (uint16_t)strlen(ok6);
    memset(seg6, 0, 20);
    w_be16(seg6 + 0, 80U); w_be16(seg6 + 2, sport6);
    w_be32(seg6 + 4, 0x9001U); w_be32(seg6 + 8, isn6 + 1U + (uint32_t)strlen(req6));
    seg6[12] = 0x50U; seg6[13] = 0x19U; /* FIN|PSH|ACK */
    w_be16(seg6 + 14, 4096U);
    memcpy(seg6 + 20, ok6, ok6_len);
    w_be16(seg6 + 16, cksum_pseudo6(peer6, st.ip6_global, NET_PROTO_TCP, seg6, (uint16_t)(20 + ok6_len)));
    inject_ip6(peer6, st.ip6_global, g_local_mac, NET_PROTO_TCP, 56U, seg6, (uint16_t)(20 + ok6_len));

    uint8_t rbuf[64];
    uint16_t got = net_tcp_recv(rbuf, sizeof(rbuf));
    assert(got == ok6_len && memcmp(rbuf, ok6, ok6_len) == 0);
    assert(net_tcp_peer_closed() == 1);
    clear_tx();
    net_tcp_close(now + 10U);
    struct tx_pkt *fin6 = pop_tx_match(NET_ETH_IPV6, NET_PROTO_TCP);
    assert(fin6 != NULL && (fin6->data[53] & 0x01U) != 0U);
}

int main(void) {
    test_parse_fmt();
    test_ipv4_stack();
    test_ipv6_stack();
    printf("[PASS] test_net (lwIP 2.2.1 IPv4+IPv6: ARP/NDP/SLAAC/RDNSS/DHCP/DNS/ICMP/ICMP6/TCP ok)\n");
    return 0;
}
