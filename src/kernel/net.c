/*
 * net.c - Freestanding IPv4 stack: ARP, IPv4, ICMP, UDP, DHCPv4, DNS, TCP.
 */
#include "net.h"

#include "wifi.h"

#define NET_ARP_CACHE_SIZE  8U
#define NET_MAX_IP_PKT      1500U
#define NET_TCP_RX_SIZE     2048U
#define NET_TCP_TX_SIZE     1024U
#define NET_TCP_MSS         1360U

#define NET_DHCP_SERVER_PORT 67U
#define NET_DHCP_CLIENT_PORT 68U
#define NET_DNS_PORT         53U
#define NET_DHCP_MAGIC       0x63825363U

#define NET_TCP_F_FIN        0x01U
#define NET_TCP_F_SYN        0x02U
#define NET_TCP_F_RST        0x04U
#define NET_TCP_F_PSH        0x08U
#define NET_TCP_F_ACK        0x10U

struct arp_entry {
    uint8_t  valid;
    uint32_t ip;
    uint8_t  mac[6];
};

struct dhcp_ctx {
    uint32_t xid;
    uint32_t offered_ip;
    uint32_t server_id;
    uint32_t offered_mask;
    uint32_t offered_gw;
    uint32_t offered_dns;
    uint32_t offered_lease;
    uint32_t last_tx_ms;
    uint8_t  retries;
};

struct ping_ctx {
    uint8_t  active;
    uint8_t  done;
    uint8_t  ttl;
    uint16_t id;
    uint16_t seq;
    uint32_t dst_ip;
    uint32_t tx_ms;
    uint32_t rtt_ms;
};

struct dns_ctx {
    uint8_t  active;
    int8_t   result; /* 0=pending, 1=ok, -1=fail */
    uint16_t txid;
    uint16_t sport;
    uint32_t server_ip;
    uint32_t ans_ip;
    uint32_t last_tx_ms;
    uint8_t  retries;
    char     host[128];
};

struct tcp_ctx {
    uint8_t  state;
    uint8_t  peer_closed;
    uint8_t  tx_has_fin;
    uint8_t  retries;
    uint16_t local_port;
    uint16_t remote_port;
    uint32_t remote_ip;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;
    uint32_t last_tx_ms;
    uint16_t peer_wnd;
    uint16_t tx_len;
    uint8_t  tx_buf[NET_TCP_TX_SIZE];
    uint16_t rx_head;
    uint16_t rx_tail;
    uint8_t  rx_buf[NET_TCP_RX_SIZE];
};

static struct net_state  s_st;
static struct arp_entry  s_arp[NET_ARP_CACHE_SIZE];
static uint32_t          s_arp_next_slot;
static uint8_t           s_arp_pend_valid;
static uint8_t           s_arp_pend_retries;
static uint32_t          s_arp_pend_ip;
static uint16_t          s_arp_pend_len;
static uint32_t          s_arp_pend_ms;
static uint8_t           s_arp_pend_buf[NET_MAX_IP_PKT];
static uint8_t           s_tx_ip_buf[NET_MAX_IP_PKT];
static uint8_t           s_tx_l4_buf[NET_MAX_IP_PKT - 20U];
static uint16_t          s_ip_id;
static uint16_t          s_port_ctr;
static uint32_t          s_xid_ctr = 0x43415401U;

static struct dhcp_ctx   s_dhcp;
static struct ping_ctx   s_ping;
static struct dns_ctx    s_dns;
static struct tcp_ctx    s_tcp;

static const uint8_t k_bcast_mac[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };

/* ---------- Freestanding byte helpers ---------- */

static void net_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

static void net_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0U; i < n; i++) {
        d[i] = s[i];
    }
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void get_local_mac(uint8_t out[6]) {
    struct wifi_state wst;
    wifi_get_state(&wst);
    net_copy(out, wst.mac_addr, 6U);
}

/* ---------- IPv4 parse / format ---------- */

int net_parse_ip4(const char *s, uint32_t *out) {
    if (s == NULL || out == NULL || s[0] == '\0') {
        return NET_ERR_INVAL;
    }
    uint32_t res = 0U;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') {
            return NET_ERR_INVAL;
        }
        uint32_t v = 0U;
        while (*s >= '0' && *s <= '9') {
            v = v * 10U + (uint32_t)(*s - '0');
            if (v > 255U) {
                return NET_ERR_INVAL;
            }
            s++;
        }
        res = (res << 8) | v;
        if (part < 3) {
            if (*s != '.') {
                return NET_ERR_INVAL;
            }
            s++;
        }
    }
    if (*s != '\0') {
        return NET_ERR_INVAL;
    }
    *out = res;
    return NET_OK;
}

static void fmt_u8(uint8_t v, char *buf, size_t cap, size_t *pos) {
    char tmp[4];
    size_t n = 0U;
    if (v == 0U) {
        tmp[n++] = '0';
    } else {
        while (v > 0U && n < 3U) {
            tmp[n++] = (char)('0' + (v % 10U));
            v = (uint8_t)(v / 10U);
        }
    }
    while (n > 0U && *pos + 1U < cap) {
        buf[(*pos)++] = tmp[--n];
    }
}

void net_fmt_ip4(uint32_t ip, char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return;
    }
    size_t pos = 0U;
    for (int i = 3; i >= 0; i--) {
        fmt_u8((uint8_t)((ip >> (i * 8)) & 0xFFU), buf, cap, &pos);
        if (i > 0 && pos + 1U < cap) {
            buf[pos++] = '.';
        }
    }
    buf[pos] = '\0';
}

/* ---------- Checksums (RFC 1071) ---------- */

static uint32_t cksum_add(uint32_t sum, const uint8_t *data, uint32_t len) {
    uint32_t i = 0U;
    while (i + 1U < len) {
        sum += get_be16(data + i);
        i += 2U;
    }
    if (i < len) {
        sum += ((uint32_t)data[i] << 8);
    }
    return sum;
}

static uint16_t cksum_finish(uint32_t sum) {
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFU);
}

