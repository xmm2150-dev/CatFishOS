/*
 * wifi_svc.c - Asynchronous kernel worker thread for AR6005G Wi-Fi & IPv4.
 */
#include "wifi_svc.h"

#include "delay.h"
#include "ipc.h"
#include "irq.h"
#include "log.h"
#include "net.h"
#include "pm.h"
#include "thread.h"
#include "time.h"
#include "wifi.h"
#include "wifi_hw.h"

#include <stddef.h>

#define WIFI_SVC_MAX_SAVED         4U
#define WIFI_SVC_HOST_MAX          96U
#define WIFI_SVC_PATH_MAX          96U
#define WIFI_SVC_MAX_PERF_HOLD_MS  3000U
#define WIFI_SVC_FAST_POLL_ITERS   12U

enum wifi_svc_op {
    WIFI_SVC_OP_BOOT       = 1U,
    WIFI_SVC_OP_SCAN       = 2U,
    WIFI_SVC_OP_CONNECT    = 3U,
    WIFI_SVC_OP_DISCONNECT = 4U,
    WIFI_SVC_OP_OFF        = 5U,
    WIFI_SVC_OP_DHCP       = 6U,
    WIFI_SVC_OP_PING       = 7U,
    WIFI_SVC_OP_DNS        = 8U,
    WIFI_SVC_OP_HTTP       = 9U,
    WIFI_SVC_OP_PM_SYNC    = 10U,
    WIFI_SVC_OP_PING6      = 11U,
    WIFI_SVC_OP_DNS6       = 12U
};

struct wifi_saved_cred {
    uint8_t used;
    uint8_t has_pass;
    char    ssid[ATH6KL_IEEE80211_MAX_SSID_LEN + 1U];
    char    pass[ATH6KL_MAX_PASSPHRASE_LEN + 1U];
};

struct wifi_svc_cmd {
    uint32_t op;
    uint32_t mode;
    uint32_t count;
    uint8_t  has_ssid;
    uint8_t  has_pass;
    char     ssid[ATH6KL_IEEE80211_MAX_SSID_LEN + 1U];
    char     pass[ATH6KL_MAX_PASSPHRASE_LEN + 1U];
    char     host[WIFI_SVC_HOST_MAX];
    char     path[WIFI_SVC_PATH_MAX];
};

static ipc_port_t              s_port = IPC_PORT_NONE;
static thread_id_t             s_tid = THREAD_INVALID_ID;
static volatile int            s_running;
static volatile int            s_busy;
static volatile uint8_t        s_hw_locked;
static struct wifi_svc_cmd     s_cmd;
static struct wifi_saved_cred  s_saved[WIFI_SVC_MAX_SAVED];
static uint32_t                s_saved_next;
static uint8_t                 s_prev_link_state;
static uint32_t                s_pm_policy = WIFI_PM_AUTO;
static uint32_t                s_last_net_act_ms;
static uint32_t                s_last_data_rx;
static uint32_t                s_last_data_tx;
static uint32_t                s_active_depth;
static uint8_t                 s_paused_deep_idle;

