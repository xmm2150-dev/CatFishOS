/*
 * ui_host.c - Privileged SVC32 host and capability-checked syscall backend
 * for the unprivileged USR32 CM13 UI server.
 */
#include "ui_host.h"
#include "ui_abi.h"

#if CATFISHOS_CONFIG_AUDIO
#include "audio.h"
#endif
#include "build_info.h"
#include "cred.h"
#include "dwc2.h"
#if CATFISHOS_CONFIG_FMR
#include "fmr.h"
#endif
#include "icu.h"
#include "ipc.h"
#include "kpd.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "mmu.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#include "syscall.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
#include "net.h"
#include "wifi.h"
#include "wifi_svc.h"
#endif

#include <stddef.h>

#define UI_UID          500U
#define UI_GID          500U
#define UI_CAPS         (CAP_DEVICE_LCD | CAP_IPC_INPUT | CAP_LOG_WRITE)
#define UI_DEFAULT_BL   70U

/* Keep UI ABI key codes locked to driver enums (single source of truth). */
_Static_assert(UI_KEY_HOME   == (uint32_t)KPD_KEY_HOME,   "UI_KEY_HOME mismatch");
_Static_assert(UI_KEY_POWER  == (uint32_t)KPD_KEY_POWER,  "UI_KEY_POWER mismatch");
_Static_assert(UI_KEY_VOL_UP == (uint32_t)KPD_KEY_VOL_UP, "UI_KEY_VOL_UP mismatch");
_Static_assert(UI_KEY_VOL_DN == (uint32_t)KPD_KEY_VOL_DN, "UI_KEY_VOL_DN mismatch");
_Static_assert(UI_TKEY_LEFT  == (uint32_t)TSP_KEY_LEFT,   "UI_TKEY_LEFT mismatch");
_Static_assert(UI_TKEY_RIGHT == (uint32_t)TSP_KEY_RIGHT,  "UI_TKEY_RIGHT mismatch");

/* Entry point placed in .user.text inside src/ui/ui_main.c. */
extern void ui_cm_entry(void *arg);

static thread_id_t s_ui_tid = THREAD_INVALID_ID;
static ipc_port_t  s_ui_port = IPC_PORT_NONE;
static uint8_t     s_ui_active;
static uint8_t     s_ui_bl_pct = UI_DEFAULT_BL;
static uint32_t    s_ui_theme;