static uint16_t net_cksum(const uint8_t *data, uint32_t len) {
    return cksum_finish(cksum_add(0U, data, len));
}

static uint16_t net_cksum_pseudo(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                                 const uint8_t *data, uint32_t len) {
    uint32_t sum = 0U;
    sum += (src_ip >> 16) & 0xFFFFU;
    sum += src_ip & 0xFFFFU;
    sum += (dst_ip >> 16) & 0xFFFFU;
    sum += dst_ip & 0xFFFFU;
    sum += proto;
    sum += len;
    sum = cksum_add(sum, data, len);
    return cksum_finish(sum);
}

/* ---------- ARP (RFC 826) ---------- */

static void arp_count_update(void) {
    uint8_t n = 0U;
    for (uint32_t i = 0U; i < NET_ARP_CACHE_SIZE; i++) {
        if (s_arp[i].valid) {
            n++;
        }
    }
    s_st.arp_entries = n;
}

static int arp_lookup(uint32_t ip, uint8_t out_mac[6]) {
    for (uint32_t i = 0U; i < NET_ARP_CACHE_SIZE; i++) {
        if (s_arp[i].valid && s_arp[i].ip == ip) {
            net_copy(out_mac, s_arp[i].mac, 6U);
            return 1;
        }
    }
    return 0;
}

static int send_arp_pkt(uint16_t op, const uint8_t dst_eth[6],
                        uint32_t sha_ip, const uint8_t tha_mac[6], uint32_t tha_ip) {
    uint8_t pkt[28];
    uint8_t my_mac[6];
    get_local_mac(my_mac);

    put_be16(pkt + 0U, 1U);     /* HTYPE = Ethernet */
    put_be16(pkt + 2U, 0x0800U);/* PTYPE = IPv4 */
    pkt[4] = 6U;
    pkt[5] = 4U;
    put_be16(pkt + 6U, op);
    net_copy(pkt + 8U, my_mac, 6U);
    put_be32(pkt + 14U, sha_ip);
    net_copy(pkt + 18U, tha_mac, 6U);
    put_be32(pkt + 24U, tha_ip);

    int rc = wifi_send_eth_frame(dst_eth, NET_ETH_ARP, pkt, (uint16_t)sizeof(pkt));
    if (rc == WIFI_OK) {
        s_st.tx_arp++;
        return NET_OK;
    }
    return NET_ERR_IO;
}

static void arp_insert(uint32_t ip, const uint8_t mac[6]) {
    if (ip == 0U || ip == 0xFFFFFFFFU) {
        return;
    }
    for (uint32_t i = 0U; i < NET_ARP_CACHE_SIZE; i++) {
        if (s_arp[i].valid && s_arp[i].ip == ip) {
            net_copy(s_arp[i].mac, mac, 6U);
            goto flush;
        }
    }
    struct arp_entry *e = &s_arp[s_arp_next_slot % NET_ARP_CACHE_SIZE];
    s_arp_next_slot++;
    e->valid = 1U;
    e->ip = ip;
    net_copy(e->mac, mac, 6U);
    arp_count_update();

flush:
    if (s_arp_pend_valid && s_arp_pend_ip == ip) {
        uint16_t plen = s_arp_pend_len;
        s_arp_pend_valid = 0U;
        if (wifi_send_eth_frame(mac, NET_ETH_IPV4, s_arp_pend_buf, plen) == WIFI_OK) {
            s_st.tx_ip++;
        }
    }
}

static void handle_arp_rx(const uint8_t *p, uint16_t len) {
    if (len < 28U) {
        return;
    }
    if (get_be16(p + 0U) != 1U || get_be16(p + 2U) != 0x0800U ||
        p[4] != 6U || p[5] != 4U) {
        return;
    }
    s_st.rx_arp++;
    uint16_t op = get_be16(p + 6U);
    uint32_t spa = get_be32(p + 14U);
    uint32_t tpa = get_be32(p + 24U);
    arp_insert(spa, p + 8U);

    if (op == 1U && s_st.ip != 0U && tpa == s_st.ip) {
        (void)send_arp_pkt(2U, p + 8U, s_st.ip, p + 8U, spa);
    }
}

static uint32_t next_hop_ip(uint32_t dst_ip) {
    if (dst_ip == 0xFFFFFFFFU) {
        return dst_ip;
    }
    if (s_st.ip != 0U && s_st.mask != 0U &&
        (dst_ip & s_st.mask) != (s_st.ip & s_st.mask)) {
        return (s_st.gw != 0U) ? s_st.gw : dst_ip;
    }
    return dst_ip;
}

static int ip4_send_raw(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                        const uint8_t *payld, uint16_t plen, uint32_t now_ms) {
    if ((uint32_t)plen + 20U > NET_MAX_IP_PKT) {
        return NET_ERR_INVAL;
    }
    uint16_t total = (uint16_t)(20U + plen);
    uint8_t *ip = s_tx_ip_buf;
    ip[0] = 0x45U;
    ip[1] = 0x00U;
    put_be16(ip + 2U, total);
    put_be16(ip + 4U, ++s_ip_id);
    put_be16(ip + 6U, 0x0000U);
    ip[8] = 64U;
    ip[9] = proto;
    put_be16(ip + 10U, 0U);
    put_be32(ip + 12U, src_ip);
    put_be32(ip + 16U, dst_ip);
    put_be16(ip + 10U, net_cksum(ip, 20U));
    if (plen > 0U) {
        net_copy(ip + 20U, payld, plen);
    }

    uint32_t nh = next_hop_ip(dst_ip);
    if (nh == 0xFFFFFFFFU || (s_st.mask != 0U && nh == (s_st.ip | ~s_st.mask))) {
        int rc = wifi_send_eth_frame(k_bcast_mac, NET_ETH_IPV4, ip, total);
        if (rc == WIFI_OK) {
            s_st.tx_ip++;
            return NET_OK;
        }
        return NET_ERR_IO;
    }

    uint8_t dmac[6];
    if (arp_lookup(nh, dmac)) {
        int rc = wifi_send_eth_frame(dmac, NET_ETH_IPV4, ip, total);
        if (rc == WIFI_OK) {
            s_st.tx_ip++;
            return NET_OK;
        }
        return NET_ERR_IO;
    }

    /* Queue packet while resolving ARP (single pending slot). */
    net_copy(s_arp_pend_buf, ip, total);
    s_arp_pend_ip = nh;
    s_arp_pend_len = total;
    s_arp_pend_ms = now_ms;
    s_arp_pend_retries = 0U;
    s_arp_pend_valid = 1U;
    static const uint8_t zero_mac[6] = { 0U };
    return send_arp_pkt(1U, k_bcast_mac, s_st.ip, zero_mac, nh);
}

