/*
 * test_net.c - Host ASan/UBSan test suite for CatFishOS IPv4 stack (net.c).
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

static struct tx_pkt g_tx[8];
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

static uint16_t cksum_pseudo(uint32_t src, uint32_t dst, uint8_t proto,
                             const uint8_t *d, uint32_t len) {
    uint32_t s = (src >> 16) + (src & 0xFFFFU) + (dst >> 16) + (dst & 0xFFFFU) + proto + len;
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
    assert(g_tx_tail - g_tx_head < 8U);
    struct tx_pkt *t = &g_tx[g_tx_tail++ % 8U];
    memcpy(t->dst, dst, 6);
    t->ethertype = ethertype;
    memcpy(t->data, payload, len);
    t->len = len;
    return WIFI_OK;
}

static struct tx_pkt *pop_tx(void) {
    assert(g_tx_head < g_tx_tail);
    return &g_tx[g_tx_head++ % 8U];
}

static void inject_ip(uint32_t src, uint32_t dst, uint8_t proto, uint8_t ttl,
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

static void inject_arp(uint16_t op, const uint8_t smac[6], uint32_t sip,
                       const uint8_t tmac[6], uint32_t tip) {
    uint8_t a[28];
    w_be16(a + 0, 1); w_be16(a + 2, 0x0800); a[4] = 6; a[5] = 4; w_be16(a + 6, op);
    memcpy(a + 8, smac, 6); w_be32(a + 14, sip);
    memcpy(a + 18, tmac, 6); w_be32(a + 24, tip);
    net_rx_eth(smac, g_local_mac, NET_ETH_ARP, a, sizeof(a));
}

static void inject_udp(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport,
                       const uint8_t *d, uint16_t len) {
    uint8_t u[1400];
    w_be16(u + 0, sport); w_be16(u + 2, dport); w_be16(u + 4, (uint16_t)(8 + len));
    w_be16(u + 6, 0);
    memcpy(u + 8, d, len);
    w_be16(u + 6, cksum_pseudo(src, dst, NET_PROTO_UDP, u, (uint16_t)(8 + len)));
    inject_ip(src, dst, NET_PROTO_UDP, 64, u, (uint16_t)(8 + len));
}

int main(void) {
    /* 1. IPv4 parse/format */
    uint32_t ip = 0U;
    assert(net_parse_ip4("192.168.1.42", &ip) == NET_OK && ip == net_ip4(192, 168, 1, 42));
    assert(net_parse_ip4("256.0.0.1", &ip) == NET_ERR_INVAL);
    assert(net_parse_ip4("1.2.3", &ip) == NET_ERR_INVAL);
    char sbuf[16];
    net_fmt_ip4(ip, sbuf, sizeof(sbuf));
    assert(strcmp(sbuf, "192.168.1.42") == 0);

    net_init();
    net_tick(1000U);

    /* 2. DHCPv4 full exchange: verify RFC 1542 300 B min, Option 61, unicast->bcast retry */
    assert(net_dhcp_start(1000U) == NET_OK);
    struct tx_pkt *disc_r0 = pop_tx();
    assert(disc_r0->ethertype == NET_ETH_IPV4 && disc_r0->data[9] == NET_PROTO_UDP);
    assert(disc_r0->len >= 28U + 300U);
    assert(r_be16(disc_r0->data + 28 + 10) == 0x0000U); /* unicast on retry 0 */
    assert(disc_r0->data[28 + 240 + 2] == 1U); /* DHCPDISCOVER */
    assert(disc_r0->data[28 + 240 + 3] == 61U && disc_r0->data[28 + 240 + 4] == 7U &&
           disc_r0->data[28 + 240 + 5] == 1U &&
           memcmp(disc_r0->data + 28 + 240 + 6, g_local_mac, 6U) == 0);
    /* Advance retries -> verify retry 2 switches to broadcast flag (0x8000) */
    net_tick(2600U);
    struct tx_pkt *disc_r1 = pop_tx();
    assert(r_be16(disc_r1->data + 28 + 10) == 0x0000U);
    net_tick(4200U);
    struct tx_pkt *disc = pop_tx();
    assert(r_be16(disc->data + 28 + 10) == 0x8000U);
    assert(disc->len >= 28U + 300U);
    uint32_t xid = r_be32(disc->data + 28 + 4);
    assert(disc->data[28 + 240 + 2] == 1U); /* DHCPDISCOVER */

    uint8_t offer[300];
    memset(offer, 0, sizeof(offer));
    offer[0] = 2; offer[1] = 1; offer[2] = 6;
    w_be32(offer + 4, xid);
    w_be32(offer + 16, net_ip4(192, 168, 0, 100)); /* yiaddr */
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
    inject_udp(net_ip4(192, 168, 0, 1), 67, 0xFFFFFFFFU, 68, offer, (uint16_t)o);

    struct tx_pkt *req = pop_tx();
    assert(req->len >= 28U + 300U);
    assert(req->data[28 + 240 + 2] == 3U); /* DHCPREQUEST */
    /* Option 61 follows Option 53(3 B) + Option 50(6 B) + Option 54(6 B) */
    assert(req->data[28 + 240 + 15] == 61U && req->data[28 + 240 + 16] == 7U &&
           req->data[28 + 240 + 17] == 1U &&
           memcmp(req->data + 28 + 240 + 18, g_local_mac, 6U) == 0);

    offer[242] = 5; /* DHCPACK */
    inject_udp(net_ip4(192, 168, 0, 1), 67, 0xFFFFFFFFU, 68, offer, (uint16_t)o);
    struct tx_pkt *garp = pop_tx();
    assert(garp->ethertype == NET_ETH_ARP);

    struct net_state st;
    net_get_state(&st);
    assert(st.dhcp_state == NET_DHCP_BOUND);
    assert(st.ip == net_ip4(192, 168, 0, 100));
    assert(st.gw == net_ip4(192, 168, 0, 1));
    assert(st.dns == net_ip4(1, 1, 1, 1));
    assert(st.lease_s == 3600U);

    /* 3. ARP request -> auto reply + pending ping queued on ARP miss and flushed on reply */
    uint8_t zero[6] = { 0 };
    inject_arp(1U, g_gw_mac, net_ip4(192, 168, 0, 50), zero, st.ip);
    struct tx_pkt *arpr = pop_tx();
    assert(arpr->ethertype == NET_ETH_ARP && r_be16(arpr->data + 6) == 2U);

    assert(net_arp_has(net_ip4(192, 168, 0, 1)) == 0);
    assert(net_ping_start(net_ip4(192, 168, 0, 1), 1U, 1050U) == NET_OK);
    struct tx_pkt *arp_q = pop_tx();
    assert(arp_q->ethertype == NET_ETH_ARP && r_be16(arp_q->data + 6) == 1U);
    /* Verify 100 ms ARP retry (replacing old 500 ms stall). */
    net_tick(1150U);
    struct tx_pkt *arp_retry = pop_tx();
    assert(arp_retry->ethertype == NET_ETH_ARP && r_be16(arp_retry->data + 6) == 1U);
    inject_arp(2U, g_gw_mac, net_ip4(192, 168, 0, 1), g_local_mac, st.ip);
    assert(net_arp_has(net_ip4(192, 168, 0, 1)) == 1);
    assert(net_arp_prefetch(net_ip4(192, 168, 0, 1)) == NET_OK); /* cached -> no TX */
    struct tx_pkt *echo_tx = pop_tx();
    assert(echo_tx->ethertype == NET_ETH_IPV4 && echo_tx->data[9] == NET_PROTO_ICMP);

    /* Explicit ARP prefetch for an uncached local host. */
    assert(net_arp_has(net_ip4(192, 168, 0, 2)) == 0);
    assert(net_arp_prefetch(net_ip4(192, 168, 0, 2)) == NET_OK);
    struct tx_pkt *pref = pop_tx();
    assert(pref->ethertype == NET_ETH_ARP && r_be16(pref->data + 6) == 1U);

    /* Inject Echo Reply */
    uint8_t erep[40];
    memcpy(erep, echo_tx->data + 20, 40);
    erep[0] = 0U; w_be16(erep + 2, 0U); w_be16(erep + 2, cksum_calc(erep, 40));
    net_tick(1062U);
    inject_ip(net_ip4(192, 168, 0, 1), st.ip, NET_PROTO_ICMP, 64, erep, 40);
    uint32_t rtt = 0U; uint8_t ttl = 0U;
    assert(net_ping_poll(&rtt, &ttl) == 1 && rtt == 12U && ttl == 64U);

    /* Incoming Echo Request -> auto Echo Reply */
    uint8_t ereq[16];
    memset(ereq, 0, sizeof(ereq));
    ereq[0] = 8U; w_be16(ereq + 4, 0x1234U); w_be16(ereq + 6, 7U);
    w_be16(ereq + 2, cksum_calc(ereq, sizeof(ereq)));
    inject_ip(net_ip4(192, 168, 0, 1), st.ip, NET_PROTO_ICMP, 64, ereq, sizeof(ereq));
    struct tx_pkt *srv_rep = pop_tx();
    assert(srv_rep->data[20] == 0U && cksum_calc(srv_rep->data + 20, 16) == 0U);

    /* 4. DNS query & compressed-name A-record response */
    assert(net_dns_start("example.com", 1100U) == NET_OK);
    struct tx_pkt *dnsq = pop_tx();
    uint16_t dns_sport = r_be16(dnsq->data + 20);
    uint16_t dns_txid = r_be16(dnsq->data + 28);
    uint8_t drep[64];
    memset(drep, 0, sizeof(drep));
    w_be16(drep + 0, dns_txid);
    w_be16(drep + 2, 0x8180U);
    w_be16(drep + 4, 1U); w_be16(drep + 6, 1U);
    uint32_t dlen = dnsq->len - 28U - 12U;
    memcpy(drep + 12, dnsq->data + 40, dlen);
    uint32_t ro = 12U + dlen;
    drep[ro++] = 0xC0U; drep[ro++] = 0x0CU; /* compressed pointer to QNAME */
    w_be16(drep + ro, 1U); ro += 2; /* A */
    w_be16(drep + ro, 1U); ro += 2; /* IN */
    w_be32(drep + ro, 60U); ro += 4;
    w_be16(drep + ro, 4U); ro += 2;
    w_be32(drep + ro, net_ip4(93, 184, 216, 34)); ro += 4;
    inject_udp(net_ip4(1, 1, 1, 1), 53, st.ip, dns_sport, drep, (uint16_t)ro);
    uint32_t ans = 0U;
    assert(net_dns_poll(&ans) == 1 && ans == net_ip4(93, 184, 216, 34));

    /* 5. TCP 3-way handshake, send, recv, and graceful FIN close */
    uint32_t peer_ip = net_ip4(93, 184, 216, 34);
    assert(net_tcp_connect(peer_ip, 80U, 1200U) == NET_OK);
    struct tx_pkt *syn = pop_tx();
    uint16_t tcp_sport = r_be16(syn->data + 20);
    uint32_t cli_isn = r_be32(syn->data + 24);
    assert(syn->data[33] == 0x02U); /* SYN */

    uint8_t seg[128];
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x5000U); w_be32(seg + 8, cli_isn + 1U);
    seg[12] = 0x50U; seg[13] = 0x12U; /* SYN|ACK */
    w_be16(seg + 14, 4096U);
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    struct tx_pkt *ack1 = pop_tx();
    assert(ack1->data[33] == 0x10U && net_tcp_is_established());

    const char *http_get = "GET / HTTP/1.0\r\n\r\n";
    assert(net_tcp_send((const uint8_t *)http_get, (uint16_t)strlen(http_get), 1210U) == (int)strlen(http_get));
    struct tx_pkt *txd = pop_tx();
    assert((txd->data[33] & 0x18U) == 0x18U);

    const char *http_ok = "HTTP/1.0 200 OK\r\n\r\nHi";
    uint16_t hlen = (uint16_t)strlen(http_ok);
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x5001U); w_be32(seg + 8, cli_isn + 1U + (uint32_t)strlen(http_get));
    seg[12] = 0x50U; seg[13] = 0x19U; /* FIN|PSH|ACK */
    w_be16(seg + 14, 4096U);
    memcpy(seg + 20, http_ok, hlen);
    w_be16(seg + 16, 0U);
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, (uint16_t)(20 + hlen)));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, (uint16_t)(20 + hlen));
    (void)pop_tx(); /* ACK of data+FIN */

    uint8_t rbuf[64];
    uint16_t got = net_tcp_recv(rbuf, sizeof(rbuf));
    assert(got == hlen && memcmp(rbuf, http_ok, hlen) == 0);
    assert(net_tcp_peer_closed() == 1);
    net_tcp_close(1220U);
    struct tx_pkt *fin_tx = pop_tx();
    assert((fin_tx->data[33] & 0x01U) != 0U);

    /* 6. Regression tests: ARP spoof, fragmented IPv4, foreign/bcast TCP,
     *    invalid RST, future ACK, zero-window send, FIN_WAIT_2 pacing, DHCP Opt 54. */
    uint8_t zero_mac[6] = { 0U };
    uint8_t mcast_mac[6] = { 0x01U, 0x00U, 0x5EU, 0x00U, 0x00U, 0x01U };
    uint8_t spoof_mac[6] = { 0xDEU, 0xADU, 0xBEU, 0xEFU, 0x00U, 0x01U };
    uint32_t bad_ip1 = net_ip4(192, 168, 0, 55);
    uint32_t bad_ip2 = net_ip4(192, 168, 0, 56);
    inject_arp(2U, zero_mac, bad_ip1, g_local_mac, st.ip);
    assert(net_arp_has(bad_ip1) == 0);
    inject_arp(2U, mcast_mac, bad_ip2, g_local_mac, st.ip);
    assert(net_arp_has(bad_ip2) == 0);
    inject_arp(2U, spoof_mac, st.ip, g_local_mac, st.ip);
    assert(net_arp_has(st.ip) == 0);
    /* Unsolicited ARP reply for an unqueried peer must be ignored. */
    uint32_t unsol_ip = net_ip4(192, 168, 0, 77);
    inject_arp(2U, spoof_mac, unsol_ip, g_local_mac, st.ip);
    assert(net_arp_has(unsol_ip) == 0);

    /* Fragmented IPv4 packet must be dropped. */
    struct net_state st_before;
    net_get_state(&st_before);
    uint8_t frag[28];
    memset(frag, 0, sizeof(frag));
    frag[0] = 0x45U; w_be16(frag + 2, 28U); w_be16(frag + 6, 0x2000U); /* MF=1 */
    frag[8] = 64U; frag[9] = NET_PROTO_ICMP;
    w_be32(frag + 12, net_ip4(192, 168, 0, 1)); w_be32(frag + 16, st.ip);
    w_be16(frag + 10, cksum_calc(frag, 20));
    net_rx_eth(g_gw_mac, g_local_mac, NET_ETH_IPV4, frag, sizeof(frag));
    struct net_state st_after;
    net_get_state(&st_after);
    assert(st_after.rx_ip == st_before.rx_ip);

    /* New TCP session to test invalid RST, future ACK, zero window, broadcast drop, FIN_WAIT_2. */
    assert(net_tcp_connect(peer_ip, 80U, 2000U) == NET_OK);
    syn = pop_tx();
    tcp_sport = r_be16(syn->data + 20);
    cli_isn = r_be32(syn->data + 24);
    /* Invalid RST during SYN_SENT (missing ACK) must be ignored. */
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x7000U); w_be32(seg + 8, 0U);
    seg[12] = 0x50U; seg[13] = 0x04U; /* RST only */
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    assert(!net_tcp_is_closed());
    /* Complete handshake with peer_wnd = 0. */
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x7000U); w_be32(seg + 8, cli_isn + 1U);
    seg[12] = 0x50U; seg[13] = 0x12U; /* SYN|ACK */
    w_be16(seg + 14, 0U);
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    (void)pop_tx();
    assert(net_tcp_is_established());
    assert(net_tcp_send((const uint8_t *)"x", 1U, 2010U) == NET_ERR_BUSY);
    /* Out-of-order RST (wrong seq) must be ignored. */
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x7999U);
    seg[12] = 0x50U; seg[13] = 0x04U;
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    assert(net_tcp_is_established());
    /* Broadcast-destination TCP RST must be dropped before handle_tcp_rx. */
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x7001U);
    seg[12] = 0x50U; seg[13] = 0x04U;
    w_be16(seg + 16, cksum_pseudo(peer_ip, 0xFFFFFFFFU, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, 0xFFFFFFFFU, NET_PROTO_TCP, 56, seg, 20);
    assert(net_tcp_is_established());
    /* Future ACK (beyond snd_nxt) must not update peer_wnd. */
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x7001U); w_be32(seg + 8, cli_isn + 100U);
    seg[12] = 0x50U; seg[13] = 0x10U;
    w_be16(seg + 14, 4096U);
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    assert(net_tcp_send((const uint8_t *)"x", 1U, 2020U) == NET_ERR_BUSY);
    /* FIN_WAIT_2 timeout pacing: must take >= 5 seconds of 1s ticks, not 16 ms. */
    net_tcp_close(3000U);
    (void)pop_tx(); /* FIN */
    memset(seg, 0, 20);
    w_be16(seg + 0, 80U); w_be16(seg + 2, tcp_sport);
    w_be32(seg + 4, 0x7001U); w_be32(seg + 8, cli_isn + 2U);
    seg[12] = 0x50U; seg[13] = 0x10U;
    w_be16(seg + 14, 1024U);
    w_be16(seg + 16, cksum_pseudo(peer_ip, st.ip, NET_PROTO_TCP, seg, 20));
    inject_ip(peer_ip, st.ip, NET_PROTO_TCP, 56, seg, 20);
    net_tick(4100U);
    assert(!net_tcp_is_closed());
    net_tick(4200U);
    assert(!net_tcp_is_closed());

    /* DHCP missing Option 54 in ACK must be rejected when server_id was set in OFFER. */
    assert(net_dhcp_start(5000U) == NET_OK);
    disc = pop_tx();
    xid = r_be32(disc->data + 28 + 4);
    memset(offer, 0, sizeof(offer));
    offer[0] = 2; offer[1] = 1; offer[2] = 6;
    w_be32(offer + 4, xid);
    w_be32(offer + 16, net_ip4(192, 168, 0, 101));
    memcpy(offer + 28, g_local_mac, 6);
    w_be32(offer + 236, 0x63825363U);
    offer[240] = 53; offer[241] = 1; offer[242] = 2; /* OFFER */
    offer[243] = 54; offer[244] = 4; w_be32(offer + 245, net_ip4(192, 168, 0, 1));
    offer[249] = 255;
    inject_udp(net_ip4(192, 168, 0, 1), 67, 0xFFFFFFFFU, 68, offer, sizeof(offer));
    (void)pop_tx(); /* DHCPREQUEST */
    uint8_t bad_ack[300];
    memset(bad_ack, 0, sizeof(bad_ack));
    bad_ack[0] = 2; bad_ack[1] = 1; bad_ack[2] = 6;
    w_be32(bad_ack + 4, xid);
    w_be32(bad_ack + 16, net_ip4(192, 168, 0, 101));
    memcpy(bad_ack + 28, g_local_mac, 6);
    w_be32(bad_ack + 236, 0x63825363U);
    bad_ack[240] = 53; bad_ack[241] = 1; bad_ack[242] = 5; /* ACK without Option 54 */
    bad_ack[243] = 255;
    inject_udp(net_ip4(192, 168, 0, 2), 67, 0xFFFFFFFFU, 68, bad_ack, sizeof(bad_ack));
    net_get_state(&st_after);
    assert(st_after.dhcp_state == NET_DHCP_REQUEST && st_after.ip == 0U);

    printf("[PASS] test_net (ARP+IPv4+ICMP+DHCP+DNS+TCP + security ok)\n");
    return 0;
}