static size_t svc_strnlen(const char *s, size_t max_len) {
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

static void svc_copy_str(char *dst, const char *src, size_t len) {
    for (size_t i = 0U; i < len; i++) {
        dst[i] = src[i];
    }
    dst[len] = '\0';
}

static int svc_str_eq(const char *a, const char *b) {
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

static void svc_save_cred(const char *ssid, const char *pass, uint8_t has_pass) {
    size_t slen = svc_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN);
    if (slen == 0U) {
        return;
    }
    uint32_t flags = irq_save();
    int slot = -1;
    for (uint32_t i = 0U; i < WIFI_SVC_MAX_SAVED; i++) {
        if (s_saved[i].used && svc_str_eq(s_saved[i].ssid, ssid)) {
            slot = (int)i;
            break;
        }
        if (!s_saved[i].used && slot < 0) {
            slot = (int)i;
        }
    }
    if (slot < 0) {
        slot = (int)(s_saved_next % WIFI_SVC_MAX_SAVED);
        s_saved_next++;
    }
    s_saved[slot].used = 1U;
    s_saved[slot].has_pass = has_pass;
    svc_copy_str(s_saved[slot].ssid, ssid, slen);
    if (has_pass && pass != NULL) {
        size_t plen = svc_strnlen(pass, ATH6KL_MAX_PASSPHRASE_LEN);
        svc_copy_str(s_saved[slot].pass, pass, plen);
    } else {
        s_saved[slot].pass[0] = '\0';
    }
    irq_restore(flags);
}

static const struct wifi_saved_cred *svc_find_cred(const char *ssid) {
    if (ssid == NULL || ssid[0] == '\0') {
        return NULL;
    }
    for (uint32_t i = 0U; i < WIFI_SVC_MAX_SAVED; i++) {
        if (s_saved[i].used && svc_str_eq(s_saved[i].ssid, ssid)) {
            return &s_saved[i];
        }
    }
    return NULL;
}

int wifi_svc_has_saved_cred(const char *ssid) {
    uint32_t flags = irq_save();
    const struct wifi_saved_cred *c = svc_find_cred(ssid);
    int res = (c != NULL && c->has_pass) ? 1 : 0;
    irq_restore(flags);
    return res;
}

uint32_t wifi_svc_get_saved(char out_ssids[][33], uint8_t *out_has_pass, uint32_t max_entries) {
    if (max_entries == 0U) {
        return 0U;
    }
    uint32_t flags = irq_save();
    uint32_t copied = 0U;
    for (uint32_t i = 0U; i < WIFI_SVC_MAX_SAVED && copied < max_entries; i++) {
        if (!s_saved[i].used) {
            continue;
        }
        if (out_ssids != NULL) {
            size_t len = svc_strnlen(s_saved[i].ssid, ATH6KL_IEEE80211_MAX_SSID_LEN);
            svc_copy_str(out_ssids[copied], s_saved[i].ssid, len);
        }
        if (out_has_pass != NULL) {
            out_has_pass[copied] = s_saved[i].has_pass;
        }
        copied++;
    }
    irq_restore(flags);
    return copied;
}

int wifi_svc_forget_cred(const char *ssid) {
    if (ssid == NULL || ssid[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    uint32_t flags = irq_save();
    int found = 0;
    for (uint32_t i = 0U; i < WIFI_SVC_MAX_SAVED; i++) {
        if (s_saved[i].used && svc_str_eq(s_saved[i].ssid, ssid)) {
            s_saved[i].used = 0U;
            s_saved[i].has_pass = 0U;
            s_saved[i].ssid[0] = '\0';
            volatile uint8_t *vp = (volatile uint8_t *)s_saved[i].pass;
            for (size_t k = 0U; k < sizeof(s_saved[i].pass); k++) {
                vp[k] = 0U;
            }
            found = 1;
            break;
        }
    }
    irq_restore(flags);
    return found ? WIFI_SVC_OK : WIFI_SVC_ERR;
}

static int svc_net_poll_step(void) {
    net_tick(uptime_ms());
    return wifi_poll(32U);
}

static void svc_pm_update(int force_active) {
    struct wifi_state st;
    wifi_get_state(&st);
    if (st.link_state != WIFI_STATE_CONNECTED) {
        return;
    }
    uint32_t now = uptime_ms();
    if (st.data_rx_frames != s_last_data_rx || st.data_tx_frames != s_last_data_tx) {
        s_last_data_rx = st.data_rx_frames;
        s_last_data_tx = st.data_tx_frames;
        s_last_net_act_ms = now;
    }
    uint8_t want = WMI_POWER_MODE_REC_POWER;
    if (s_pm_policy == WIFI_PM_PERF) {
        want = WMI_POWER_MODE_MAX_PERF;
    } else if (s_pm_policy == WIFI_PM_LOW) {
        want = WMI_POWER_MODE_REC_POWER;
    } else if (force_active || s_active_depth > 0U) {
        s_last_net_act_ms = now;
        want = WMI_POWER_MODE_MAX_PERF;
    } else if (!pm_is_sleeping() &&
               (uint32_t)(now - s_last_net_act_ms) < WIFI_SVC_MAX_PERF_HOLD_MS) {
        want = WMI_POWER_MODE_MAX_PERF;
    }
    (void)wifi_set_power_mode(want);
}

static void svc_net_active_begin(void) {
    if (s_active_depth == 0U) {
        time_dvfs_hold(1);
        s_paused_deep_idle = (uint8_t)(time_is_deep_idle() ? 1U : 0U);
        if (s_paused_deep_idle) {
            time_set_deep_idle(0);
        }
    }
    s_active_depth++;

    struct wifi_state st;
    wifi_get_state(&st);
    uint8_t prev_pm = st.power_mode;
    svc_pm_update(1);
    if (st.link_state == WIFI_STATE_CONNECTED &&
        s_pm_policy != WIFI_PM_LOW &&
        prev_pm != WMI_POWER_MODE_MAX_PERF) {
        /* Give AR6005G target FW a brief window to exit beacon sleep before TX. */
        platform_udelay(2000U);
    }
}

static void svc_net_active_end(void) {
    if (s_active_depth == 0U) {
        return;
    }
    s_active_depth--;
    if (s_active_depth == 0U) {
        s_last_net_act_ms = uptime_ms();
        if (s_paused_deep_idle) {
            s_paused_deep_idle = 0U;
            if (pm_is_sleeping()) {
                time_set_deep_idle(1);
            }
        }
        time_dvfs_hold(0);
        svc_pm_update(0);
    }
}

static void svc_net_wait_step(uint32_t *fast_polls) {
    if (fast_polls != NULL && *fast_polls > 0U) {
        (*fast_polls)--;
        platform_udelay(250U);
        thread_yield();
    } else {
        thread_sleep_ms(4U);
    }
    (void)svc_net_poll_step();
}

static const char *svc_sec_str(uint8_t sec) {
    if ((sec & (WIFI_SEC_WPA2 | WIFI_SEC_WPA3)) == (WIFI_SEC_WPA2 | WIFI_SEC_WPA3)) {
        return "WPA2/3";
    }
    if ((sec & WIFI_SEC_WPA3) != 0U) {
        return "WPA3";
    }
    if ((sec & WIFI_SEC_WPA2) != 0U) {
        return "WPA2";
    }
    if ((sec & WIFI_SEC_WPA) != 0U) {
        return "WPA";
    }
    if ((sec & WIFI_SEC_PRIVACY) != 0U) {
        return "WEP";
    }
    return "OPEN";
}

static void svc_print_bss_list(void) {
    static struct wifi_bss list[WIFI_MAX_BSS];
    uint32_t n = wifi_get_bss_list(list, WIFI_MAX_BSS);
    for (uint32_t i = 0U; i < n; i++) {
        const char *ssid = (list[i].ssid[0] != '\0') ? list[i].ssid : "<hidden>";
        klogf("[WIFI]  #%u %uMHz %ddBm %s %x:%x:%x:%x:%x:%x %s\n",
              (unsigned)i, (unsigned)list[i].freq_mhz,
              (int)list[i].rssi_dbm,
              svc_sec_str(list[i].sec_flags),
              (unsigned)list[i].bssid[0], (unsigned)list[i].bssid[1],
              (unsigned)list[i].bssid[2], (unsigned)list[i].bssid[3],
              (unsigned)list[i].bssid[4], (unsigned)list[i].bssid[5],
              ssid);
    }
}

static void svc_do_dhcp(uint32_t timeout_ms) {
    struct wifi_state wst;
    wifi_get_state(&wst);
    if (wst.link_state != WIFI_STATE_CONNECTED) {
        klogf("[NET] dhcp err: wifi not connected\n");
        return;
    }
    svc_net_active_begin();
    uint32_t start = uptime_ms();
    int rc = net_dhcp_start(start);
    if (rc != NET_OK) {
        svc_net_active_end();
        klogf("[NET] dhcp start rc=%d\n", rc);
        return;
    }
    struct net_state nst;
    uint32_t fast = WIFI_SVC_FAST_POLL_ITERS;
    while ((uint32_t)(uptime_ms() - start) < timeout_ms) {
        svc_net_wait_step(&fast);
        net_get_state(&nst);
        if (nst.dhcp_state == NET_DHCP_BOUND || nst.dhcp_state == NET_DHCP_FAILED) {
            break;
        }
    }
    net_get_state(&nst);
    if (nst.dhcp_state == NET_DHCP_BOUND) {
        /* Warm the gateway MAC immediately after DHCP BOUND so the very first
         * ping/DNS/TCP packet never stalls on a 500 ms ARP miss/retry. */
        if (nst.gw != 0U && !net_arp_has(nst.gw) && net_arp_prefetch(nst.gw) == NET_OK) {
            uint32_t arp_t0 = uptime_ms();
            uint32_t arp_fast = WIFI_SVC_FAST_POLL_ITERS;
            while (!net_arp_has(nst.gw) && (uint32_t)(uptime_ms() - arp_t0) < 250U) {
                svc_net_wait_step(&arp_fast);
            }
        }
        svc_net_active_end();
        char sip[16], smask[16], sgw[16], sdns[16];
        net_fmt_ip4(nst.ip, sip, sizeof(sip));
        net_fmt_ip4(nst.mask, smask, sizeof(smask));
        net_fmt_ip4(nst.gw, sgw, sizeof(sgw));
        net_fmt_ip4(nst.dns, sdns, sizeof(sdns));
        klogf("[NET] dhcp bound ip=%s mask=%s gw=%s dns=%s lease=%us\n",
              sip, smask, sgw, sdns, (unsigned)nst.lease_s);
    } else {
        svc_net_active_end();
        wifi_get_state(&wst);
        klogf("[NET] dhcp state=%u timeout drx=%u dtx=%u eth=%x cred=%u/%u err=%x/%u last=%x\n",
              (unsigned)nst.dhcp_state,
              (unsigned)wst.data_rx_frames,
              (unsigned)wst.data_tx_frames,
              (unsigned)wst.last_rx_ethertype,
              (unsigned)wst.htc_credits,
              (unsigned)wst.htc_credit_sz,
              (unsigned)wst.last_wmi_err_cmd,
              (unsigned)wst.last_wmi_err_code,
              (unsigned)wst.last_rx_wmi_id);
    }
}

static int svc_resolve_host(const char *host, int prefer_ip6,
                            struct net_ip_addr *out_addr, uint32_t timeout_ms) {
    struct net_ip_addr lit;
    if (net_parse_addr(host, &lit) == NET_OK) {
        if ((prefer_ip6 == 0 && lit.is_ip6) || (prefer_ip6 == 1 && !lit.is_ip6)) {
            return NET_ERR_INVAL;
        }
        *out_addr = lit;
        return NET_OK;
    }
    svc_net_active_begin();
    uint32_t start = uptime_ms();
    int rc = net_dns_start_family(host, prefer_ip6, start);
    if (rc != NET_OK) {
        svc_net_active_end();
        return rc;
    }
    uint32_t fast = WIFI_SVC_FAST_POLL_ITERS;
    while ((uint32_t)(uptime_ms() - start) < timeout_ms) {
        int pr = net_dns_poll_addr(out_addr);
        if (pr == 1) {
            svc_net_active_end();
            return NET_OK;
        }
        if (pr < 0) {
            svc_net_active_end();
            return NET_ERR_IO;
        }
        svc_net_wait_step(&fast);
    }
    svc_net_active_end();
    return NET_ERR_TIMEOUT;
}

static void svc_do_dns(const char *host, int prefer_ip6) {
    struct net_ip_addr addr;
    int rc = svc_resolve_host(host, prefer_ip6, &addr, 4000U);
    if (rc == NET_OK) {
        char saddr[NET_IP6_STR_MAX];
        net_fmt_addr(&addr, saddr, sizeof(saddr));
        klogf("[NET] dns%s %s -> %s\n", addr.is_ip6 ? "6" : "", host, saddr);
    } else {
        klogf("[NET] dns%s %s failed rc=%d\n", (prefer_ip6 == 1) ? "6" : "", host, rc);
    }
}

static void svc_do_ping(const char *host, uint32_t count, int prefer_ip6) {
    svc_net_active_begin();
    struct net_ip_addr dst;
    int rc = svc_resolve_host(host, prefer_ip6, &dst, 4000U);
    if (rc != NET_OK) {
        svc_net_active_end();
        klogf("[NET] ping%s %s resolve failed rc=%d\n", (prefer_ip6 == 1) ? "6" : "", host, rc);
        return;
    }
    char sip[NET_IP6_STR_MAX];
    net_fmt_addr(&dst, sip, sizeof(sip));
    if (count == 0U) {
        count = 4U;
    } else if (count > 10U) {
        count = 10U;
    }

    uint32_t ok_cnt = 0U;
    uint32_t rtt_sum = 0U;
    for (uint32_t seq = 1U; seq <= count; seq++) {
        uint32_t start = uptime_ms();
        rc = dst.is_ip6
                 ? net_ping6_start(dst.u.ip6, (uint16_t)seq, start)
                 : net_ping_start(dst.u.ip4, (uint16_t)seq, start);
        if (rc != NET_OK) {
            klogf("[NET] ping%s %s seq=%u err=%d\n", dst.is_ip6 ? "6" : "", sip, (unsigned)seq, rc);
            break;
        }
        int got = 0;
        uint32_t rtt = 0U;
        uint8_t ttl = 0U;
        uint32_t fast = WIFI_SVC_FAST_POLL_ITERS;
        while ((uint32_t)(uptime_ms() - start) < 2000U) {
            svc_net_wait_step(&fast);
            int pr = net_ping_poll(&rtt, &ttl);
            if (pr == 1) {
                got = 1;
                break;
            }
            if (pr < 0) {
                break;
            }
        }
        if (got) {
            ok_cnt++;
            rtt_sum += rtt;
            klogf("[NET] ping%s %s seq=%u %s=%u time=%ums\n",
                  dst.is_ip6 ? "6" : "", sip, (unsigned)seq,
                  dst.is_ip6 ? "hlim" : "ttl", (unsigned)ttl, (unsigned)rtt);
        } else {
            klogf("[NET] ping%s %s seq=%u timeout\n", dst.is_ip6 ? "6" : "", sip, (unsigned)seq);
        }
        if (seq < count) {
            thread_sleep_ms(200U);
        }
    }
    svc_net_active_end();
    uint32_t avg = (ok_cnt > 0U) ? (rtt_sum / ok_cnt) : 0U;
    klogf("[NET] ping%s done %s %u/%u avg=%ums\n",
          dst.is_ip6 ? "6" : "", sip, (unsigned)ok_cnt, (unsigned)count, (unsigned)avg);
}

static size_t append_str(char *dst, size_t cap, size_t pos, const char *s) {
    while (*s != '\0' && pos + 1U < cap) {
        dst[pos++] = *s++;
    }
    dst[pos] = '\0';
    return pos;
}

static void svc_do_http(const char *host, const char *path) {
    svc_net_active_begin();
    struct net_ip_addr dst;
    int rc = svc_resolve_host(host, 2, &dst, 4000U);
    if (rc != NET_OK) {
        svc_net_active_end();
        klogf("[NET] http %s resolve failed rc=%d\n", host, rc);
        return;
    }
    char sip[NET_IP6_STR_MAX];
    net_fmt_addr(&dst, sip, sizeof(sip));

    uint32_t start = uptime_ms();
    rc = net_tcp_connect_addr(&dst, 80U, start);
    if (rc != NET_OK) {
        svc_net_active_end();
        klogf("[NET] http connect rc=%d\n", rc);
        return;
    }
    uint32_t fast = WIFI_SVC_FAST_POLL_ITERS;
    while ((uint32_t)(uptime_ms() - start) < 5000U) {
        if (net_tcp_is_established() || net_tcp_is_closed()) {
            break;
        }
        svc_net_wait_step(&fast);
    }
    if (!net_tcp_is_established()) {
        klogf("[NET] http connect failed (%s%s%s:80)\n",
              dst.is_ip6 ? "[" : "", sip, dst.is_ip6 ? "]" : "");
        net_tcp_close(uptime_ms());
        svc_net_active_end();
        return;
    }

    static char req[512];
    size_t pos = 0U;
    uint8_t dummy6[16];
    int host_is_ip6_lit = (net_parse_ip6(host, dummy6) == NET_OK);
    req[0] = '\0';
    pos = append_str(req, sizeof(req), pos, "GET ");
    pos = append_str(req, sizeof(req), pos, (path != NULL && path[0] != '\0') ? path : "/");
    pos = append_str(req, sizeof(req), pos, " HTTP/1.0\r\nHost: ");
    if (host_is_ip6_lit) {
        pos = append_str(req, sizeof(req), pos, "[");
    }
    pos = append_str(req, sizeof(req), pos, host);
    if (host_is_ip6_lit) {
        pos = append_str(req, sizeof(req), pos, "]");
    }
    pos = append_str(req, sizeof(req), pos, "\r\nUser-Agent: CatFishOS\r\nConnection: close\r\n\r\n");
    if (pos + 1U >= sizeof(req)) {
        klogf("[NET] http request too long\n");
        net_tcp_close(uptime_ms());
        svc_net_active_end();
        return;
    }

    rc = net_tcp_send((const uint8_t *)req, (uint16_t)pos, uptime_ms());
    if (rc <= 0) {
        klogf("[NET] http send rc=%d\n", rc);
        net_tcp_close(uptime_ms());
        svc_net_active_end();
        return;
    }

    static char preview[241];
    size_t p_len = 0U;
    uint32_t total = 0U;
    uint32_t rx_start = uptime_ms();
    uint8_t chunk[256];
    fast = WIFI_SVC_FAST_POLL_ITERS;
    while ((uint32_t)(uptime_ms() - rx_start) < 6000U) {
        svc_net_wait_step(&fast);
        uint16_t got = net_tcp_recv(chunk, (uint16_t)sizeof(chunk));
        if (got > 0U) {
            total += got;
            rx_start = uptime_ms();
            fast = WIFI_SVC_FAST_POLL_ITERS;
            for (uint16_t i = 0U; i < got && p_len + 1U < sizeof(preview); i++) {
                uint8_t c = chunk[i];
                if (c == '\r') {
                    continue;
                }
                preview[p_len++] = (c == '\n' || (c >= 0x20U && c <= 0x7EU)) ? (char)c : '.';
            }
        } else if (net_tcp_peer_closed() || net_tcp_is_closed()) {
            break;
        }
    }
    preview[p_len] = '\0';
    net_tcp_close(uptime_ms());
    svc_net_active_end();
    klogf("[NET] http %s%s (%s) bytes=%u\n",
          host, (path != NULL && path[0] != '\0') ? path : "/", sip, (unsigned)total);
    if (p_len > 0U) {
        /* Log first line cleanly */
        char line[96];
        size_t li = 0U;
        while (li < p_len && li + 1U < sizeof(line) && preview[li] != '\n') {
            line[li] = preview[li];
            li++;
        }
        line[li] = '\0';
        klogf("[NET] http hdr: %s\n", line);
    }
}

static void svc_do_boot(uint32_t mode) {
    struct wifi_boot_diag d;
    int rc = wifi_ar6k_boot_fw(mode, &d);
    net_init();
    uint16_t wr = 0U, rd = 0U, st16 = 0U, ic = 0U;
    (void)wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &wr);
    (void)wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &rd);
    (void)wifi_ar6k_reg_read(AR6K_SPI_REG_STATUS, &st16);
    (void)wifi_ar6k_reg_read(AR6K_SPI_REG_INTR_CAUSE, &ic);
    struct wifi_state st;
    wifi_get_state(&st);
    klogf("[WIFI] boot m=%u rc=%d stage=%u detail=%x ver=%x type=%u state=%u cred=%u eid=%u wr=%x rd=%x st=%x ic=%x\n",
          (unsigned)mode, rc, (unsigned)d.stage, (unsigned)d.detail, (unsigned)d.ver, (unsigned)d.type,
          (unsigned)st.link_state, (unsigned)st.htc_credits, (unsigned)st.wmi_ctrl_eid,
          (unsigned)wr, (unsigned)rd, (unsigned)st16, (unsigned)ic);
    klogf("[WIFI] chk bd=%x be=%x cal=%x/%x app=%x pat=%x opt=%x/%x/%x/%x fail=%x\n",
          (unsigned)d.bd_addr, (unsigned)d.be_addr,
          (unsigned)d.cal_word0, (unsigned)d.cal_ext,
          (unsigned)d.app_word0, (unsigned)d.pat_word0,
          (unsigned)d.hi_opt0, (unsigned)d.opt_s4, (unsigned)d.opt_s5, (unsigned)d.hi_opt,
          (unsigned)d.hi_fail);
    klogf("[WIFI] reg4k 40c4=%x 180c0=%x 4028=%x 4000=%x pll=%x i0=%x i4=%x i8=%x c450=%x ha=%x he=%x fb=%u\n",
          (unsigned)d.r40c4, (unsigned)d.r180c0,
          (unsigned)d.r4028, (unsigned)d.r4000,
          (unsigned)d.r1c284,
          (unsigned)d.int0400, (unsigned)d.int0404, (unsigned)d.int0408,
          (unsigned)d.c450, (unsigned)d.hi_app, (unsigned)d.hi_end, (unsigned)d.bmi_rx_fb);
    if (rc == WIFI_OK) {
        klogf("[WIFI] ready blk=%x clk=%u mac=%x:%x:%x:%x:%x:%x\n",
              (unsigned)d.hi_blk_sz, (unsigned)d.hi_refclk,
              (unsigned)st.mac_addr[0], (unsigned)st.mac_addr[1],
              (unsigned)st.mac_addr[2], (unsigned)st.mac_addr[3],
              (unsigned)st.mac_addr[4], (unsigned)st.mac_addr[5]);
    } else {
        klogf("[WIFI] boot failed rc=%d stage=%u detail=%x\n",
              rc, (unsigned)d.stage, (unsigned)d.detail);
    }
    s_prev_link_state = st.link_state;
}

static void svc_do_scan(const struct wifi_svc_cmd *cmd) {
    const char *target = cmd->has_ssid ? cmd->ssid : NULL;
    svc_net_active_begin();
    int rc = wifi_scan_ssid(WMI_LONG_SCAN, target);
    if (rc != WIFI_OK) {
        svc_net_active_end();
        klogf("[WIFI] scan rc=%d\n", rc);
        return;
    }
    struct wifi_state st;
    wifi_get_state(&st);
    uint32_t start = uptime_ms();
    int last_prc = 0;
    while ((uint32_t)(uptime_ms() - start) < 6000U) {
        thread_sleep_ms(4U);
        int prc = svc_net_poll_step();
        if (prc < 0) {
            last_prc = prc;
        }
        wifi_get_state(&st);
        if (st.scanning == 0U && st.link_state != WIFI_STATE_SCANNING) {
            break;
        }
    }
    svc_net_active_end();
    klogf("[WIFI] scan done state=%u bss=%u rx=%u last=%x prc=%d\n",
          (unsigned)st.link_state, (unsigned)st.bss_count,
          (unsigned)st.rx_events, (unsigned)st.last_rx_wmi_id, last_prc);
    svc_print_bss_list();
    s_prev_link_state = st.link_state;
}

static void svc_do_connect(const struct wifi_svc_cmd *cmd) {
    net_reset();
    svc_net_active_begin();
    char pass_copy[65];
    const char *pass = NULL;
    if (cmd->has_pass) {
        size_t plen = svc_strnlen(cmd->pass, sizeof(pass_copy) - 1U);
        svc_copy_str(pass_copy, cmd->pass, plen);
        pass = pass_copy;
    } else {
        uint32_t flags = irq_save();
        const struct wifi_saved_cred *saved = svc_find_cred(cmd->ssid);
        if (saved != NULL && saved->has_pass) {
            size_t plen = svc_strnlen(saved->pass, sizeof(pass_copy) - 1U);
            svc_copy_str(pass_copy, saved->pass, plen);
            pass = pass_copy;
        }
        irq_restore(flags);
    }
    int rc = (pass != NULL)
                 ? wifi_connect_wpa2_psk_passphrase(cmd->ssid, pass, 0U)
                 : wifi_connect_open(cmd->ssid, 0U);
    if (rc != WIFI_OK) {
        volatile uint8_t *vp = (volatile uint8_t *)pass_copy;
        for (size_t k = 0U; k < sizeof(pass_copy); k++) {
            vp[k] = 0U;
        }
        svc_net_active_end();
        klogf("[WIFI] connect rc=%d\n", rc);
        return;
    }
    struct wifi_state st;
    wifi_get_state(&st);
    uint32_t start = uptime_ms();
    int last_prc = 0;
    while ((uint32_t)(uptime_ms() - start) < 12000U) {
        thread_sleep_ms(4U);
        int prc = svc_net_poll_step();
        if (prc < 0) {
            last_prc = prc;
        }
        wifi_get_state(&st);
        if (st.link_state == WIFI_STATE_CONNECTED ||
            st.link_state != WIFI_STATE_CONNECTING) {
            break;
        }
    }
    svc_net_active_end();
    klogf("[WIFI] connect state=%u assoc=%u eapol=%u rx=%u tx=%u ptk=%u gtk=%u freq=%u bssid=%x:%x:%x:%x:%x:%x disconn=%u err=%x/%u last=%x prc=%d\n",
          (unsigned)st.link_state, (unsigned)st.assoc_ok, (unsigned)st.eapol_state,
          (unsigned)st.eapol_rx_count, (unsigned)st.eapol_tx_count,
          (unsigned)st.key_ptk_ok, (unsigned)st.key_gtk_ok,
          (unsigned)st.conn_freq_mhz,
          (unsigned)st.conn_bssid[0], (unsigned)st.conn_bssid[1],
          (unsigned)st.conn_bssid[2], (unsigned)st.conn_bssid[3],
          (unsigned)st.conn_bssid[4], (unsigned)st.conn_bssid[5],
          (unsigned)st.last_disconn_reason,
          (unsigned)st.last_wmi_err_cmd, (unsigned)st.last_wmi_err_code,
          (unsigned)st.last_rx_wmi_id, last_prc);
    s_prev_link_state = st.link_state;
    if (st.link_state == WIFI_STATE_CONNECTED) {
        net_link_up();
        svc_save_cred(cmd->ssid, pass, (pass != NULL) ? 1U : 0U);
        svc_do_dhcp(6000U);
    }
    volatile uint8_t *vp = (volatile uint8_t *)pass_copy;
    for (size_t k = 0U; k < sizeof(pass_copy); k++) {
        vp[k] = 0U;
    }
}

static void svc_do_disconnect(void) {
    net_reset();
    int rc = wifi_disconnect();
    if (rc == WIFI_OK) {
        thread_sleep_ms(50U);
        (void)svc_net_poll_step();
    }
    struct wifi_state st;
    wifi_get_state(&st);
    klogf("[WIFI] disconnect rc=%d state=%u disconn=%u\n",
          rc, (unsigned)st.link_state, (unsigned)st.last_disconn_reason);
    s_prev_link_state = st.link_state;
}

static void svc_do_off(void) {
    net_reset();
    int rc = wifi_power_off();
    klogf("[WIFI] off rc=%d\n", rc);
    s_prev_link_state = WIFI_STATE_OFF;
}

static void wifi_svc_thread(void *arg) {
    (void)arg;
    for (;;) {
        struct wifi_state st;
        wifi_get_state(&st);
        uint32_t wait_ms = 60000U;
        if (st.link_state >= WIFI_STATE_HTC_READY) {
            if (st.scanning != 0U ||
                st.link_state == WIFI_STATE_SCANNING ||
                st.link_state == WIFI_STATE_CONNECTING) {
                wait_ms = 4U;
            } else if (pm_is_sleeping()) {
                wait_ms = 100U;
            } else if (st.power_mode == WMI_POWER_MODE_REC_POWER) {
                wait_ms = 32U;
            } else {
                wait_ms = 16U;
            }
        }

        struct ipc_msg msg;
        int rc = ipc_recv(s_port, &msg, wait_ms);
        if (rc == IPC_ERR_TIMEOUT) {
            uint32_t tflags = irq_save();
            int skip = (s_busy || s_hw_locked);
            if (!skip) {
                s_busy = 1;
            }
            irq_restore(tflags);
            if (skip) {
                continue;
            }
            wifi_get_state(&st);
            if (st.link_state >= WIFI_STATE_HTC_READY) {
                (void)svc_net_poll_step();
                svc_pm_update(0);
                struct wifi_state after;
                wifi_get_state(&after);
                if (after.link_state != s_prev_link_state) {
                    klogf("[WIFI] event state=%u->%u disconn=%u err=%x/%u\n",
                          (unsigned)s_prev_link_state, (unsigned)after.link_state,
                          (unsigned)after.last_disconn_reason,
                          (unsigned)after.last_wmi_err_cmd,
                          (unsigned)after.last_wmi_err_code);
                    if (s_prev_link_state == WIFI_STATE_CONNECTED &&
                        after.link_state != WIFI_STATE_CONNECTED) {
                        net_reset();
                    }
                    s_prev_link_state = after.link_state;
                }
            }
            tflags = irq_save();
            s_busy = 0;
            irq_restore(tflags);
            continue;
        }
        if (rc != IPC_OK) {
            thread_sleep_ms(20U);
            continue;
        }

        struct wifi_svc_cmd local;
        uint32_t flags = irq_save();
        local = s_cmd;
        irq_restore(flags);

        switch (local.op) {
            case WIFI_SVC_OP_BOOT:
                svc_do_boot(local.mode);
                break;
            case WIFI_SVC_OP_SCAN:
                svc_do_scan(&local);
                break;
            case WIFI_SVC_OP_CONNECT:
                svc_do_connect(&local);
                break;
            case WIFI_SVC_OP_DISCONNECT:
                svc_do_disconnect();
                break;
            case WIFI_SVC_OP_OFF:
                svc_do_off();
                break;
            case WIFI_SVC_OP_DHCP:
                svc_do_dhcp(8000U);
                break;
            case WIFI_SVC_OP_PING:
                svc_do_ping(local.host, local.count, 2);
                break;
            case WIFI_SVC_OP_PING6:
                svc_do_ping(local.host, local.count, 1);
                break;
            case WIFI_SVC_OP_DNS:
                svc_do_dns(local.host, 2);
                break;
            case WIFI_SVC_OP_DNS6:
                svc_do_dns(local.host, 1);
                break;
            case WIFI_SVC_OP_HTTP:
                svc_do_http(local.host, local.path);
                break;
            case WIFI_SVC_OP_PM_SYNC:
                svc_pm_update(0);
                break;
            default:
                break;
        }

        flags = irq_save();
        s_busy = 0;
        irq_restore(flags);
    }
}

static int svc_enqueue(const struct wifi_svc_cmd *cmd) {
    if (!s_running || s_port == IPC_PORT_NONE) {
        return WIFI_SVC_ERR;
    }
    uint32_t flags = irq_save();
    if (s_busy || s_hw_locked) {
        irq_restore(flags);
        return WIFI_SVC_BUSY;
    }
    s_cmd = *cmd;
    s_busy = 1;
    irq_restore(flags);

    struct ipc_msg msg = {
        .type = IPC_MSG_USER_BASE + cmd->op,
        .src  = IPC_PORT_SHELL,
        .dst  = s_port,
        .arg  = { cmd->mode, 0U, 0U, 0U }
    };
    if (ipc_send(s_port, &msg) != IPC_OK) {
        flags = irq_save();
        s_busy = 0;
        irq_restore(flags);
        return WIFI_SVC_ERR;
    }
    return WIFI_SVC_OK;
}

static void svc_cmd_zero(struct wifi_svc_cmd *cmd, uint32_t op) {
    cmd->op = op;
    cmd->mode = 0U;
    cmd->count = 0U;
    cmd->has_ssid = 0U;
    cmd->has_pass = 0U;
    cmd->ssid[0] = '\0';
    cmd->pass[0] = '\0';
    cmd->host[0] = '\0';
    cmd->path[0] = '\0';
}

int wifi_svc_init(void) {
    if (s_running) {
        return WIFI_SVC_OK;
    }
    if (ipc_port_alloc("wifi", &s_port) != IPC_OK) {
        s_port = IPC_PORT_NONE;
        return WIFI_SVC_ERR;
    }
    s_busy = 0;
    s_hw_locked = 0U;
    s_prev_link_state = WIFI_STATE_OFF;
    if (thread_create("wifi", wifi_svc_thread, NULL, THREAD_PRIO_LOW,
                      8192U, &s_tid) != 0) {
        (void)ipc_port_free(s_port);
        s_port = IPC_PORT_NONE;
        return WIFI_SVC_ERR;
    }
    s_running = 1;
    return WIFI_SVC_OK;
}

int wifi_svc_is_running(void) {
    return s_running;
}

int wifi_svc_is_busy(void) {
    return (s_busy || s_hw_locked) ? 1 : 0;
}

int wifi_svc_hw_try_lock(int require_off) {
    uint32_t flags = irq_save();
    if (!s_running) {
        irq_restore(flags);
        return WIFI_SVC_OK;
    }
    if (s_busy || s_hw_locked) {
        irq_restore(flags);
        return WIFI_SVC_BUSY;
    }
    if (require_off) {
        struct wifi_state st;
        wifi_get_state(&st);
        if (st.link_state != WIFI_STATE_OFF) {
            irq_restore(flags);
            return WIFI_SVC_ERR;
        }
    }
    s_hw_locked = 1U;
    irq_restore(flags);
    return WIFI_SVC_OK;
}

void wifi_svc_hw_unlock(void) {
    uint32_t flags = irq_save();
    s_hw_locked = 0U;
    irq_restore(flags);
}

int wifi_svc_boot(uint32_t mode) {
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_BOOT);
    cmd.mode = mode;
    return svc_enqueue(&cmd);
}