/* ---------- UDP helper ---------- */

static int udp_send(uint32_t src_ip, uint16_t sport, uint32_t dst_ip, uint16_t dport,
                    const uint8_t *data, uint16_t len, uint32_t now_ms) {
    if ((uint32_t)len + 8U + 20U > NET_MAX_IP_PKT) {
        return NET_ERR_INVAL;
    }
    uint8_t *udp = s_tx_l4_buf;
    uint16_t ulen = (uint16_t)(8U + len);
    put_be16(udp + 0U, sport);
    put_be16(udp + 2U, dport);
    put_be16(udp + 4U, ulen);
    put_be16(udp + 6U, 0U);
    if (len > 0U) {
        net_copy(udp + 8U, data, len);
    }
    uint16_t csum = net_cksum_pseudo(src_ip, dst_ip, NET_PROTO_UDP, udp, ulen);
    if (csum == 0U) {
        csum = 0xFFFFU;
    }
    put_be16(udp + 6U, csum);
    int rc = ip4_send_raw(src_ip, dst_ip, NET_PROTO_UDP, udp, ulen, now_ms);
    if (rc == NET_OK) {
        s_st.tx_udp++;
    }
    return rc;
}

/* ---------- ICMP (RFC 792) ---------- */

static void handle_icmp_rx(uint32_t src_ip, uint32_t dst_ip, uint8_t ttl,
                           const uint8_t *p, uint16_t len, uint32_t now_ms) {
    if (len < 8U) {
        return;
    }
    if (net_cksum(p, len) != 0U) {
        return;
    }
    s_st.rx_icmp++;
    uint8_t type = p[0];
    uint8_t code = p[1];

    if (type == 8U && code == 0U && s_st.ip != 0U && dst_ip == s_st.ip) {
        if (len > sizeof(s_tx_l4_buf)) {
            return;
        }
        uint8_t *reply = s_tx_l4_buf;
        net_copy(reply, p, len);
        reply[0] = 0U; /* Echo Reply */
        put_be16(reply + 2U, 0U);
        put_be16(reply + 2U, net_cksum(reply, len));
        if (ip4_send_raw(s_st.ip, src_ip, NET_PROTO_ICMP, reply, len, now_ms) == NET_OK) {
            s_st.tx_icmp++;
        }
    } else if (type == 0U && code == 0U && s_ping.active && !s_ping.done) {
        uint16_t id = get_be16(p + 4U);
        uint16_t seq = get_be16(p + 6U);
        if (id == s_ping.id && seq == s_ping.seq && src_ip == s_ping.dst_ip) {
            s_ping.done = 1U;
            s_ping.ttl = ttl;
            s_ping.rtt_ms = now_ms - s_ping.tx_ms;
            s_st.last_ping_ok = 1U;
            s_st.last_ping_ttl = ttl;
            s_st.last_ping_ip = src_ip;
            s_st.last_ping_rtt_ms = s_ping.rtt_ms;
        }
    }
}

int net_ping_start(uint32_t dst_ip, uint16_t seq, uint32_t now_ms) {
    if (s_st.ip == 0U || dst_ip == 0U) {
        return NET_ERR_STATE;
    }
    uint8_t icmp[40];
    net_zero(icmp, sizeof(icmp));
    icmp[0] = 8U; /* Echo Request */
    icmp[1] = 0U;
    put_be16(icmp + 4U, 0xCF01U);
    put_be16(icmp + 6U, seq);
    for (uint32_t i = 8U; i < sizeof(icmp); i++) {
        icmp[i] = (uint8_t)(0x30U + (i & 0x1FU));
    }
    put_be16(icmp + 2U, net_cksum(icmp, sizeof(icmp)));

    s_ping.active = 1U;
    s_ping.done = 0U;
    s_ping.id = 0xCF01U;
    s_ping.seq = seq;
    s_ping.dst_ip = dst_ip;
    s_ping.tx_ms = now_ms;
    s_ping.rtt_ms = 0U;
    s_ping.ttl = 0U;

    int rc = ip4_send_raw(s_st.ip, dst_ip, NET_PROTO_ICMP, icmp, (uint16_t)sizeof(icmp), now_ms);
    if (rc == NET_OK) {
        s_st.tx_icmp++;
    } else {
        s_ping.active = 0U;
    }
    return rc;
}

int net_ping_poll(uint32_t *out_rtt_ms, uint8_t *out_ttl) {
    if (!s_ping.active) {
        return NET_ERR_STATE;
    }
    if (!s_ping.done) {
        return 0;
    }
    if (out_rtt_ms != NULL) {
        *out_rtt_ms = s_ping.rtt_ms;
    }
    if (out_ttl != NULL) {
        *out_ttl = s_ping.ttl;
    }
    s_ping.active = 0U;
    return 1;
}

/* ---------- DHCPv4 client (RFC 2131) ---------- */