static void str_copy_n(char *dst, const char *src, uint32_t cap) {
    if (dst == NULL || cap == 0U) {
        return;
    }
    uint32_t i = 0U;
    if (src != NULL) {
        while (i + 1U < cap && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void send_ui_msg(uint32_t type, uint32_t a0) {
    ipc_port_t port = s_ui_port;
    thread_id_t tid = s_ui_tid;
    if (port == IPC_PORT_NONE || tid == THREAD_INVALID_ID) {
        return;
    }
    if (!ipc_port_is_owner(port, tid)) {
        s_ui_port = IPC_PORT_NONE;
        return;
    }
    struct ipc_msg m;
    mm_zero(&m, sizeof(m));
    m.type = type;
    m.src = IPC_PORT_KERNEL;
    m.dst = port;
    m.arg[0] = a0;
    (void)ipc_send(port, &m);
}

static int spawn_ui_task(void) {
#ifdef CATFISHOS_HOST_TEST
    s_ui_active = 1U;
    return 0;
#else
    uint16_t *fb = lcd_framebuffer();
    if (fb == NULL) {
        return -1;
    }
    mmu_ui_reset_rw();
    thread_id_t tid = THREAD_INVALID_ID;
    int rc = thread_create_ui_user("ui_cm", ui_cm_entry, NULL,
                                   THREAD_PRIO_NORMAL, UI_UID, UI_GID, UI_CAPS,
                                   fb, LCD_FB_ALLOC_BYTES, &tid);
    if (rc != 0) {
        klog_err("[UI] thread_create_ui_user failed\n");
        return -1;
    }
    thread_detach(tid);
    s_ui_tid = tid;
    s_ui_active = 1U;
    klog_info("[UI] USR32 CM13 UI started tid=%u fb=%x\n",
              (unsigned)tid, (unsigned)(uintptr_t)fb);
    return 0;
#endif
}

int ui_host_init(void) {
#ifndef CATFISHOS_HOST_TEST
    if (lcd_framebuffer() == NULL) {
        return -1;
    }
    if (mmu_ui_snapshot_data() != 0) {
        klog_err("[UI] mmu_ui_snapshot_data failed\n");
        return -1;
    }
    (void)lcd_set_backlight(s_ui_bl_pct);
#endif
    return spawn_ui_task();
}

int ui_host_restart(void) {
    s_ui_active = 0U;
    s_ui_port = IPC_PORT_NONE;
#ifndef CATFISHOS_HOST_TEST
    if (s_ui_tid != THREAD_INVALID_ID) {
        int krc = thread_kill(s_ui_tid);
        (void)thread_reap();
        if (krc != 0 && thread_is_alive(s_ui_tid)) {
            klog_err("[UI] restart aborted: tid=%u still active\n", (unsigned)s_ui_tid);
            return -1;
        }
        s_ui_tid = THREAD_INVALID_ID;
    }
#endif
    return spawn_ui_task();
}

void ui_host_set_enabled(int on) {
    s_ui_active = on ? 1U : 0U;
    send_ui_msg(IPC_MSG_UI_ENABLE, on ? 1U : 0U);
}

int ui_host_is_active(void) {
    return (s_ui_active != 0U) ? 1 : 0;
}

void ui_host_set_theme(uint32_t theme) {
    s_ui_theme = theme ? 1U : 0U;
    send_ui_msg(IPC_MSG_UI_THEME, s_ui_theme);
}

uint32_t ui_host_get_theme(void) {
    return s_ui_theme;
}

void ui_host_on_user_fault(uint32_t tid) {
    if (tid != THREAD_INVALID_ID && tid == s_ui_tid) {
        s_ui_port = IPC_PORT_NONE;
        s_ui_active = 0U;
    }
}

void ui_host_handle_input(const struct ipc_msg *msg) {
    ipc_port_t port = s_ui_port;
    thread_id_t tid = s_ui_tid;
    if (msg == NULL || port == IPC_PORT_NONE || tid == THREAD_INVALID_ID) {
        return;
    }
    if (!ipc_port_is_owner(port, tid)) {
        s_ui_port = IPC_PORT_NONE;
        return;
    }
    struct ipc_msg fwd = *msg;
    fwd.dst = port;
    (void)ipc_send(port, &fwd);
}

void ui_host_on_pm_dim(uint8_t *out_bl_pct) {
    send_ui_msg(IPC_MSG_UI_PM_DIM, 0U);
    if (out_bl_pct != NULL) {
        *out_bl_pct = PM_DIM_BACKLIGHT_PCT;
    }
}

void ui_host_on_pm_undim(uint8_t *out_bl_pct) {
    send_ui_msg(IPC_MSG_UI_PM_UNDIM, 0U);
    if (out_bl_pct != NULL) {
        *out_bl_pct = s_ui_bl_pct;
    }
}

void ui_host_on_pm_sleep(void) {
    send_ui_msg(IPC_MSG_UI_PM_SLEEP, 0U);
}

void ui_host_on_pm_wake(uint8_t *out_bl_pct) {
    send_ui_msg(IPC_MSG_UI_PM_WAKE, 0U);
    if (out_bl_pct != NULL) {
        *out_bl_pct = s_ui_bl_pct;
    }
}

static int check_lcd_cap(void) {
    if (s_ui_tid == THREAD_INVALID_ID || thread_current_id() != s_ui_tid) {
        return SYSCALL_EPERM;
    }
    return cred_has(thread_current_cred(), CAP_DEVICE_LCD) ? 0 : SYSCALL_EPERM;
}

int ui_host_sys_get_fb(uint32_t out_ptr) {
    if (check_lcd_cap() != 0) {
        return SYSCALL_EPERM;
    }
    uint16_t *fb = lcd_framebuffer();
    if (fb == NULL) {
        return SYSCALL_EINVAL;
    }
    struct ui_abi_fb_info info;
    info.addr = (uint32_t)(uintptr_t)fb;
    info.width = (uint16_t)LCD_WIDTH;
    info.height = (uint16_t)LCD_HEIGHT;
    info.stride_px = (uint16_t)LCD_WIDTH;
    info.bpp = 16U;
    return copy_to_user((void *)(uintptr_t)out_ptr, &info, sizeof(info));
}

int ui_host_sys_present(uint32_t y0, uint32_t y1) {
    if (check_lcd_cap() != 0) {
        return SYSCALL_EPERM;
    }
    if (s_ui_active == 0U || pm_is_sleeping()) {
        return SYSCALL_OK;
    }
    if (y0 >= LCD_HEIGHT) {
        return SYSCALL_EINVAL;
    }
    if (y1 >= LCD_HEIGHT) {
        y1 = LCD_HEIGHT - 1U;
    }
    if (y1 < y0) {
        return SYSCALL_EINVAL;
    }
    lcd_mark_dirty((uint16_t)y0, (uint16_t)(y1 + 1U));
    return (lcd_present() == LCD_OK) ? SYSCALL_OK : -5;
}

int ui_host_sys_set_bl(uint32_t pct) {
    if (check_lcd_cap() != 0) {
        return SYSCALL_EPERM;
    }
    if (pct > 100U) {
        pct = 100U;
    }
    s_ui_bl_pct = (uint8_t)pct;
    return lcd_set_backlight((uint8_t)pct);
}

static int ctl_get_stats(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_stats)) {
        return SYSCALL_EINVAL;
    }
    static struct ui_abi_stats st;
    mm_zero(&st, sizeof(st));
    struct tsp_state tst;
    struct ipc_stats ist;
    struct pmu_state pst;
    struct pm_stats pmst;
    static struct thread_info th[THREAD_MAX];
    tsp_get_state(&tst);
    ipc_get_stats(&ist);
    pmu_get_state(&pst);
    pm_get_stats(&pmst);
    uint32_t nth = thread_list(th, THREAD_MAX);
    uint32_t sw = 0U;
    for (uint32_t i = 0U; i < nth; i++) {
        sw += th[i].switches;
    }
    int dma_on = 0;
    lcd_get_dma_stats(&st.lcd_dma_irqs, &st.lcd_dma_wfis, &dma_on);
    st.uptime_ms = uptime_ms();
    st.mm_used_bytes = (uint32_t)mm_used_bytes();
    st.mm_free_bytes = (uint32_t)mm_free_bytes();
    st.mm_total_bytes = (uint32_t)mm_total_bytes();
    st.mm_allocs = mm_alloc_count();
    st.dma_used_bytes = (uint32_t)mm_dma_used_bytes();
    st.dma_total_bytes = (uint32_t)mm_dma_total_bytes();
    st.ipc_sent = ist.sent;
    st.ipc_dropped = ist.dropped;
    st.wfi_idle = ist.wfi_sleeps;
    st.irq_total = icu_total_irqs();
    st.ctx_switches = sw;
    st.tsp_irq_hits = tst.irq_hits;
    st.kpd_irq_hits = kpd_irq_count();
    st.auto_dim_ms = pmst.auto_dim_ms;
    st.auto_sleep_ms = pmst.auto_sleep_ms;
    st.sleep_count = pmst.sleep_count;
    st.total_sleep_ms = pmst.total_sleep_ms;
    st.cpu_mhz = (uint16_t)((time_cpu_khz() + 500U) / 1000U);
    st.cpu_load_pct = time_cpu_load_pct();
    st.battery_ok = pmu_battery_present() ? 1U : 0U;
    st.battery_mv = pst.vbat_mv;
    st.battery_pct = pst.battery_pct;
    st.battery_valid = pst.vbat_valid;
    st.charging = pst.charging;
    st.charge_full = pst.charge_full;
    st.charger_type = pst.charger_type;
    st.chg_user_off = pst.user_disabled;
    st.pmu_present = pst.present;
    st.tsp_x = (int16_t)tst.x;
    st.tsp_y = (int16_t)tst.y;
    st.tsp_present = tst.present ? 1U : 0U;
    st.usb_cfg = usb_is_configured() ? 1U : 0U;
    st.dvfs_sched = (time_get_dvfs_mode() != CPU_DVFS_OFF) ? 1U : 0U;
    st.deep_idle = pmst.deep_idle;
    st.lcd_dma_on = dma_on ? 1U : 0U;
    st.backlight_pct = s_ui_bl_pct;
    return copy_to_user((void *)(uintptr_t)buf_ptr, &st, sizeof(st));
}

static int ctl_get_rtc(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_rtc)) {
        return SYSCALL_EINVAL;
    }
    struct ui_abi_rtc r;
    rtc_get_datetime(&r.year, &r.month, &r.day, &r.wday, &r.hh, &r.mm, &r.ss);
    return copy_to_user((void *)(uintptr_t)buf_ptr, &r, sizeof(r));
}

