/*
 * net.c - Dual-stack IPv4 + IPv6 glue over unmodified lwIP 2.2.1.
 */
#include "net.h"

#include "wifi.h"

#include "lwip/dhcp.h"
#include "lwip/dhcp6.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/ethip6.h"
#include "lwip/icmp.h"
#include "lwip/icmp6.h"
#include "lwip/inet_chksum.h"
#include "lwip/init.h"
#include "lwip/ip.h"
#include "lwip/ip4_addr.h"
#include "lwip/ip6.h"
#include "lwip/ip6_addr.h"
#include "lwip/nd6.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/dhcp.h"
#include "lwip/prot/ethernet.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/icmp6.h"
#include "lwip/prot/ip6.h"
#include "lwip/raw.h"
#include "lwip/sys.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"

#include <stddef.h>
#include <stdint.h>

extern void catfish_lwip_set_now(uint32_t now_ms);
extern void catfish_lwip_seed_rand(uint32_t seed);

#define NET_PING_ID         0xCF01U
#define NET_PING_DATA_LEN   32U
#define NET_TCP_RX_SIZE     2048U
#define NET_MAX_ETH_FRAME   1536U

struct ping_ctx {
    uint8_t  active;
    uint8_t  done;
    uint8_t  is_ip6;
    uint8_t  ttl;
    uint16_t id;
    uint16_t seq;
    uint32_t dst_ip4;
    uint8_t  dst_ip6[16];
    uint32_t tx_ms;
    uint32_t rtt_ms;
};

struct dns_ctx {
    uint8_t            active;
    int8_t             result; /* 0=pending, 1=ok, -1=fail */
    struct net_ip_addr ans;
    uint32_t           start_ms;
};

struct tcp_ctx {
    struct tcp_pcb *pcb;
    uint8_t         state;
    uint8_t         peer_closed;
    uint16_t        rx_head;
    uint16_t        rx_tail;
    uint8_t         rx_buf[NET_TCP_RX_SIZE];
};

static struct net_state s_st;
static struct netif     s_netif;
static struct raw_pcb  *s_icmp4_pcb;
static struct raw_pcb  *s_icmp6_pcb;
static struct ping_ctx  s_ping;
static struct dns_ctx   s_dns;
static struct tcp_ctx   s_tcp;
static uint8_t          s_lwip_inited;
static uint8_t          s_dhcp_started;
static uint8_t          s_dhcp_failed;
static uint32_t         s_dhcp_start_ms;
static uint8_t          s_tx_eth_buf[NET_MAX_ETH_FRAME];

/* ---------- Byte & address helpers ---------- */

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

static uint32_t ip4_lwip_to_host(const ip4_addr_t *a) {
    return lwip_ntohl(ip4_addr_get_u32(a));
}

static void ip4_host_to_lwip(uint32_t host_ip, ip4_addr_t *out) {
    ip4_addr_set_u32(out, lwip_htonl(host_ip));
}

static void ip6_lwip_to_bytes(const ip6_addr_t *a, uint8_t out[16]) {
    const uint8_t *raw = (const uint8_t *)a->addr;
    net_copy(out, raw, 16U);
}

static void ip6_bytes_to_lwip(const uint8_t b[16], ip6_addr_t *out) {
    net_zero(out, sizeof(*out));
    net_copy(out->addr, b, 16U);
}

int net_parse_ip4(const char *s, uint32_t *out) {
    if (s == NULL || out == NULL || s[0] == '\0') {
        return NET_ERR_INVAL;
    }
    ip4_addr_t a;
    if (!ip4addr_aton(s, &a)) {
        return NET_ERR_INVAL;
    }
    /* Reject shorthand forms like "1.2.3" that BSD inet_aton accepts. */
    int dots = 0;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p == '.') {
            dots++;
        } else if (*p < '0' || *p > '9') {
            return NET_ERR_INVAL;
        }
    }
    if (dots != 3) {
        return NET_ERR_INVAL;
    }
    *out = ip4_lwip_to_host(&a);
    return NET_OK;
}

void net_fmt_ip4(uint32_t ip, char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return;
    }
    ip4_addr_t a;
    ip4_host_to_lwip(ip, &a);
    if (ip4addr_ntoa_r(&a, buf, (int)cap) == NULL) {
        buf[0] = '\0';
    }
}

int net_parse_ip6(const char *s, uint8_t out[16]) {
    if (s == NULL || out == NULL || s[0] == '\0') {
        return NET_ERR_INVAL;
    }
    ip6_addr_t a;
    if (!ip6addr_aton(s, &a)) {
        return NET_ERR_INVAL;
    }
    ip6_lwip_to_bytes(&a, out);
    return NET_OK;
}

void net_fmt_ip6(const uint8_t ip6[16], char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return;
    }
    ip6_addr_t a;
    ip6_bytes_to_lwip(ip6, &a);
    if (ip6addr_ntoa_r(&a, buf, (int)cap) == NULL) {
        buf[0] = '\0';
    }
}