static int dhcp_send_msg(uint8_t msg_type, uint32_t req_ip, uint32_t server_id, uint32_t now_ms) {
    uint8_t pkt[312];
    uint8_t my_mac[6];
    get_local_mac(my_mac);
    net_zero(pkt, sizeof(pkt));

    pkt[0] = 1U; /* BOOTREQUEST */
    pkt[1] = 1U; /* Ethernet */
    pkt[2] = 6U; /* HLEN */
    put_be32(pkt + 4U, s_dhcp.xid);
    /* First 2 attempts request unicast OFFER (over PTK); retries 2..3 request broadcast. */
    put_be16(pkt + 10U, (s_dhcp.retries >= 2U) ? 0x8000U : 0x0000U);
    net_copy(pkt + 28U, my_mac, 6U);
    put_be32(pkt + 236U, NET_DHCP_MAGIC);

    uint32_t off = 240U;
    pkt[off++] = 53U; pkt[off++] = 1U; pkt[off++] = msg_type;
    if (msg_type == 3U) { /* DHCPREQUEST */
        pkt[off++] = 50U; pkt[off++] = 4U; put_be32(pkt + off, req_ip); off += 4U;
        if (server_id != 0U) {
            pkt[off++] = 54U; pkt[off++] = 4U; put_be32(pkt + off, server_id); off += 4U;
        }
    }
    /* Client Identifier option (61): hardware type Ethernet (1) + MAC */
    pkt[off++] = 61U; pkt[off++] = 7U; pkt[off++] = 1U;
    net_copy(pkt + off, my_mac, 6U); off += 6U;
    /* Hostname option (12): CatFishOS */
    static const char k_host[] = "CatFishOS";
    pkt[off++] = 12U; pkt[off++] = 9U;
    net_copy(pkt + off, k_host, 9U); off += 9U;
    /* Parameter Request List (55): Subnet Mask(1), Router(3), DNS(6) */
    pkt[off++] = 55U; pkt[off++] = 3U;
    pkt[off++] = 1U; pkt[off++] = 3U; pkt[off++] = 6U;
    pkt[off++] = 255U; /* End */

    uint16_t tx_len = (off < 300U) ? 300U : (uint16_t)off;
    s_dhcp.last_tx_ms = now_ms;
    return udp_send(0U, NET_DHCP_CLIENT_PORT, 0xFFFFFFFFU, NET_DHCP_SERVER_PORT,
                    pkt, tx_len, now_ms);
}

int net_dhcp_start(uint32_t now_ms) {
    net_zero(&s_dhcp, sizeof(s_dhcp));
    s_st.ip = 0U;
    s_st.mask = 0U;
    s_st.gw = 0U;
    s_st.dns = 0U;
    s_st.lease_s = 0U;
    s_dhcp.xid = ++s_xid_ctr ^ (now_ms * 2654435761U);
    s_st.dhcp_state = NET_DHCP_DISCOVER;
    return dhcp_send_msg(1U, 0U, 0U, now_ms);
}

static void handle_dhcp_rx(const uint8_t *p, uint16_t len, uint32_t now_ms) {
    if (len < 244U || p[0] != 2U) { /* BOOTREPLY */
        return;
    }
    if (get_be32(p + 4U) != s_dhcp.xid || get_be32(p + 236U) != NET_DHCP_MAGIC) {
        return;
    }
    uint8_t my_mac[6];
    get_local_mac(my_mac);
    for (int i = 0; i < 6; i++) {
        if (p[28 + i] != my_mac[i]) {
            return;
        }
    }

    uint32_t yiaddr = get_be32(p + 16U);
    uint8_t msg_type = 0U;
    uint32_t server_id = 0U, mask = 0U, gw = 0U, dns = 0U, lease = 0U;
    uint32_t off = 240U;
    while (off < len) {
        uint8_t opt = p[off++];
        if (opt == 0U) {
            continue;
        }
        if (opt == 255U) {
            break;
        }
        if (off >= len) {
            break;
        }
        uint8_t olen = p[off++];
        if (off + olen > len) {
            break;
        }
        if (opt == 53U && olen >= 1U) {
            msg_type = p[off];
        } else if (opt == 1U && olen >= 4U) {
            mask = get_be32(p + off);
        } else if (opt == 3U && olen >= 4U) {
            gw = get_be32(p + off);
        } else if (opt == 6U && olen >= 4U) {
            dns = get_be32(p + off);
        } else if (opt == 51U && olen >= 4U) {
            lease = get_be32(p + off);
        } else if (opt == 54U && olen >= 4U) {
            server_id = get_be32(p + off);
        }
        off += olen;
    }

    if (s_st.dhcp_state == NET_DHCP_DISCOVER && msg_type == 2U && yiaddr != 0U) {
        s_dhcp.offered_ip = yiaddr;
        s_dhcp.server_id = server_id;
        s_dhcp.offered_mask = mask;
        s_dhcp.offered_gw = gw;
        s_dhcp.offered_dns = dns;
        s_dhcp.offered_lease = lease;
        s_dhcp.retries = 0U;
        s_st.dhcp_state = NET_DHCP_REQUEST;
        (void)dhcp_send_msg(3U, yiaddr, server_id, now_ms);
    } else if (s_st.dhcp_state == NET_DHCP_REQUEST && msg_type == 5U && yiaddr != 0U) {
        if (s_dhcp.server_id != 0U && server_id != 0U && server_id != s_dhcp.server_id) {
            return;
        }
        s_st.ip = yiaddr;
        s_st.mask = (mask != 0U) ? mask : s_dhcp.offered_mask;
        s_st.gw = (gw != 0U) ? gw : s_dhcp.offered_gw;
        s_st.dns = (dns != 0U) ? dns : s_dhcp.offered_dns;
        s_st.lease_s = (lease != 0U) ? lease : s_dhcp.offered_lease;
        s_st.dhcp_state = NET_DHCP_BOUND;
        /* Gratuitous ARP announce */
        (void)send_arp_pkt(1U, k_bcast_mac, s_st.ip, k_bcast_mac, s_st.ip);
    } else if (s_st.dhcp_state == NET_DHCP_REQUEST && msg_type == 6U) {
        s_st.dhcp_state = NET_DHCP_FAILED;
    }
}

/* ---------- DNS resolver (RFC 1035) ---------- */