static int ctl_set_rtc(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_rtc)) {
        return SYSCALL_EINVAL;
    }
    struct ui_abi_rtc r;
    int rc = copy_from_user(&r, (const void *)(uintptr_t)buf_ptr, sizeof(r));
    if (rc != SYSCALL_OK) {
        return rc;
    }
    return rtc_set_datetime(r.year, r.month, r.day, r.hh, r.mm, r.ss);
}

static int ctl_get_bat_hist(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_bat_hist)) {
        return SYSCALL_EINVAL;
    }
    static struct pm_bat_sample raw[UI_ABI_BAT_HIST_MAX];
    struct pm_bat_hist_meta meta;
    mm_zero(&meta, sizeof(meta));
    uint32_t n = pm_get_battery_history(raw, UI_ABI_BAT_HIST_MAX, &meta);
    struct ui_abi_bat_hist out;
    mm_zero(&out, sizeof(out));
    out.count = (uint16_t)n;
    out.charging_now = meta.charging_now;
    for (uint32_t i = 0U; i < n; i++) {
        out.pct[i] = raw[i].pct;
        out.flags[i] = raw[i].flags;
    }
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

static int ctl_get_build_info(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_build_info)) {
        return SYSCALL_EINVAL;
    }
    const struct catfish_build_info *bi = catfish_get_build_info();
    struct ui_abi_build_info out;
    mm_zero(&out, sizeof(out));
    str_copy_n(out.device, CATFISHOS_DEVICE_NAME, sizeof(out.device));
    str_copy_n(out.model, CATFISHOS_DEVICE_MODEL, sizeof(out.model));
    str_copy_n(out.build_type, bi->build_type, sizeof(out.build_type));
    str_copy_n(out.timestamp, bi->build_datetime, sizeof(out.timestamp));
    str_copy_n(out.compiler, bi->compiler, sizeof(out.compiler));
    str_copy_n(out.opt, bi->opt_flags, sizeof(out.opt));
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