int net_parse_addr(const char *s, struct net_ip_addr *out) {
    if (s == NULL || out == NULL || s[0] == '\0') {
        return NET_ERR_INVAL;
    }
    net_zero(out, sizeof(*out));
    if (net_parse_ip4(s, &out->u.ip4) == NET_OK) {
        out->is_ip6 = 0U;
        return NET_OK;
    }
    if (net_parse_ip6(s, out->u.ip6) == NET_OK) {
        out->is_ip6 = 1U;
        return NET_OK;
    }
    return NET_ERR_INVAL;
}

void net_fmt_addr(const struct net_ip_addr *addr, char *buf, size_t cap) {
    if (addr == NULL || buf == NULL || cap == 0U) {
        return;
    }
    if (addr->is_ip6) {
        net_fmt_ip6(addr->u.ip6, buf, cap);
    } else {
        net_fmt_ip4(addr->u.ip4, buf, cap);
    }
}

static void refresh_local_mac(void) {
    struct wifi_state wst;
    wifi_get_state(&wst);
    net_copy(s_netif.hwaddr, wst.mac_addr, 6U);
    s_netif.hwaddr_len = 6U;
    uint32_t seed = ((uint32_t)wst.mac_addr[2] << 24) |
                    ((uint32_t)wst.mac_addr[3] << 16) |
                    ((uint32_t)wst.mac_addr[4] << 8) |
                    (uint32_t)wst.mac_addr[5];
    catfish_lwip_seed_rand(seed);
}

static void net_sync_state(void) {
    s_st.ip   = ip4_lwip_to_host(netif_ip4_addr(&s_netif));
    s_st.mask = ip4_lwip_to_host(netif_ip4_netmask(&s_netif));
    s_st.gw   = ip4_lwip_to_host(netif_ip4_gw(&s_netif));

    struct dhcp *dhcp = netif_dhcp_data(&s_netif);
    if (s_st.ip != 0U && !s_dhcp_started) {
        s_st.dhcp_state = NET_DHCP_BOUND;
    } else if (dhcp != NULL && s_dhcp_started) {
        if (s_dhcp_failed) {
            s_st.dhcp_state = NET_DHCP_FAILED;
        } else if (dhcp->state == DHCP_STATE_BOUND) {
            s_st.dhcp_state = NET_DHCP_BOUND;
            s_st.lease_s = dhcp->offered_t0_lease;
        } else if (dhcp->state == DHCP_STATE_REQUESTING) {
            s_st.dhcp_state = NET_DHCP_REQUEST;
        } else if (dhcp->state == DHCP_STATE_SELECTING ||
                   dhcp->state == DHCP_STATE_RENEWING ||
                   dhcp->state == DHCP_STATE_REBINDING ||
                   dhcp->state == DHCP_STATE_INIT ||
                   dhcp->state == DHCP_STATE_REBOOTING) {
            s_st.dhcp_state = NET_DHCP_DISCOVER;
        }
    }

    uint32_t dns4 = 0U;
    uint8_t dns6_ok = 0U;
    uint8_t dns6[16];
    net_zero(dns6, sizeof(dns6));
    for (u8_t i = 0U; i < DNS_MAX_SERVERS; i++) {
        const ip_addr_t *srv = dns_getserver(i);
        if (srv == NULL || ip_addr_isany(srv)) {
            continue;
        }
        if (IP_IS_V4(srv) && dns4 == 0U) {
            dns4 = ip4_lwip_to_host(ip_2_ip4(srv));
        } else if (IP_IS_V6(srv) && !dns6_ok) {
            ip6_lwip_to_bytes(ip_2_ip6(srv), dns6);
            dns6_ok = 1U;
        }
    }
    if (dns4 != 0U) {
        s_st.dns = dns4;
    }
    s_st.ip6_dns_valid = dns6_ok;
    if (dns6_ok) {
        net_copy(s_st.ip6_dns, dns6, 16U);
    } else {
        net_zero(s_st.ip6_dns, 16U);
    }

    /* Count valid ARP entries (indices 0..ARP_TABLE_SIZE-1). */
    uint8_t arp_cnt = 0U;
    for (size_t i = 0U; i < ARP_TABLE_SIZE; i++) {
        ip4_addr_t *ip_ret = NULL;
        struct netif *netif_ret = NULL;
        struct eth_addr *eth_ret = NULL;
        if (etharp_get_entry(i, &ip_ret, &netif_ret, &eth_ret) != 0) {
            arp_cnt++;
        }
    }
    s_st.arp_entries = arp_cnt;

    /* Snapshot link-local and first global IPv6 address from s_netif. */
    s_st.ip6_ll_valid = 0U;
    s_st.ip6_ll_state = 0U;
    net_zero(s_st.ip6_ll, 16U);
    s_st.ip6_global_valid = 0U;
    s_st.ip6_global_state = 0U;
    net_zero(s_st.ip6_global, 16U);
    for (s8_t i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
        u8_t ast = netif_ip6_addr_state(&s_netif, i);
        if (ast == IP6_ADDR_INVALID) {
            continue;
        }
        const ip6_addr_t *a6 = netif_ip6_addr(&s_netif, i);
        if (ip6_addr_islinklocal(a6) && !s_st.ip6_ll_valid) {
            s_st.ip6_ll_valid = ip6_addr_isvalid(ast) ? 1U : 0U;
            s_st.ip6_ll_state = ast;
            ip6_lwip_to_bytes(a6, s_st.ip6_ll);
        } else if (!ip6_addr_islinklocal(a6) && !ip6_addr_isany(a6) && !s_st.ip6_global_valid) {
            s_st.ip6_global_valid = ip6_addr_isvalid(ast) ? 1U : 0U;
            s_st.ip6_global_state = ast;
            ip6_lwip_to_bytes(a6, s_st.ip6_global);
        }
    }
    s_st.tcp_state = s_tcp.state;
}