static int dns_send_query(uint32_t now_ms) {
    uint8_t pkt[256];
    net_zero(pkt, 12U);
    put_be16(pkt + 0U, s_dns.txid);
    put_be16(pkt + 2U, 0x0100U); /* RD=1 */
    put_be16(pkt + 4U, 1U);      /* QDCOUNT=1 */

    uint32_t off = 12U;
    const char *p = s_dns.host;
    while (*p != '\0') {
        uint32_t lpos = off++;
        uint8_t llen = 0U;
        while (*p != '\0' && *p != '.') {
            if (off + 6U >= sizeof(pkt) || llen >= 63U) {
                return NET_ERR_INVAL;
            }
            pkt[off++] = (uint8_t)*p++;
            llen++;
        }
        if (llen == 0U) {
            return NET_ERR_INVAL;
        }
        pkt[lpos] = llen;
        if (*p == '.') {
            p++;
        }
    }
    pkt[off++] = 0U;
    put_be16(pkt + off, 1U); off += 2U; /* QTYPE = A */
    put_be16(pkt + off, 1U); off += 2U; /* QCLASS = IN */

    s_dns.last_tx_ms = now_ms;
    return udp_send(s_st.ip, s_dns.sport, s_dns.server_ip, NET_DNS_PORT,
                    pkt, (uint16_t)off, now_ms);
}

int net_dns_start(const char *host, uint32_t now_ms) {
    if (s_st.ip == 0U) {
        return NET_ERR_STATE;
    }
    if (host == NULL || host[0] == '\0') {
        return NET_ERR_INVAL;
    }
    uint32_t literal = 0U;
    if (net_parse_ip4(host, &literal) == NET_OK) {
        s_dns.active = 1U;
        s_dns.result = 1;
        s_dns.ans_ip = literal;
        return NET_OK;
    }
    size_t len = 0U;
    while (host[len] != '\0') {
        if (len >= sizeof(s_dns.host) - 1U) {
            return NET_ERR_INVAL;
        }
        len++;
    }
    net_zero(&s_dns, sizeof(s_dns));
    net_copy(s_dns.host, host, len);
    s_dns.host[len] = '\0';
    s_dns.txid = (uint16_t)(++s_xid_ctr & 0xFFFFU);
    s_dns.sport = (uint16_t)(49152U + (++s_port_ctr & 0x3FFFU));
    s_dns.server_ip = (s_st.dns != 0U) ? s_st.dns : net_ip4(1U, 1U, 1U, 1U);
    s_dns.active = 1U;
    return dns_send_query(now_ms);
}

int net_dns_poll(uint32_t *out_ip) {
    if (!s_dns.active) {
        return NET_ERR_STATE;
    }
    if (s_dns.result == 0) {
        return 0;
    }
    int rc = s_dns.result;
    if (rc == 1 && out_ip != NULL) {
        *out_ip = s_dns.ans_ip;
    }
    s_dns.active = 0U;
    return rc;
}

static uint32_t dns_skip_name(const uint8_t *msg, uint16_t len, uint32_t off) {
    uint32_t hops = 0U;
    while (off < len && hops < 8U) {
        uint8_t c = msg[off];
        if (c == 0U) {
            return off + 1U;
        }
        if ((c & 0xC0U) == 0xC0U) {
            if (off + 2U > len) {
                return len + 1U;
            }
            return off + 2U;
        }
        off += (uint32_t)c + 1U;
        hops++;
    }
    return len + 1U;
}

static void handle_dns_rx(const uint8_t *p, uint16_t len) {
    if (!s_dns.active || s_dns.result != 0 || len < 12U) {
        return;
    }
    if (get_be16(p + 0U) != s_dns.txid) {
        return;
    }
    uint16_t flags = get_be16(p + 2U);
    if ((flags & 0x8000U) == 0U || (flags & 0x000FU) != 0U) {
        s_dns.result = -1;
        return;
    }
    uint16_t qd = get_be16(p + 4U);
    uint16_t an = get_be16(p + 6U);
    uint32_t off = 12U;
    for (uint16_t i = 0U; i < qd; i++) {
        off = dns_skip_name(p, len, off);
        if (off + 4U > len) {
            s_dns.result = -1;
            return;
        }
        off += 4U;
    }
    for (uint16_t i = 0U; i < an; i++) {
        off = dns_skip_name(p, len, off);
        if (off + 10U > len) {
            break;
        }
        uint16_t rtype = get_be16(p + off);
        uint16_t rclass = get_be16(p + off + 2U);
        uint16_t rdlen = get_be16(p + off + 8U);
        off += 10U;
        if (off + rdlen > len) {
            break;
        }
        if (rtype == 1U && rclass == 1U && rdlen == 4U) {
            s_dns.ans_ip = get_be32(p + off);
            s_dns.result = 1;
            return;
        }
        off += rdlen;
    }
    s_dns.result = -1;
}

/* ---------- TCP client (RFC 793) ---------- */

static uint16_t tcp_rx_used(void) {
    return (uint16_t)(s_tcp.rx_head - s_tcp.rx_tail);
}

static uint16_t tcp_rx_free(void) {
    return (uint16_t)(NET_TCP_RX_SIZE - tcp_rx_used());
}