static int ctl_get_threads(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_threads)) {
        return SYSCALL_EINVAL;
    }
    static struct thread_info th[UI_ABI_MAX_THREADS];
    uint32_t n = thread_list(th, UI_ABI_MAX_THREADS);
    static struct ui_abi_threads out;
    mm_zero(&out, sizeof(out));
    out.count = n;
    for (uint32_t i = 0U; i < n; i++) {
        out.rows[i].id = th[i].id;
        out.rows[i].switches = th[i].switches;
        out.rows[i].stack_size = th[i].stack_size;
        out.rows[i].state = th[i].state;
        out.rows[i].prio = th[i].prio;
        out.rows[i].is_user = th[i].is_user;
        str_copy_n(out.rows[i].name, th[i].name, sizeof(out.rows[i].name));
    }
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

static int ctl_get_klog(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_klog)) {
        return SYSCALL_EINVAL;
    }
    static struct ui_abi_klog out;
    out.seq = log_write_seq();
    out.len = log_copy_tail(out.text, sizeof(out.text));
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

static int ctl_wifi_get(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_wifi_state)) {
        return SYSCALL_EINVAL;
    }
    static struct ui_abi_wifi_state out;
    mm_zero(&out, sizeof(out));
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
    struct wifi_state wst;
    struct net_state nst;
    wifi_get_state(&wst);
    net_get_state(&nst);
    out.enabled = (wst.link_state != WIFI_STATE_OFF) ? 1U : 0U;
    out.link_state = wst.link_state;
    out.busy = wifi_svc_is_busy() ? 1U : 0U;
    str_copy_n(out.conn_ssid, wst.conn_ssid, sizeof(out.conn_ssid));
    out.ip_addr[0] = (uint8_t)((nst.ip >> 24) & 0xFFU);
    out.ip_addr[1] = (uint8_t)((nst.ip >> 16) & 0xFFU);
    out.ip_addr[2] = (uint8_t)((nst.ip >> 8) & 0xFFU);
    out.ip_addr[3] = (uint8_t)(nst.ip & 0xFFU);
    static struct wifi_bss raw[UI_ABI_MAX_WIFI];
    uint32_t n = wifi_get_bss_list(raw, UI_ABI_MAX_WIFI);
    out.bss_count = (uint8_t)n;
    for (uint32_t i = 0U; i < n; i++) {
        out.aps[i].valid = raw[i].valid;
        out.aps[i].rssi_dbm = raw[i].rssi_dbm;
        out.aps[i].sec_flags = raw[i].sec_flags;
        str_copy_n(out.aps[i].ssid, raw[i].ssid, sizeof(out.aps[i].ssid));
    }