int wifi_svc_scan(const char *ssid) {
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_SCAN);
    if (ssid != NULL && ssid[0] != '\0') {
        size_t slen = svc_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
        if (slen > ATH6KL_IEEE80211_MAX_SSID_LEN) {
            return WIFI_SVC_ERR;
        }
        svc_copy_str(cmd.ssid, ssid, slen);
        cmd.has_ssid = 1U;
    }
    return svc_enqueue(&cmd);
}

int wifi_svc_connect(const char *ssid, const char *passphrase) {
    if (ssid == NULL || ssid[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    size_t slen = svc_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    if (slen == 0U || slen > ATH6KL_IEEE80211_MAX_SSID_LEN) {
        return WIFI_SVC_ERR;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_CONNECT);
    cmd.has_ssid = 1U;
    svc_copy_str(cmd.ssid, ssid, slen);
    if (passphrase != NULL) {
        size_t plen = svc_strnlen(passphrase, ATH6KL_MAX_PASSPHRASE_LEN + 1U);
        if (plen < 8U || plen > ATH6KL_MAX_PASSPHRASE_LEN) {
            return WIFI_SVC_ERR;
        }
        svc_copy_str(cmd.pass, passphrase, plen);
        cmd.has_pass = 1U;
    }
    return svc_enqueue(&cmd);
}

int wifi_svc_disconnect(void) {
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_DISCONNECT);
    return svc_enqueue(&cmd);
}

int wifi_svc_off(void) {
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_OFF);
    return svc_enqueue(&cmd);
}