/* ---------- lwIP netif callbacks ---------- */

static err_t ar6k_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (p == NULL || p->tot_len < 14U || p->tot_len > sizeof(s_tx_eth_buf)) {
        return ERR_BUF;
    }
    u16_t copied = pbuf_copy_partial(p, s_tx_eth_buf, p->tot_len, 0U);
    if (copied != p->tot_len) {
        return ERR_BUF;
    }
    uint16_t etype = get_be16(s_tx_eth_buf + 12U);
    uint16_t plen = (uint16_t)(copied - 14U);
    int rc = wifi_send_eth_frame(s_tx_eth_buf, etype, s_tx_eth_buf + 14U, plen);
    if (rc != WIFI_OK) {
        return ERR_IF;
    }
    if (etype == NET_ETH_ARP) {
        s_st.tx_arp++;
    } else if (etype == NET_ETH_IPV4) {
        s_st.tx_ip++;
        if (plen >= 20U) {
            uint8_t proto = s_tx_eth_buf[14U + 9U];
            if (proto == NET_PROTO_ICMP) {
                s_st.tx_icmp++;
            } else if (proto == NET_PROTO_UDP) {
                s_st.tx_udp++;
            } else if (proto == NET_PROTO_TCP) {
                s_st.tx_tcp++;
            }
        }
    } else if (etype == NET_ETH_IPV6) {
        s_st.tx_ip6++;
        if (plen >= 40U) {
            uint8_t nh = s_tx_eth_buf[14U + 6U];
            if (nh == NET_PROTO_ICMPV6) {
                s_st.tx_icmp6++;
            } else if (nh == NET_PROTO_UDP) {
                s_st.tx_udp++;
            } else if (nh == NET_PROTO_TCP) {
                s_st.tx_tcp++;
            }
        }
    }
    return ERR_OK;
}

static err_t ar6k_netif_init(struct netif *netif) {
    netif->name[0] = 'w';
    netif->name[1] = 'l';
    netif->hostname = "CatFishOS";
    netif->output = etharp_output;
    netif->output_ip6 = ethip6_output;
    netif->linkoutput = ar6k_linkoutput;
    netif->mtu = 1500U;
    netif->mtu6 = 1500U;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    netif->hwaddr_len = 6U;
    refresh_local_mac();
    return ERR_OK;
}

static void net_status_cb(struct netif *netif) {
    (void)netif;
    net_sync_state();
}

/* ---------- RAW ICMPv4 / ICMPv6 Echo handlers ---------- */

static u8_t ping_raw_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr) {
    (void)arg;
    (void)pcb;
    if (!s_ping.active || s_ping.done || p == NULL || addr == NULL) {
        return 0U;
    }
    u16_t off = ip_current_header_tot_len();
    if (p->tot_len < (u16_t)(off + 8U)) {
        return 0U;
    }
    uint8_t hdr[8];
    if (pbuf_copy_partial(p, hdr, 8U, off) != 8U) {
        return 0U;
    }
    uint16_t id = get_be16(hdr + 4U);
    uint16_t seq = get_be16(hdr + 6U);
    if (id != s_ping.id || seq != s_ping.seq) {
        return 0U;
    }

    if (!s_ping.is_ip6 && IP_IS_V4(addr) && hdr[0] == ICMP_ER) {
        if (ip4_lwip_to_host(ip_2_ip4(addr)) != s_ping.dst_ip4) {
            return 0U;
        }
        const struct ip_hdr *ih = ip4_current_header();
        uint8_t ttl = (ih != NULL) ? IPH_TTL(ih) : 0U;
        s_ping.done = 1U;
        s_ping.ttl = ttl;
        s_ping.rtt_ms = (uint32_t)(sys_now() - s_ping.tx_ms);
        s_st.last_ping_ok = 1U;
        s_st.last_ping_is_ip6 = 0U;
        s_st.last_ping_ttl = ttl;
        s_st.last_ping_ip = s_ping.dst_ip4;
        s_st.last_ping_rtt_ms = s_ping.rtt_ms;
        pbuf_free(p);
        return 1U;
    }
    if (s_ping.is_ip6 && IP_IS_V6(addr) && hdr[0] == ICMP6_TYPE_EREP) {
        uint8_t src6[16];
        ip6_lwip_to_bytes(ip_2_ip6(addr), src6);
        int eq = 1;
        for (int i = 0; i < 16; i++) {
            if (src6[i] != s_ping.dst_ip6[i]) {
                eq = 0;
                break;
            }
        }
        if (!eq) {
            return 0U;
        }
        const struct ip6_hdr *ih6 = ip6_current_header();
        uint8_t hlim = (ih6 != NULL) ? IP6H_HOPLIM(ih6) : 0U;
        s_ping.done = 1U;
        s_ping.ttl = hlim;
        s_ping.rtt_ms = (uint32_t)(sys_now() - s_ping.tx_ms);
        s_st.last_ping_ok = 1U;
        s_st.last_ping_is_ip6 = 1U;
        s_st.last_ping_ttl = hlim;
        net_copy(s_st.last_ping_ip6, src6, 16U);
        s_st.last_ping_rtt_ms = s_ping.rtt_ms;
        pbuf_free(p);
        return 1U;
    }
    return 0U;
}

