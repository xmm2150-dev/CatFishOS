/*
 * lwipopts.h - Freestanding dual-stack IPv4 + IPv6 configuration for CatFishOS.
 *
 * Uses raw callback API (NO_SYS=1), static lwIP memory pools/heap inside BSS,
 * zero float, zero 64-bit division, single AR6005G Wi-Fi Ethernet interface.
 */
#ifndef CATFISHOS_LWIPOPTS_H
#define CATFISHOS_LWIPOPTS_H

#define NO_SYS                          1
#define SYS_LIGHTWEIGHT_PROT            0

#define LWIP_NETCONN                    0
#define LWIP_SOCKET                     0
#define LWIP_NETIF_API                  0
#define LWIP_CALLBACK_API               1

#define LWIP_SINGLE_NETIF               1
#define LWIP_HAVE_LOOPIF                0
#define LWIP_NETIF_LOOPBACK             0
#define LWIP_NETIF_STATUS_CALLBACK      1
#define LWIP_NETIF_LINK_CALLBACK        0
#define LWIP_NETIF_HOSTNAME             1
#define LWIP_NUM_NETIF_CLIENT_DATA      0

#define LWIP_ETHERNET                   1
#define LWIP_ARP                        1
#define ETHARP_SUPPORT_STATIC_ENTRIES   0
#define ETHARP_TRUST_IP_MAC             0
#define ARP_TABLE_SIZE                  8
#define ARP_QUEUEING                    1
#define MEMP_NUM_ARP_QUEUE              4

#define LWIP_IPV4                       1
#define IP_FORWARD                      0
#define IP_REASSEMBLY                   1
#define IP_FRAG                         1
#define IP_REASS_MAX_PBUFS              4

#define LWIP_ICMP                       1
#define LWIP_IGMP                       0
#define LWIP_AUTOIP                     0

#define LWIP_DHCP                       1
#define LWIP_DHCP_CHECK_LINK_UP         0
#define LWIP_DHCP_DOES_ACD_CHECK        0
#define LWIP_ACD                        0
#define LWIP_DHCP_BOOTP_FILE            0
#define LWIP_DHCP_GET_NTP_SRV           0
#define LWIP_DHCP_MAX_DNS_SERVERS       2

/* IPv6 dual-stack: link-local, SLAAC, RS/RA, NDP, RDNSS, stateless DHCPv6,
 * ICMPv6, fragment/reassembly. */
#define LWIP_IPV6                       1
#define LWIP_IPV6_NUM_ADDRESSES         3
#define LWIP_IPV6_FORWARD               0
#define LWIP_IPV6_FRAG                  1
#define LWIP_IPV6_REASS                 1
#define LWIP_IPV6_SEND_ROUTER_SOLICIT   1
#define LWIP_IPV6_AUTOCONFIG            1
#define LWIP_IPV6_ADDRESS_LIFETIMES     1
#define LWIP_IPV6_DUP_DETECT_ATTEMPTS   1
#define LWIP_IPV6_MLD                   0
#define LWIP_IPV6_DHCP6                 1
#define LWIP_IPV6_DHCP6_STATELESS       1
#define LWIP_IPV6_DHCP6_STATEFUL        0
#define LWIP_ND6_QUEUEING               1
#define LWIP_ND6_NUM_NEIGHBORS          8
#define LWIP_ND6_NUM_DESTINATIONS       8
#define LWIP_ND6_NUM_PREFIXES           5
#define LWIP_ND6_NUM_ROUTERS            3
#define LWIP_ND6_RDNSS_MAX_DNS_SERVERS  2
#define LWIP_IPV6_SCOPES                0
#define LWIP_ICMP6                      1
#define LWIP_ICMP6_DATASIZE             8

#define LWIP_RAW                        1
#define LWIP_UDP                        1
#define LWIP_TCP                        1
#define LWIP_ALTCP                      0
#define LWIP_DNS                        1
#define DNS_TABLE_SIZE                  4
#define DNS_MAX_SERVERS                 4
#define DNS_MAX_NAME_LENGTH             128
#define DNS_DOES_NAME_CHECK             1

#ifdef CATFISHOS_HOST_TEST
#define MEM_ALIGNMENT                   8
#else
#define MEM_ALIGNMENT                   4
#endif
#define MEM_SIZE                        (32U * 1024U)
#define MEM_LIBC_MALLOC                 0
#define MEMP_MEM_MALLOC                 0

#define PBUF_POOL_SIZE                  20
#define PBUF_POOL_BUFSIZE               1536
#define MEMP_NUM_PBUF                   20
#define MEMP_NUM_RAW_PCB                4
#define MEMP_NUM_UDP_PCB                6
#define MEMP_NUM_TCP_PCB                4
#define MEMP_NUM_TCP_PCB_LISTEN         2
#define MEMP_NUM_TCP_SEG                24
#define MEMP_NUM_REASSDATA              4
#define MEMP_NUM_FRAG_PBUF              8
#define MEMP_NUM_SYS_TIMEOUT            16

#define TCP_MSS                         1360
#define TCP_WND                         (4 * TCP_MSS)
#define TCP_SND_BUF                     (4 * TCP_MSS)
#define TCP_SND_QUEUELEN                16
#define TCP_QUEUE_OOSEQ                 1

#define LWIP_CHECKSUM_ON_COPY           0
#define LWIP_CHECKSUM_CTRL_PER_NETIF    0
#define LWIP_CHKSUM_ALGORITHM           2
#define CHECKSUM_GEN_IP                 1
#define CHECKSUM_GEN_UDP                1
#define CHECKSUM_GEN_TCP                1
#define CHECKSUM_GEN_ICMP               1
#define CHECKSUM_GEN_ICMP6              1
#define CHECKSUM_CHECK_IP               1
#define CHECKSUM_CHECK_UDP              1
#define CHECKSUM_CHECK_TCP              1
#define CHECKSUM_CHECK_ICMP             1
#define CHECKSUM_CHECK_ICMP6            1

#define LWIP_STATS                      0
#define LWIP_STATS_DISPLAY              0
#define LWIP_DEBUG                      0
#define LWIP_NOASSERT                   1
#define LWIP_PROVIDE_ERRNO              1
#define LWIP_TIMEVAL_PRIVATE            0
#define LWIP_MULTICAST_TX_OPTIONS       0
#define LWIP_SO_RCVTIMEO                0

#endif /* CATFISHOS_LWIPOPTS_H */
