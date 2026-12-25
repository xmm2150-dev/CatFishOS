/*
 * net.h - Lightweight freestanding IPv4 stack for CatFishOS.
 *
 * Implements ARP, IPv4, ICMP echo client/server, UDP, DHCPv4 client,
 * DNS A-record resolver, and a single-socket TCP client directly over
 * wifi_send_eth_frame() / wifi_set_eth_rx_cb().  Zero heap, zero float,
 * static BSS (~6 KiB), byte-wise unaligned-safe wire parsing.
 */
#ifndef CATFISHOS_NET_H
#define CATFISHOS_NET_H

#include <stddef.h>
#include <stdint.h>

#define NET_OK           0
#define NET_ERR_INVAL   (-1)
#define NET_ERR_STATE   (-2)
#define NET_ERR_TIMEOUT (-3)
#define NET_ERR_IO      (-4)
#define NET_ERR_BUSY    (-5)
#define NET_ERR_RESET   (-6)

#define NET_ETH_ARP      0x0806U
#define NET_ETH_IPV4     0x0800U

#define NET_PROTO_ICMP   1U
#define NET_PROTO_TCP    6U
#define NET_PROTO_UDP    17U

enum net_dhcp_state {
    NET_DHCP_IDLE     = 0,
    NET_DHCP_DISCOVER = 1,
    NET_DHCP_REQUEST  = 2,
    NET_DHCP_BOUND    = 3,
    NET_DHCP_FAILED   = 4
};

enum net_tcp_state {
    NET_TCP_CLOSED      = 0,
    NET_TCP_SYN_SENT    = 1,
    NET_TCP_ESTABLISHED = 2,
    NET_TCP_FIN_WAIT    = 3,
    NET_TCP_RESET       = 4
};

struct net_state {
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns;
    uint32_t lease_s;
    uint8_t  dhcp_state;
    uint8_t  arp_entries;
    uint8_t  tcp_state;
    uint8_t  last_ping_ok;
    uint8_t  last_ping_ttl;
    uint32_t last_ping_ip;
    uint32_t last_ping_rtt_ms;
    uint32_t rx_ip;
    uint32_t tx_ip;
    uint32_t rx_arp;
    uint32_t tx_arp;
    uint32_t rx_icmp;
    uint32_t tx_icmp;
    uint32_t rx_udp;
    uint32_t tx_udp;
    uint32_t rx_tcp;
    uint32_t tx_tcp;
};

static inline uint32_t net_ip4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) |
           ((uint32_t)c << 8) | (uint32_t)d;
}

int  net_parse_ip4(const char *s, uint32_t *out);
void net_fmt_ip4(uint32_t ip, char *buf, size_t cap);

void net_init(void);
void net_reset(void);
void net_tick(uint32_t now_ms);
void net_get_state(struct net_state *out);
int  net_set_static(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);

/* Ethernet RX entry point (registered on Wi-Fi driver by net_init()). */
void net_rx_eth(const uint8_t src[6], const uint8_t dst[6],
                uint16_t ethertype, const uint8_t *payload, uint16_t len);

/* ARP prefetch helpers */
int  net_arp_has(uint32_t ip);
int  net_arp_prefetch(uint32_t ip);

/* DHCPv4 client */
int  net_dhcp_start(uint32_t now_ms);

/* ICMP Echo client (ping) */
int  net_ping_start(uint32_t dst_ip, uint16_t seq, uint32_t now_ms);
int  net_ping_poll(uint32_t *out_rtt_ms, uint8_t *out_ttl);

/* DNS A-record resolver */
int  net_dns_start(const char *host, uint32_t now_ms);
int  net_dns_poll(uint32_t *out_ip);

/* Single-socket TCP client */
int      net_tcp_connect(uint32_t dst_ip, uint16_t dst_port, uint32_t now_ms);
int      net_tcp_is_established(void);
int      net_tcp_is_closed(void);
int      net_tcp_peer_closed(void);
int      net_tcp_send(const uint8_t *data, uint16_t len, uint32_t now_ms);
uint16_t net_tcp_recv(uint8_t *out, uint16_t cap);
void     net_tcp_close(uint32_t now_ms);

#endif /* CATFISHOS_NET_H */