static int tcp_send_seg(uint8_t flags, const uint8_t *opts, uint16_t opt_len,
                        uint32_t seq, const uint8_t *payld, uint16_t plen,
                        uint32_t now_ms) {
    uint16_t hdr_len = (uint16_t)(20U + opt_len);
    uint16_t total = (uint16_t)(hdr_len + plen);
    if ((uint32_t)total + 20U > NET_MAX_IP_PKT || (opt_len & 3U) != 0U) {
        return NET_ERR_INVAL;
    }
    uint8_t *seg = s_tx_l4_buf;
    put_be16(seg + 0U, s_tcp.local_port);
    put_be16(seg + 2U, s_tcp.remote_port);
    put_be32(seg + 4U, seq);
    put_be32(seg + 8U, s_tcp.rcv_nxt);
    seg[12] = (uint8_t)((hdr_len >> 2) << 4);
    seg[13] = flags;
    put_be16(seg + 14U, tcp_rx_free());
    put_be16(seg + 16U, 0U);
    put_be16(seg + 18U, 0U);
    if (opt_len > 0U && opts != NULL) {
        net_copy(seg + 20U, opts, opt_len);
    }
    if (plen > 0U && payld != NULL) {
        net_copy(seg + hdr_len, payld, plen);
    }
    put_be16(seg + 16U, net_cksum_pseudo(s_st.ip, s_tcp.remote_ip, NET_PROTO_TCP, seg, total));
    s_tcp.last_tx_ms = now_ms;
    int rc = ip4_send_raw(s_st.ip, s_tcp.remote_ip, NET_PROTO_TCP, seg, total, now_ms);
    if (rc == NET_OK) {
        s_st.tx_tcp++;
    }
    return rc;
}

static int tcp_send_syn(uint32_t now_ms) {
    uint8_t mss_opt[4] = { 2U, 4U, (uint8_t)(NET_TCP_MSS >> 8), (uint8_t)(NET_TCP_MSS & 0xFFU) };
    return tcp_send_seg(NET_TCP_F_SYN, mss_opt, 4U, s_tcp.snd_una, NULL, 0U, now_ms);
}

int net_tcp_connect(uint32_t dst_ip, uint16_t dst_port, uint32_t now_ms) {
    if (s_st.ip == 0U) {
        return NET_ERR_STATE;
    }
    if (dst_ip == 0U || dst_port == 0U) {
        return NET_ERR_INVAL;
    }
    net_zero(&s_tcp, sizeof(s_tcp));
    s_tcp.remote_ip = dst_ip;
    s_tcp.remote_port = dst_port;
    s_tcp.local_port = (uint16_t)(49152U + (++s_port_ctr & 0x3FFFU));
    s_tcp.snd_una = (now_ms * 1103515245U) ^ (++s_xid_ctr * 2654435761U);
    s_tcp.snd_nxt = s_tcp.snd_una + 1U;
    s_tcp.state = NET_TCP_SYN_SENT;
    s_st.tcp_state = s_tcp.state;
    return tcp_send_syn(now_ms);
}

int net_tcp_is_established(void) {
    return (s_tcp.state == NET_TCP_ESTABLISHED) ? 1 : 0;
}

int net_tcp_is_closed(void) {
    return (s_tcp.state == NET_TCP_CLOSED || s_tcp.state == NET_TCP_RESET) ? 1 : 0;
}

int net_tcp_peer_closed(void) {
    return s_tcp.peer_closed ? 1 : 0;
}

int net_tcp_send(const uint8_t *data, uint16_t len, uint32_t now_ms) {
    if (s_tcp.state != NET_TCP_ESTABLISHED) {
        return NET_ERR_STATE;
    }
    if (data == NULL || len == 0U) {
        return 0;
    }
    if (s_tcp.tx_len > 0U || s_tcp.tx_has_fin) {
        return NET_ERR_BUSY;
    }
    if (len > NET_TCP_TX_SIZE) {
        len = NET_TCP_TX_SIZE;
    }
    if (s_tcp.peer_wnd > 0U && len > s_tcp.peer_wnd) {
        len = s_tcp.peer_wnd;
    }
    net_copy(s_tcp.tx_buf, data, len);
    s_tcp.tx_len = len;
    s_tcp.retries = 0U;
    uint32_t seq = s_tcp.snd_una;
    s_tcp.snd_nxt = seq + len;
    int rc = tcp_send_seg(NET_TCP_F_ACK | NET_TCP_F_PSH, NULL, 0U, seq, s_tcp.tx_buf, len, now_ms);
    if (rc != NET_OK) {
        s_tcp.tx_len = 0U;
        s_tcp.snd_nxt = seq;
        return rc;
    }
    return (int)len;
}

uint16_t net_tcp_recv(uint8_t *out, uint16_t cap) {
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    uint16_t avail = tcp_rx_used();
    if (avail == 0U) {
        return 0U;
    }
    uint16_t take = (avail < cap) ? avail : cap;
    for (uint16_t i = 0U; i < take; i++) {
        out[i] = s_tcp.rx_buf[s_tcp.rx_tail & (NET_TCP_RX_SIZE - 1U)];
        s_tcp.rx_tail++;
    }
    return take;
}

void net_tcp_close(uint32_t now_ms) {
    if (s_tcp.state == NET_TCP_ESTABLISHED) {
        s_tcp.state = NET_TCP_FIN_WAIT;
        s_st.tcp_state = s_tcp.state;
        s_tcp.tx_has_fin = 1U;
        s_tcp.retries = 0U;
        uint32_t seq = s_tcp.snd_una + s_tcp.tx_len;
        s_tcp.snd_nxt = seq + 1U;
        (void)tcp_send_seg(NET_TCP_F_FIN | NET_TCP_F_ACK, NULL, 0U, seq, NULL, 0U, now_ms);
    } else {
        s_tcp.state = NET_TCP_CLOSED;
        s_st.tcp_state = s_tcp.state;
    }
}