int net_ping_start(uint32_t dst_ip, uint16_t seq, uint32_t now_ms) {
    net_sync_state();
    if (s_st.ip == 0U || dst_ip == 0U || s_icmp4_pcb == NULL) {
        return NET_ERR_STATE;
    }
    catfish_lwip_set_now(now_ms);
    struct pbuf *p = pbuf_alloc(PBUF_IP, (u16_t)(8U + NET_PING_DATA_LEN), PBUF_RAM);
    if (p == NULL) {
        return NET_ERR_IO;
    }
    uint8_t *d = (uint8_t *)p->payload;
    net_zero(d, p->len);
    d[0] = ICMP_ECHO;
    d[1] = 0U;
    put_be16(d + 4U, NET_PING_ID);
    put_be16(d + 6U, seq);
    for (uint32_t i = 8U; i < p->len; i++) {
        d[i] = (uint8_t)(0x30U + (i & 0x1FU));
    }
    put_be16(d + 2U, 0U);
    uint16_t cs = inet_chksum(d, p->len);
    d[2] = (uint8_t)(cs & 0xFFU);
    d[3] = (uint8_t)((cs >> 8) & 0xFFU);

    net_zero(&s_ping, sizeof(s_ping));
    s_ping.active = 1U;
    s_ping.id = NET_PING_ID;
    s_ping.seq = seq;
    s_ping.dst_ip4 = dst_ip;
    s_ping.tx_ms = now_ms;

    ip_addr_t target;
    IP_SET_TYPE_VAL(target, IPADDR_TYPE_V4);
    ip4_host_to_lwip(dst_ip, ip_2_ip4(&target));
    err_t err = raw_sendto(s_icmp4_pcb, p, &target);
    pbuf_free(p);
    if (err != ERR_OK) {
        s_ping.active = 0U;
        return NET_ERR_IO;
    }
    return NET_OK;
}