#endif
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

static int ctl_fmr_get(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_fmr_state)) {
        return SYSCALL_EINVAL;
    }
    struct ui_abi_fmr_state out;
    mm_zero(&out, sizeof(out));
#if CATFISHOS_CONFIG_FMR
    struct fmr_state fst;
    fmr_get_state(&fst);
    out.available = 1U;
    out.hw_present = fst.hw_present;
    out.powered = fst.powered;
    out.muted = fst.muted;
    out.speaker = fst.speaker;
    out.volume = fst.volume;
    out.rssi = fst.rssi;
    out.freq_10khz = fst.freq_10khz;
#endif
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

static int ctl_audio_get(uint32_t buf_ptr, uint32_t len) {
    if (len < sizeof(struct ui_abi_audio_state)) {
        return SYSCALL_EINVAL;
    }
    struct ui_abi_audio_state out;
    mm_zero(&out, sizeof(out));
#if CATFISHOS_CONFIG_AUDIO
    struct audio_state ast;
    audio_get_state(&ast);
    out.available = 1U;
    out.dsp_booted = ast.dsp_booted;
    out.volume = ast.volume;
    out.muted = ast.muted;
    out.route = ast.route;
    out.pcm_tx_active = ast.pcm_tx_active;
    out.pcm_rx_active = ast.pcm_rx_active;
    out.mic_peak_q15 = ast.mic_peak_q15;
    out.mic_rms_q15 = ast.mic_rms_q15;
#endif
    return copy_to_user((void *)(uintptr_t)buf_ptr, &out, sizeof(out));
}