static void handle_tcp_rx(uint32_t src_ip, const uint8_t *p, uint16_t len, uint32_t now_ms) {
    if (s_tcp.state == NET_TCP_CLOSED || s_tcp.state == NET_TCP_RESET || len < 20U) {
        return;
    }
    if (net_cksum_pseudo(src_ip, s_st.ip, NET_PROTO_TCP, p, len) != 0U) {
        return;
    }
    uint16_t sport = get_be16(p + 0U);
    uint16_t dport = get_be16(p + 2U);
    if (src_ip != s_tcp.remote_ip || sport != s_tcp.remote_port || dport != s_tcp.local_port) {
        return;
    }
    uint16_t hdr_len = (uint16_t)(((p[12] >> 4) & 0x0FU) << 2);
    if (hdr_len < 20U || hdr_len > len) {
        return;
    }
    s_st.rx_tcp++;

    uint32_t seq = get_be32(p + 4U);
    uint32_t ack = get_be32(p + 8U);
    uint8_t flags = p[13];
    s_tcp.peer_wnd = get_be16(p + 14U);
    const uint8_t *payld = p + hdr_len;
    uint16_t plen = (uint16_t)(len - hdr_len);

    if ((flags & NET_TCP_F_RST) != 0U) {
        s_tcp.state = NET_TCP_RESET;
        s_st.tcp_state = s_tcp.state;
        s_tcp.peer_closed = 1U;
        return;
    }

    if (s_tcp.state == NET_TCP_SYN_SENT) {
        if ((flags & (NET_TCP_F_SYN | NET_TCP_F_ACK)) == (NET_TCP_F_SYN | NET_TCP_F_ACK) &&
            ack == s_tcp.snd_nxt) {
            s_tcp.snd_una = ack;
            s_tcp.rcv_nxt = seq + 1U;
            s_tcp.state = NET_TCP_ESTABLISHED;
            s_st.tcp_state = s_tcp.state;
            s_tcp.retries = 0U;
            (void)tcp_send_seg(NET_TCP_F_ACK, NULL, 0U, s_tcp.snd_una, NULL, 0U, now_ms);
        }
        return;
    }

    /* Advance unacked TX window */
    if ((flags & NET_TCP_F_ACK) != 0U) {
        int32_t diff = (int32_t)(ack - s_tcp.snd_una);
        if (diff > 0) {
            if (s_tcp.tx_len > 0U) {
                uint16_t acked = ((uint32_t)diff >= s_tcp.tx_len) ? s_tcp.tx_len : (uint16_t)diff;
                if (acked < s_tcp.tx_len) {
                    for (uint16_t i = 0U; i < (uint16_t)(s_tcp.tx_len - acked); i++) {
                        s_tcp.tx_buf[i] = s_tcp.tx_buf[i + acked];
                    }
                }
                s_tcp.tx_len = (uint16_t)(s_tcp.tx_len - acked);
                s_tcp.snd_una += acked;
                diff -= (int32_t)acked;
            }
            if (s_tcp.tx_has_fin && diff > 0) {
                s_tcp.tx_has_fin = 0U;
                s_tcp.snd_una++;
                if (s_tcp.state == NET_TCP_FIN_WAIT && s_tcp.peer_closed) {
                    s_tcp.state = NET_TCP_CLOSED;
                    s_st.tcp_state = s_tcp.state;
                }
            }
            s_tcp.retries = 0U;
        }
    }

    int need_ack = 0;
    if (plen > 0U) {
        if (seq == s_tcp.rcv_nxt) {
            uint16_t space = tcp_rx_free();
            uint16_t take = (plen < space) ? plen : space;
            for (uint16_t i = 0U; i < take; i++) {
                s_tcp.rx_buf[s_tcp.rx_head & (NET_TCP_RX_SIZE - 1U)] = payld[i];
                s_tcp.rx_head++;
            }
            s_tcp.rcv_nxt += take;
            need_ack = 1;
        } else {
            need_ack = 1; /* duplicate/out-of-order: re-ACK expected seq */
        }
    }
    if ((flags & NET_TCP_F_FIN) != 0U && seq + plen == s_tcp.rcv_nxt) {
        s_tcp.rcv_nxt++;
        s_tcp.peer_closed = 1U;
        need_ack = 1;
        if (s_tcp.state == NET_TCP_FIN_WAIT && !s_tcp.tx_has_fin) {
            s_tcp.state = NET_TCP_CLOSED;
            s_st.tcp_state = s_tcp.state;
        }
    }
    if (need_ack) {
        (void)tcp_send_seg(NET_TCP_F_ACK, NULL, 0U, s_tcp.snd_una + s_tcp.tx_len,
                           NULL, 0U, now_ms);
    }
}

/* ---------- IPv4 RX & Ethernet dispatch ---------- */

static void handle_udp_rx(uint32_t src_ip, uint32_t dst_ip,
                          const uint8_t *p, uint16_t len, uint32_t now_ms) {
    if (len < 8U) {
        return;
    }
    uint16_t ulen = get_be16(p + 4U);
    if (ulen < 8U || ulen > len) {
        return;
    }
    uint16_t rx_csum = get_be16(p + 6U);
    if (rx_csum != 0U &&
        net_cksum_pseudo(src_ip, dst_ip, NET_PROTO_UDP, p, ulen) != 0U) {
        return;
    }
    s_st.rx_udp++;
    uint16_t dport = get_be16(p + 2U);
    if (dport == NET_DHCP_CLIENT_PORT) {
        handle_dhcp_rx(p + 8U, (uint16_t)(ulen - 8U), now_ms);
    } else if (s_dns.active && dport == s_dns.sport) {
        if (s_dns.server_ip != 0U && src_ip != s_dns.server_ip) {
            return;
        }
        handle_dns_rx(p + 8U, (uint16_t)(ulen - 8U));
    }
}

static void handle_ip4_rx(const uint8_t *p, uint16_t len, uint32_t now_ms) {
    if (len < 20U) {
        return;
    }
    uint8_t ver = (uint8_t)(p[0] >> 4);
    uint16_t ihl = (uint16_t)((p[0] & 0x0FU) << 2);
    if (ver != 4U || ihl < 20U || ihl > len) {
        return;
    }
    uint16_t total = get_be16(p + 2U);
    if (total < ihl || total > len) {
        return;
    }
    if (net_cksum(p, ihl) != 0U) {
        return;
    }
    uint32_t src_ip = get_be32(p + 12U);
    uint32_t dst_ip = get_be32(p + 16U);
    if (s_st.ip != 0U && dst_ip != s_st.ip && dst_ip != 0xFFFFFFFFU &&
        !(s_st.mask != 0U && dst_ip == (s_st.ip | ~s_st.mask))) {
        return;
    }
    s_st.rx_ip++;
    uint8_t ttl = p[8];
    uint8_t proto = p[9];
    const uint8_t *payld = p + ihl;
    uint16_t plen = (uint16_t)(total - ihl);

    if (proto == NET_PROTO_ICMP) {
        handle_icmp_rx(src_ip, dst_ip, ttl, payld, plen, now_ms);
    } else if (proto == NET_PROTO_UDP) {
        handle_udp_rx(src_ip, dst_ip, payld, plen, now_ms);
    } else if (proto == NET_PROTO_TCP) {
        handle_tcp_rx(src_ip, payld, plen, now_ms);
    }
}