int wifi_svc_dhcp(void) {
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_DHCP);
    return svc_enqueue(&cmd);
}

int wifi_svc_ping(const char *host, uint32_t count) {
    if (host == NULL || host[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    size_t hlen = svc_strnlen(host, WIFI_SVC_HOST_MAX);
    if (hlen == 0U || hlen >= WIFI_SVC_HOST_MAX) {
        return WIFI_SVC_ERR;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_PING);
    svc_copy_str(cmd.host, host, hlen);
    cmd.count = (count == 0U) ? 4U : ((count > 10U) ? 10U : count);
    return svc_enqueue(&cmd);
}

int wifi_svc_ping6(const char *host, uint32_t count) {
    if (host == NULL || host[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    size_t hlen = svc_strnlen(host, WIFI_SVC_HOST_MAX);
    if (hlen == 0U || hlen >= WIFI_SVC_HOST_MAX) {
        return WIFI_SVC_ERR;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_PING6);
    svc_copy_str(cmd.host, host, hlen);
    cmd.count = (count == 0U) ? 4U : ((count > 10U) ? 10U : count);
    return svc_enqueue(&cmd);
}

int wifi_svc_dns(const char *host) {
    if (host == NULL || host[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    size_t hlen = svc_strnlen(host, WIFI_SVC_HOST_MAX);
    if (hlen == 0U || hlen >= WIFI_SVC_HOST_MAX) {
        return WIFI_SVC_ERR;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_DNS);
    svc_copy_str(cmd.host, host, hlen);
    return svc_enqueue(&cmd);
}

int wifi_svc_dns6(const char *host) {
    if (host == NULL || host[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    size_t hlen = svc_strnlen(host, WIFI_SVC_HOST_MAX);
    if (hlen == 0U || hlen >= WIFI_SVC_HOST_MAX) {
        return WIFI_SVC_ERR;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_DNS6);
    svc_copy_str(cmd.host, host, hlen);
    return svc_enqueue(&cmd);
}

int wifi_svc_http(const char *host, const char *path) {
    if (host == NULL || host[0] == '\0') {
        return WIFI_SVC_ERR;
    }
    size_t hlen = svc_strnlen(host, WIFI_SVC_HOST_MAX);
    if (hlen == 0U || hlen >= WIFI_SVC_HOST_MAX) {
        return WIFI_SVC_ERR;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_HTTP);
    svc_copy_str(cmd.host, host, hlen);
    if (path != NULL && path[0] != '\0') {
        size_t plen = svc_strnlen(path, WIFI_SVC_PATH_MAX);
        if (plen >= WIFI_SVC_PATH_MAX) {
            return WIFI_SVC_ERR;
        }
        svc_copy_str(cmd.path, path, plen);
    } else {
        svc_copy_str(cmd.path, "/", 1U);
    }
    return svc_enqueue(&cmd);
}

int wifi_svc_set_pm_policy(uint32_t policy) {
    if (policy > WIFI_PM_PERF) {
        return WIFI_SVC_ERR;
    }
    uint32_t flags = irq_save();
    s_pm_policy = policy;
    irq_restore(flags);
    if (!s_running || s_busy) {
        return WIFI_SVC_OK;
    }
    struct wifi_svc_cmd cmd;
    svc_cmd_zero(&cmd, WIFI_SVC_OP_PM_SYNC);
    cmd.mode = policy;
    return svc_enqueue(&cmd);
}

uint32_t wifi_svc_get_pm_policy(void) {
    return s_pm_policy;
}