int net_ping6_start(const uint8_t dst_ip6[16], uint16_t seq, uint32_t now_ms) {
    if (dst_ip6 == NULL || s_icmp6_pcb == NULL) {
        return NET_ERR_INVAL;
    }
    net_sync_state();
    if (!s_st.ip6_ll_valid && !s_st.ip6_global_valid) {
        return NET_ERR_STATE;
    }
    catfish_lwip_set_now(now_ms);
    struct pbuf *p = pbuf_alloc(PBUF_IP, (u16_t)(8U + NET_PING_DATA_LEN), PBUF_RAM);
    if (p == NULL) {
        return NET_ERR_IO;
    }
    uint8_t *d = (uint8_t *)p->payload;
    net_zero(d, p->len);
    d[0] = ICMP6_TYPE_EREQ;
    d[1] = 0U;
    put_be16(d + 4U, NET_PING_ID);
    put_be16(d + 6U, seq);
    for (uint32_t i = 8U; i < p->len; i++) {
        d[i] = (uint8_t)(0x30U + (i & 0x1FU));
    }

    net_zero(&s_ping, sizeof(s_ping));
    s_ping.active = 1U;
    s_ping.is_ip6 = 1U;
    s_ping.id = NET_PING_ID;
    s_ping.seq = seq;
    net_copy(s_ping.dst_ip6, dst_ip6, 16U);
    s_ping.tx_ms = now_ms;

    ip_addr_t target;
    IP_SET_TYPE_VAL(target, IPADDR_TYPE_V6);
    ip6_bytes_to_lwip(dst_ip6, ip_2_ip6(&target));
    err_t err = raw_sendto(s_icmp6_pcb, p, &target);
    pbuf_free(p);
    if (err != ERR_OK) {
        s_ping.active = 0U;
        return NET_ERR_IO;
    }
    return NET_OK;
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

/* ---------- DNS (A / AAAA / dual-stack) ---------- */

static void dns_found_cb(const char *name, const ip_addr_t *ipaddr, void *arg) {
    (void)name;
    (void)arg;
    if (!s_dns.active || s_dns.result != 0) {
        return;
    }
    if (ipaddr == NULL) {
        s_dns.result = -1;
        return;
    }
    net_zero(&s_dns.ans, sizeof(s_dns.ans));
    if (IP_IS_V6(ipaddr)) {
        s_dns.ans.is_ip6 = 1U;
        ip6_lwip_to_bytes(ip_2_ip6(ipaddr), s_dns.ans.u.ip6);
    } else {
        s_dns.ans.is_ip6 = 0U;
        s_dns.ans.u.ip4 = ip4_lwip_to_host(ip_2_ip4(ipaddr));
    }
    s_dns.result = 1;
}

static void ensure_dns_servers(void) {
    net_sync_state();
    int has4 = (s_st.dns != 0U);
    int has6 = (s_st.ip6_dns_valid != 0U);
    if (!has4 && s_st.ip != 0U) {
        ip_addr_t d;
        IP_SET_TYPE_VAL(d, IPADDR_TYPE_V4);
        ip4_host_to_lwip(net_ip4(1U, 1U, 1U, 1U), ip_2_ip4(&d));
        dns_setserver(0U, &d);
    }
    if (!has6 && s_st.ip6_global_valid) {
        ip_addr_t d6;
        IP_SET_TYPE_VAL(d6, IPADDR_TYPE_V6);
        static const uint8_t cf_dns6[16] = {
            0x26, 0x06, 0x47, 0x00, 0x47, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x11
        };
        ip6_bytes_to_lwip(cf_dns6, ip_2_ip6(&d6));
        dns_setserver(has4 ? 1U : 2U, &d6);
    }
}

int net_dns_start_family(const char *host, int prefer_ip6, uint32_t now_ms) {
    if (host == NULL || host[0] == '\0') {
        return NET_ERR_INVAL;
    }
    net_sync_state();
    struct net_ip_addr lit;
    if (net_parse_addr(host, &lit) == NET_OK) {
        if ((prefer_ip6 == 0 && lit.is_ip6) || (prefer_ip6 == 1 && !lit.is_ip6)) {
            return NET_ERR_INVAL;
        }
        net_zero(&s_dns, sizeof(s_dns));
        s_dns.active = 1U;
        s_dns.result = 1;
        s_dns.ans = lit;
        return NET_OK;
    }
    if (s_st.ip == 0U && !s_st.ip6_global_valid) {
        return NET_ERR_STATE;
    }
    catfish_lwip_set_now(now_ms);
    ensure_dns_servers();

    u8_t addrtype = LWIP_DNS_ADDRTYPE_IPV4;
    if (prefer_ip6 == 1) {
        addrtype = LWIP_DNS_ADDRTYPE_IPV6;
    } else if (prefer_ip6 == 2) {
        addrtype = s_st.ip6_global_valid
                       ? LWIP_DNS_ADDRTYPE_IPV6_IPV4
                       : LWIP_DNS_ADDRTYPE_IPV4_IPV6;
    }

    net_zero(&s_dns, sizeof(s_dns));
    s_dns.active = 1U;
    s_dns.start_ms = now_ms;
    ip_addr_t resolved;
    err_t err = dns_gethostbyname_addrtype(host, &resolved, dns_found_cb, NULL, addrtype);
    if (err == ERR_OK) {
        dns_found_cb(host, &resolved, NULL);
        return NET_OK;
    }
    if (err == ERR_INPROGRESS) {
        return NET_OK;
    }
    s_dns.active = 0U;
    return NET_ERR_IO;
}

int net_dns_start(const char *host, uint32_t now_ms) {
    return net_dns_start_family(host, 0, now_ms);
}

int net_dns_poll_addr(struct net_ip_addr *out_addr) {
    if (!s_dns.active) {
        return NET_ERR_STATE;
    }
    if (s_dns.result == 0) {
        return 0;
    }
    int rc = s_dns.result;
    if (rc == 1 && out_addr != NULL) {
        *out_addr = s_dns.ans;
    }
    s_dns.active = 0U;
    return rc;
}

int net_dns_poll(uint32_t *out_ip) {
    struct net_ip_addr a;
    int rc = net_dns_poll_addr(&a);
    if (rc == 1) {
        if (a.is_ip6) {
            return -1;
        }
        if (out_ip != NULL) {
            *out_ip = a.u.ip4;
        }
    }
    return rc;
}

/* ---------- Single-socket dual-stack TCP client ---------- */

static uint16_t tcp_rx_used(void) {
    return (uint16_t)(s_tcp.rx_head - s_tcp.rx_tail);
}

static uint16_t tcp_rx_free(void) {
    return (uint16_t)(NET_TCP_RX_SIZE - tcp_rx_used());
}

static void tcp_err_cb(void *arg, err_t err) {
    (void)arg;
    (void)err;
    s_tcp.pcb = NULL;
    s_tcp.state = NET_TCP_RESET;
    s_tcp.peer_closed = 1U;
    s_st.tcp_state = s_tcp.state;
}

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    (void)arg;
    if (err != ERR_OK) {
        if (p != NULL) {
            pbuf_free(p);
        }
        return err;
    }
    if (p == NULL) {
        s_tcp.peer_closed = 1U;
        if (s_tcp.state == NET_TCP_FIN_WAIT) {
            s_tcp.state = NET_TCP_CLOSED;
            s_st.tcp_state = s_tcp.state;
        }
        return ERR_OK;
    }
    uint16_t space = tcp_rx_free();
    if (space < p->tot_len) {
        return ERR_MEM; /* lwIP will retry once app drains rx_buf */
    }
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        const uint8_t *b = (const uint8_t *)q->payload;
        for (u16_t i = 0U; i < q->len; i++) {
            s_tcp.rx_buf[s_tcp.rx_head & (NET_TCP_RX_SIZE - 1U)] = b[i];
            s_tcp.rx_head++;
        }
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t tcp_connected_cb(void *arg, struct tcp_pcb *tpcb, err_t err) {
    (void)arg;
    if (err != ERR_OK) {
        s_tcp.state = NET_TCP_RESET;
        s_tcp.peer_closed = 1U;
        s_st.tcp_state = s_tcp.state;
        return err;
    }
    s_tcp.state = NET_TCP_ESTABLISHED;
    s_st.tcp_state = s_tcp.state;
    tcp_recv(tpcb, tcp_recv_cb);
    return ERR_OK;
}

int net_tcp_connect_addr(const struct net_ip_addr *dst, uint16_t dst_port, uint32_t now_ms) {
    if (dst == NULL || dst_port == 0U) {
        return NET_ERR_INVAL;
    }
    net_sync_state();
    if ((!dst->is_ip6 && (s_st.ip == 0U || dst->u.ip4 == 0U)) ||
        (dst->is_ip6 && !s_st.ip6_ll_valid && !s_st.ip6_global_valid)) {
        return NET_ERR_STATE;
    }
    catfish_lwip_set_now(now_ms);
    if (s_tcp.pcb != NULL) {
        tcp_arg(s_tcp.pcb, NULL);
        tcp_err(s_tcp.pcb, NULL);
        tcp_recv(s_tcp.pcb, NULL);
        tcp_abort(s_tcp.pcb);
        s_tcp.pcb = NULL;
    }
    net_zero(&s_tcp, sizeof(s_tcp));

    struct tcp_pcb *pcb = tcp_new_ip_type(dst->is_ip6 ? IPADDR_TYPE_V6 : IPADDR_TYPE_V4);
    if (pcb == NULL) {
        return NET_ERR_IO;
    }
    ip_addr_t target;
    if (dst->is_ip6) {
        IP_SET_TYPE_VAL(target, IPADDR_TYPE_V6);
        ip6_bytes_to_lwip(dst->u.ip6, ip_2_ip6(&target));
    } else {
        IP_SET_TYPE_VAL(target, IPADDR_TYPE_V4);
        ip4_host_to_lwip(dst->u.ip4, ip_2_ip4(&target));
    }
    tcp_arg(pcb, NULL);
    tcp_err(pcb, tcp_err_cb);
    tcp_recv(pcb, tcp_recv_cb);
    err_t err = tcp_connect(pcb, &target, dst_port, tcp_connected_cb);
    if (err != ERR_OK) {
        tcp_arg(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_abort(pcb);
        return NET_ERR_IO;
    }
    s_tcp.pcb = pcb;
    s_tcp.state = NET_TCP_SYN_SENT;
    s_st.tcp_state = s_tcp.state;
    return NET_OK;
}

int net_tcp_connect(uint32_t dst_ip, uint16_t dst_port, uint32_t now_ms) {
    struct net_ip_addr a;
    net_zero(&a, sizeof(a));
    a.u.ip4 = dst_ip;
    return net_tcp_connect_addr(&a, dst_port, now_ms);
}

int net_tcp_connect6(const uint8_t dst_ip6[16], uint16_t dst_port, uint32_t now_ms) {
    if (dst_ip6 == NULL) {
        return NET_ERR_INVAL;
    }
    struct net_ip_addr a;
    a.is_ip6 = 1U;
    net_copy(a.u.ip6, dst_ip6, 16U);
    return net_tcp_connect_addr(&a, dst_port, now_ms);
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
    if (s_tcp.state != NET_TCP_ESTABLISHED || s_tcp.pcb == NULL) {
        return NET_ERR_STATE;
    }
    if (data == NULL || len == 0U) {
        return 0;
    }
    catfish_lwip_set_now(now_ms);
    u16_t avail = tcp_sndbuf(s_tcp.pcb);
    if (avail == 0U) {
        return NET_ERR_BUSY;
    }
    u16_t send_len = (len < avail) ? len : avail;
    err_t err = tcp_write(s_tcp.pcb, data, send_len, TCP_WRITE_FLAG_COPY);
    if (err == ERR_MEM) {
        return NET_ERR_BUSY;
    }
    if (err != ERR_OK) {
        return NET_ERR_IO;
    }
    (void)tcp_output(s_tcp.pcb);
    return (int)send_len;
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
    catfish_lwip_set_now(now_ms);
    if (s_tcp.pcb != NULL) {
        struct tcp_pcb *pcb = s_tcp.pcb;
        s_tcp.pcb = NULL;
        tcp_arg(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_recv(pcb, NULL);
        if (s_tcp.state == NET_TCP_ESTABLISHED) {
            s_tcp.state = NET_TCP_FIN_WAIT;
            s_st.tcp_state = s_tcp.state;
            if (tcp_close(pcb) != ERR_OK) {
                tcp_abort(pcb);
                s_tcp.state = NET_TCP_CLOSED;
                s_st.tcp_state = s_tcp.state;
            }
        } else {
            tcp_abort(pcb);
            s_tcp.state = NET_TCP_CLOSED;
            s_st.tcp_state = s_tcp.state;
        }
    } else {
        s_tcp.state = NET_TCP_CLOSED;
        s_st.tcp_state = s_tcp.state;
    }
}

/* ---------- Ethernet RX, DHCP, lifecycle ---------- */

static void net_eth_rx_bridge(const uint8_t src[6], const uint8_t dst[6],
                              uint16_t ethertype, const uint8_t *payload,
                              uint16_t len, void *ctx) {
    (void)ctx;
    if (!s_lwip_inited || src == NULL || dst == NULL || (len > 0U && payload == NULL)) {
        return;
    }
    if ((uint32_t)len + 14U > NET_MAX_ETH_FRAME) {
        return;
    }
    if (ethertype == NET_ETH_ARP && len >= 28U) {
        const uint8_t *shw = payload + 8U;
        int all_zero = (shw[0] | shw[1] | shw[2] | shw[3] | shw[4] | shw[5]) == 0U;
        uint32_t sip = ((uint32_t)payload[14] << 24) | ((uint32_t)payload[15] << 16) |
                       ((uint32_t)payload[16] << 8)  | (uint32_t)payload[17];
        if (all_zero || (shw[0] & 0x01U) != 0U || (s_st.ip != 0U && sip == s_st.ip)) {
            return;
        }
    }
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)(14U + len), PBUF_POOL);
    if (p == NULL) {
        return;
    }
    uint8_t hdr[14];
    net_copy(hdr + 0U, dst, 6U);
    net_copy(hdr + 6U, src, 6U);
    put_be16(hdr + 12U, ethertype);
    if (pbuf_take_at(p, hdr, 14U, 0U) != ERR_OK ||
        (len > 0U && pbuf_take_at(p, payload, len, 14U) != ERR_OK)) {
        pbuf_free(p);
        return;
    }

    if (ethertype == NET_ETH_ARP) {
        s_st.rx_arp++;
    } else if (ethertype == NET_ETH_IPV4) {
        s_st.rx_ip++;
        if (len >= 20U) {
            uint8_t proto = payload[9];
            if (proto == NET_PROTO_ICMP) {
                s_st.rx_icmp++;
            } else if (proto == NET_PROTO_UDP) {
                s_st.rx_udp++;
            } else if (proto == NET_PROTO_TCP) {
                s_st.rx_tcp++;
            }
        }
    } else if (ethertype == NET_ETH_IPV6) {
        s_st.rx_ip6++;
        if (len >= 40U) {
            uint8_t nh = payload[6];
            if (nh == NET_PROTO_ICMPV6) {
                s_st.rx_icmp6++;
            } else if (nh == NET_PROTO_UDP) {
                s_st.rx_udp++;
            } else if (nh == NET_PROTO_TCP) {
                s_st.rx_tcp++;
            }
        }
    }

    if (s_netif.input(p, &s_netif) != ERR_OK) {
        pbuf_free(p);
    }
    net_sync_state();
}

void net_rx_eth(const uint8_t src[6], const uint8_t dst[6],
                uint16_t ethertype, const uint8_t *payload, uint16_t len) {
    net_eth_rx_bridge(src, dst, ethertype, payload, len, NULL);
}

void net_init(void) {
    if (!s_lwip_inited) {
        lwip_init();
        ip4_addr_t z;
        ip4_addr_set_zero(&z);
        (void)netif_add(&s_netif, &z, &z, &z, NULL, ar6k_netif_init, ethernet_input);
        netif_set_default(&s_netif);
        netif_set_status_callback(&s_netif, net_status_cb);
        s_icmp4_pcb = raw_new(IP_PROTO_ICMP);
        if (s_icmp4_pcb != NULL) {
            raw_recv(s_icmp4_pcb, ping_raw_recv, NULL);
            raw_bind(s_icmp4_pcb, IP_ADDR_ANY);
        }
        s_icmp6_pcb = raw_new(IP6_NEXTH_ICMP6);
        if (s_icmp6_pcb != NULL) {
            s_icmp6_pcb->chksum_reqd = 1U;
            s_icmp6_pcb->chksum_offset = 2U;
            raw_recv(s_icmp6_pcb, ping_raw_recv, NULL);
            raw_bind(s_icmp6_pcb, IP6_ADDR_ANY);
        }
        s_lwip_inited = 1U;
    }
    net_reset();
    wifi_set_eth_rx_cb(net_eth_rx_bridge, NULL);
}

static void clear_ip6_addrs(void) {
    for (s8_t i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
        netif_ip6_addr_set_state(&s_netif, i, IP6_ADDR_INVALID);
        ip6_addr_set_zero(ip_2_ip6(&s_netif.ip6_addr[i]));
    }
}

void net_reset(void) {
    if (s_lwip_inited) {
        net_tcp_close(sys_now());
        dhcp_stop(&s_netif);
        dhcp6_disable(&s_netif);
        ip4_addr_t z;
        ip4_addr_set_zero(&z);
        netif_set_addr(&s_netif, &z, &z, &z);
        clear_ip6_addrs();
        for (u8_t i = 0U; i < DNS_MAX_SERVERS; i++) {
            dns_setserver(i, NULL);
        }
        refresh_local_mac();
        netif_set_up(&s_netif);
        netif_set_link_up(&s_netif);
    }
    s_dhcp_started = 0U;
    s_dhcp_failed = 0U;
    s_dhcp_start_ms = 0U;
    net_zero(&s_ping, sizeof(s_ping));
    net_zero(&s_dns, sizeof(s_dns));
    net_zero(&s_tcp, sizeof(s_tcp));
    net_zero(&s_st, sizeof(s_st));
}

void net_link_up(void) {
    if (!s_lwip_inited) {
        net_init();
    }
    refresh_local_mac();
    netif_set_up(&s_netif);
    netif_set_link_up(&s_netif);
    netif_create_ip6_linklocal_address(&s_netif, 1);
    (void)dhcp6_enable_stateless(&s_netif);
    nd6_restart_netif(&s_netif);
    net_sync_state();
}

void net_link_down(void) {
    net_reset();
}

int net_set_static(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns) {
    if (ip == 0U || !s_lwip_inited) {
        return NET_ERR_INVAL;
    }
    dhcp_stop(&s_netif);
    s_dhcp_started = 0U;
    s_dhcp_failed = 0U;
    ip4_addr_t a, m, g;
    ip4_host_to_lwip(ip, &a);
    ip4_host_to_lwip(mask, &m);
    ip4_host_to_lwip(gw, &g);
    netif_set_addr(&s_netif, &a, &m, &g);
    if (dns != 0U) {
        ip_addr_t d;
        IP_SET_TYPE_VAL(d, IPADDR_TYPE_V4);
        ip4_host_to_lwip(dns, ip_2_ip4(&d));
        dns_setserver(0U, &d);
    }
    s_st.dhcp_state = NET_DHCP_BOUND;
    s_st.lease_s = 0U;
    net_sync_state();
    return NET_OK;
}

int net_arp_has(uint32_t ip) {
    if (!s_lwip_inited || ip == 0U || ip == 0xFFFFFFFFU) {
        return 0;
    }
    ip4_addr_t target;
    ip4_host_to_lwip(ip, &target);
    struct eth_addr *eth_ret = NULL;
    const ip4_addr_t *ip_ret = NULL;
    return (etharp_find_addr(&s_netif, &target, &eth_ret, &ip_ret) >= 0) ? 1 : 0;
}

int net_arp_prefetch(uint32_t ip) {
    if (!s_lwip_inited || s_st.ip == 0U || ip == 0U || ip == 0xFFFFFFFFU) {
        return NET_ERR_STATE;
    }
    if (net_arp_has(ip)) {
        return NET_OK;
    }
    ip4_addr_t target;
    ip4_host_to_lwip(ip, &target);
    return (etharp_query(&s_netif, &target, NULL) == ERR_OK) ? NET_OK : NET_ERR_IO;
}

int net_dhcp_start(uint32_t now_ms) {
    if (!s_lwip_inited) {
        return NET_ERR_STATE;
    }
    catfish_lwip_set_now(now_ms);
    refresh_local_mac();
    dhcp_stop(&s_netif);
    ip4_addr_t z;
    ip4_addr_set_zero(&z);
    netif_set_addr(&s_netif, &z, &z, &z);
    s_dhcp_started = 1U;
    s_dhcp_failed = 0U;
    s_dhcp_start_ms = now_ms;
    s_st.dhcp_state = NET_DHCP_DISCOVER;
    s_st.lease_s = 0U;
    err_t err = dhcp_start(&s_netif);
    if (err != ERR_OK) {
        s_dhcp_failed = 1U;
        s_st.dhcp_state = NET_DHCP_FAILED;
        return NET_ERR_IO;
    }
    net_sync_state();
    return NET_OK;
}

void net_tick(uint32_t now_ms) {
    if (!s_lwip_inited) {
        return;
    }
    catfish_lwip_set_now(now_ms);
    sys_check_timeouts();
    if (s_dhcp_started && !s_dhcp_failed && s_st.ip == 0U &&
        (uint32_t)(now_ms - s_dhcp_start_ms) >= 10000U) {
        s_dhcp_failed = 1U;
    }
    net_sync_state();
}

void net_get_state(struct net_state *out) {
    if (out != NULL) {
        if (s_lwip_inited) {
            net_sync_state();
        }
        *out = s_st;
    }
}