static uint32_t s_last_now_ms;

static void net_eth_rx_bridge(const uint8_t src[6], const uint8_t dst[6],
                              uint16_t ethertype, const uint8_t *payload,
                              uint16_t len, void *ctx) {
    (void)ctx;
    (void)src;
    (void)dst;
    if (ethertype == NET_ETH_ARP) {
        handle_arp_rx(payload, len);
    } else if (ethertype == NET_ETH_IPV4) {
        handle_ip4_rx(payload, len, s_last_now_ms);
    }
}

void net_rx_eth(const uint8_t src[6], const uint8_t dst[6],
                uint16_t ethertype, const uint8_t *payload, uint16_t len) {
    net_eth_rx_bridge(src, dst, ethertype, payload, len, NULL);
}

void net_init(void) {
    net_reset();
    wifi_set_eth_rx_cb(net_eth_rx_bridge, NULL);
}

void net_reset(void) {
    net_zero(&s_st, sizeof(s_st));
    net_zero(s_arp, sizeof(s_arp));
    net_zero(&s_dhcp, sizeof(s_dhcp));
    net_zero(&s_ping, sizeof(s_ping));
    net_zero(&s_dns, sizeof(s_dns));
    net_zero(&s_tcp, sizeof(s_tcp));
    s_arp_pend_valid = 0U;
    s_arp_next_slot = 0U;
}

int net_set_static(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns) {
    if (ip == 0U) {
        return NET_ERR_INVAL;
    }
    s_st.ip = ip;
    s_st.mask = mask;
    s_st.gw = gw;
    s_st.dns = dns;
    s_st.lease_s = 0U;
    s_st.dhcp_state = NET_DHCP_BOUND;
    return NET_OK;
}

int net_arp_has(uint32_t ip) {
    if (ip == 0U || ip == 0xFFFFFFFFU) {
        return 0;
    }
    uint32_t nh = next_hop_ip(ip);
    uint8_t dmac[6];
    return arp_lookup(nh, dmac);
}

int net_arp_prefetch(uint32_t ip) {
    if (s_st.ip == 0U || ip == 0U || ip == 0xFFFFFFFFU) {
        return NET_ERR_STATE;
    }
    uint32_t nh = next_hop_ip(ip);
    uint8_t dmac[6];
    if (arp_lookup(nh, dmac)) {
        return NET_OK;
    }
    static const uint8_t zero_mac[6] = { 0U };
    return send_arp_pkt(1U, k_bcast_mac, s_st.ip, zero_mac, nh);
}

void net_tick(uint32_t now_ms) {
    s_last_now_ms = now_ms;

    if (s_arp_pend_valid && (uint32_t)(now_ms - s_arp_pend_ms) >= 100U) {
        if (s_arp_pend_retries >= 5U) {
            s_arp_pend_valid = 0U;
            s_arp_pend_retries = 0U;
        } else {
            s_arp_pend_retries++;
            s_arp_pend_ms = now_ms;
            static const uint8_t zero_mac[6] = { 0U };
            (void)send_arp_pkt(1U, k_bcast_mac, s_st.ip, zero_mac, s_arp_pend_ip);
        }
    }

    if ((s_st.dhcp_state == NET_DHCP_DISCOVER || s_st.dhcp_state == NET_DHCP_REQUEST) &&
        (uint32_t)(now_ms - s_dhcp.last_tx_ms) >= 1500U) {
        if (s_dhcp.retries >= 3U) {
            s_st.dhcp_state = NET_DHCP_FAILED;
        } else {
            s_dhcp.retries++;
            if (s_st.dhcp_state == NET_DHCP_DISCOVER) {
                (void)dhcp_send_msg(1U, 0U, 0U, now_ms);
            } else {
                (void)dhcp_send_msg(3U, s_dhcp.offered_ip, s_dhcp.server_id, now_ms);
            }
        }
    }

    if (s_dns.active && s_dns.result == 0 && (uint32_t)(now_ms - s_dns.last_tx_ms) >= 1500U) {
        if (s_dns.retries >= 1U) {
            s_dns.result = -1;
        } else {
            s_dns.retries++;
            (void)dns_send_query(now_ms);
        }
    }

    if ((s_tcp.state == NET_TCP_SYN_SENT || s_tcp.state == NET_TCP_FIN_WAIT ||
         (s_tcp.state == NET_TCP_ESTABLISHED && s_tcp.tx_len > 0U)) &&
        (uint32_t)(now_ms - s_tcp.last_tx_ms) >= 1000U) {
        if (s_tcp.retries >= 4U) {
            s_tcp.state = NET_TCP_RESET;
            s_st.tcp_state = s_tcp.state;
        } else {
            s_tcp.retries++;
            if (s_tcp.state == NET_TCP_SYN_SENT) {
                (void)tcp_send_syn(now_ms);
            } else if (s_tcp.tx_len > 0U) {
                (void)tcp_send_seg(NET_TCP_F_ACK | NET_TCP_F_PSH, NULL, 0U,
                                   s_tcp.snd_una, s_tcp.tx_buf, s_tcp.tx_len, now_ms);
            } else if (s_tcp.tx_has_fin) {
                (void)tcp_send_seg(NET_TCP_F_FIN | NET_TCP_F_ACK, NULL, 0U,
                                   s_tcp.snd_una, NULL, 0U, now_ms);
            }
        }
    }
}

void net_get_state(struct net_state *out) {
    if (out != NULL) {
        *out = s_st;
    }
}
