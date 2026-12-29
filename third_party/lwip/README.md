# lwIP 2.2.1

Unmodified upstream sources from `lwIP` (`STABLE-2_2_1_RELEASE`,
BSD-3-Clause license in `COPYING`):

- `src/include/lwip/` and `src/include/netif/{etharp,ethernet}.h`
- `src/core/{def,dns,inet_chksum,init,ip,mem,memp,netif,pbuf,raw,stats,sys,tcp,tcp_in,tcp_out,timeouts,udp}.c`
- `src/core/ipv4/{dhcp,etharp,icmp,ip4,ip4_addr,ip4_frag}.c`
- `src/core/ipv6/{dhcp6,ethip6,icmp6,inet6,ip6,ip6_addr,ip6_frag,mld6,nd6}.c`
- `src/netif/ethernet.c`

CatFishOS integration files in this directory:

- `lwipopts.h` (NO_SYS=1, dual-stack IPv4 + IPv6, SLAAC, NDP, RDNSS,
  stateless DHCPv6, ICMPv4/ICMPv6, DNS, DHCPv4, TCP, UDP, static 32 KiB heap)
- `arch/cc.h` (ARMv6KZ little-endian freestanding compiler definitions)
- `freestanding/{string,stdlib,stdio}.h` (target-only freestanding shims)
- `lwip_sys.c` (`sys_now()`, PRNG, weak freestanding libc shims)