int ui_host_sys_ctl(uint32_t cmd, uint32_t buf_ptr, uint32_t len) {
    if (check_lcd_cap() != 0) {
        return SYSCALL_EPERM;
    }
    switch (cmd) {
    case UI_CTL_SET_INPUT_PORT: {
        ipc_port_t port = (ipc_port_t)buf_ptr;
        if (port >= IPC_MAX_PORTS || !ipc_port_is_owner(port, thread_current_id())) {
            return SYSCALL_EPERM;
        }
        s_ui_port = port;
        return SYSCALL_OK;
    }
    case UI_CTL_GET_STATS:      return ctl_get_stats(buf_ptr, len);
    case UI_CTL_GET_RTC:        return ctl_get_rtc(buf_ptr, len);
    case UI_CTL_SET_RTC:        return ctl_set_rtc(buf_ptr, len);
    case UI_CTL_GET_BAT_HIST:   return ctl_get_bat_hist(buf_ptr, len);
    case UI_CTL_GET_BUILD_INFO: return ctl_get_build_info(buf_ptr, len);
    case UI_CTL_GET_THREADS:    return ctl_get_threads(buf_ptr, len);
    case UI_CTL_GET_KLOG:       return ctl_get_klog(buf_ptr, len);
    case UI_CTL_SET_DVFS:
        time_set_dvfs_mode(buf_ptr ? CPU_DVFS_SCHED : CPU_DVFS_OFF);
        return SYSCALL_OK;
    case UI_CTL_SET_AUTO_TIMEOUT: {
        if (len < sizeof(struct ui_abi_auto_timeout)) {
            return SYSCALL_EINVAL;
        }
        struct ui_abi_auto_timeout t;
        int rc = copy_from_user(&t, (const void *)(uintptr_t)buf_ptr, sizeof(t));
        if (rc != SYSCALL_OK) {
            return rc;
        }
        pm_set_auto_dim_ms(t.dim_ms);
        pm_set_auto_sleep_ms(t.sleep_ms);
        return SYSCALL_OK;
    }
    case UI_CTL_PM_SLEEP:
        pm_enter_sleep();
        return SYSCALL_OK;
    case UI_CTL_SET_CHG_ENABLE:
        return pmu_set_user_charge(buf_ptr ? 1 : 0);
    case UI_CTL_WIFI_GET_STATE: return ctl_wifi_get(buf_ptr, len);
    case UI_CTL_WIFI_SET_POWER:
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
        return buf_ptr ? wifi_svc_boot(0U) : wifi_svc_off();
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_WIFI_SCAN:
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
        return wifi_svc_scan(NULL);
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_WIFI_CONNECT: {
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
        if (len < sizeof(struct ui_abi_wifi_connect)) {
            return SYSCALL_EINVAL;
        }
        struct ui_abi_wifi_connect c;
        int rc = copy_from_user(&c, (const void *)(uintptr_t)buf_ptr, sizeof(c));
        if (rc != SYSCALL_OK) {
            return rc;
        }
        c.ssid[32] = '\0';
        c.pass[64] = '\0';
        return wifi_svc_connect(c.ssid, c.pass);
#else
        return SYSCALL_ENOSYS;
#endif
    }
    case UI_CTL_WIFI_DISCONNECT:
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
        return wifi_svc_disconnect();
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_FMR_GET_STATE:  return ctl_fmr_get(buf_ptr, len);
    case UI_CTL_FMR_SET_POWER:
#if CATFISHOS_CONFIG_FMR
        return fmr_set_power(buf_ptr ? 1 : 0);
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_FMR_SET_FREQ:
#if CATFISHOS_CONFIG_FMR
        return fmr_set_freq(buf_ptr);
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_FMR_SET_VOL:
#if CATFISHOS_CONFIG_FMR
        return fmr_set_volume((uint8_t)((buf_ptr > 100U) ? 100U : buf_ptr));
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_FMR_SEEK:
#if CATFISHOS_CONFIG_FMR
        return fmr_seek((buf_ptr != 0U) ? 1 : -1);
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_FMR_SET_MUTE:
#if CATFISHOS_CONFIG_FMR
        return fmr_set_mute(buf_ptr ? 1 : 0);
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_AUDIO_GET_STATE: return ctl_audio_get(buf_ptr, len);
    case UI_CTL_AUDIO_SET_VOL:
#if CATFISHOS_CONFIG_AUDIO
        return audio_set_volume((uint8_t)((buf_ptr > 100U) ? 100U : buf_ptr));
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_AUDIO_SET_MUTE:
#if CATFISHOS_CONFIG_AUDIO
        return audio_set_mute(buf_ptr ? 1 : 0);
#else
        return SYSCALL_ENOSYS;
#endif
    case UI_CTL_AUDIO_CHIME:
#if CATFISHOS_CONFIG_AUDIO
        return audio_play_chime((enum audio_chime_id)(buf_ptr % 3U));
#else
        return SYSCALL_ENOSYS;
#endif
    default:
        return SYSCALL_ENOSYS;
    }
}
