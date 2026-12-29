/*
 * test_kernel_edge.c - Host ASan/UBSan regression tests for CatFishOS kernel invariants:
 *   - Saturating time_ms_to_ticks() overflow prevention (0xFFFFFFFD..0xFFFFFFFF)
 *   - Non-blocking circular klog ring when USB is disconnected
 *   - ipc_timer_add() and ipc_recv() max-timeout safety
 *   - Atomic ipc_step_or_wfi() idle hook / dispatchable check
 */
#include "ipc.h"
#include "log.h"
#include "mm.h"
#include "thread.h"
#include "time.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_ticks;
static int      g_usb_cfg;
static int      g_usb_tx_start_rc = -1;
static int      g_usb_tx_done;
static uint32_t g_usb_tx_starts;
static uint32_t g_usb_tx_aborts;
static uint32_t g_usb_rx_pkts;
static int      g_fb_ready = 1;
static uint32_t g_fb_bytes;
static uint32_t g_audio_alarms;

static void on_test_audio_evt(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg != NULL && msg->type == IPC_MSG_TIMER_ALARM && msg->arg[1] == 0x4155U) {
        g_audio_alarms++;
    }
}

uint32_t time_ticks(void) { return g_ticks; }
uint32_t uptime_ms(void) { return g_ticks * TIME_TICK_MS; }

int  usb_is_configured(void) { return g_usb_cfg; }
void usb_poll_ep0(void) {}
int  dwc2_irq_is_enabled(void) { return 1; }
int  dwc2_irq_recover_if_needed(void) { return 0; }
int  dwc2_poll_rx(void) { return 0; }
uint32_t dwc2_rx_available(void) { return 0U; }
uint32_t dwc2_rx_packets(void) { return g_usb_rx_pkts; }
void dwc2_irq_service_complete(void) {}
uint32_t dwc2_tx_reset_gen(void) { return 0U; }
int  dwc2_bulk_in_start(const void *buf, uint32_t len) {
    (void)buf; (void)len;
    g_usb_tx_starts++;
    return g_usb_tx_start_rc;
}
int  dwc2_bulk_in_done(void) {
    if (!g_usb_tx_done) {
        g_ticks++;
    }
    return g_usb_tx_done;
}
void dwc2_bulk_in_abort(void) { g_usb_tx_aborts++; }

int  fbcon_is_ready(void) { return g_fb_ready; }
void fbcon_putc(char c) { (void)c; g_fb_bytes++; }
int  fbcon_flush(void) { return 0; }

void sched_preempt_disable(void) {}
void sched_preempt_enable(void) {}
int  sched_is_running(void) { return 0; }
int  sched_has_runnable_other(void) { return 0; }
void sched_wake_ipc_port(uint16_t port) { (void)port; }
void sched_wake_thread(thread_id_t id) { (void)id; }
void sched_commit_block_ipc_locked(uint16_t port, uint32_t wait_ticks, uint32_t saved_flags) {
    (void)port; (void)wait_ticks; (void)saved_flags;
}
static uint32_t g_cur_tid = THREAD_MAIN_ID;
thread_id_t thread_current_id(void) { return g_cur_tid; }
void thread_sleep_ms(uint32_t ms) { (void)ms; }
uint32_t thread_reap(void) { return 0U; }
static const struct cred g_root_cred = { CRED_UID_ROOT, CRED_GID_ROOT, CAP_ALL };
const struct cred *thread_current_cred(void) { return &g_root_cred; }

int main(void) {
    /* 1. time_ms_to_ticks() must never overflow to 1 tick on large values */
    assert(time_ms_to_ticks(0U) == 0U);
    assert(time_ms_to_ticks(1U) == 1U);
    assert(time_ms_to_ticks(4U) == 1U);
    assert(time_ms_to_ticks(5U) == 2U);
    assert(time_ms_to_ticks(0xFFFFFFFCU) == 0x3FFFFFFFU);
    assert(time_ms_to_ticks(0xFFFFFFFDU) == 0x40000000U);
    assert(time_ms_to_ticks(0xFFFFFFFFU) == 0x40000000U);

    /* 2. ipc_timer_add with UINT32_MAX must not fire after 1 tick */
    ipc_init();
    ipc_port_t p = IPC_PORT_NONE;
    assert(ipc_port_alloc("edge", &p) == IPC_OK);
    uint32_t tid = 0U;
    g_ticks = 100U;
    assert(ipc_timer_add(p, 0xFFFFFFFFU, 0, 0xCAFEU, &tid) == IPC_OK);
    g_ticks = 101U;
    ipc_on_tick_from_isr(g_ticks);
    assert(ipc_pump() == 0U);
    struct ipc_msg rx;
    assert(ipc_try_recv(p, &rx) == IPC_ERR_EMPTY);
    assert(ipc_timer_cancel(tid) == IPC_OK);
    assert(ipc_port_free(p) == IPC_OK);

    /* 2b. IPC_PORT_AUDIO must be pre-registered by ipc_init() so audio timer/IRQ IPC runs */
    g_audio_alarms = 0U;
    assert(ipc_port_bind(IPC_PORT_AUDIO, on_test_audio_evt, NULL) == IPC_OK);
    uint32_t aud_tid = 0U;
    assert(ipc_timer_add(IPC_PORT_AUDIO, TIME_TICK_MS, 1, 0x4155U, &aud_tid) == IPC_OK);
    g_ticks++;
    ipc_on_tick_from_isr(g_ticks);
    assert(ipc_pump() >= 1U);
    assert(g_audio_alarms == 1U);
    assert(ipc_timer_cancel(aud_tid) == IPC_OK);

    /* 2c. Freeing a port must cancel all timers targeting that port */
    ipc_port_t tp = IPC_PORT_NONE;
    assert(ipc_port_alloc("tmr_free", &tp) == IPC_OK);
    uint32_t orphan_id = 0U;
    assert(ipc_timer_add(tp, TIME_TICK_MS, 1, 0xDEADU, &orphan_id) == IPC_OK);
    assert(ipc_port_free(tp) == IPC_OK);
    assert(ipc_timer_cancel(orphan_id) == IPC_ERR_ARG); /* already cancelled */
    ipc_port_t tp2 = IPC_PORT_NONE;
    assert(ipc_port_alloc("tmr_reused", &tp2) == IPC_OK);
    assert(tp2 == tp);
    g_ticks += 5U;
    ipc_on_tick_from_isr(g_ticks);
    assert(ipc_pump() == 0U);
    assert(ipc_try_recv(tp2, &rx) == IPC_ERR_EMPTY);
    assert(ipc_port_free(tp2) == IPC_OK);

    /* 2d. Thread cleanup must also cancel timers owned by freed ports */
    g_cur_tid = 7U;
    ipc_port_t wp = IPC_PORT_NONE;
    assert(ipc_port_alloc("wkr_port", &wp) == IPC_OK);
    uint32_t wkr_tmr = 0U;
    assert(ipc_timer_add(wp, TIME_TICK_MS, 1, 0xBEEFU, &wkr_tmr) == IPC_OK);
    ipc_ports_cleanup_tid(7U);
    g_cur_tid = THREAD_MAIN_ID;
    assert(ipc_timer_cancel(wkr_tmr) == IPC_ERR_ARG); /* already cancelled */
    g_ticks += 5U;
    ipc_on_tick_from_isr(g_ticks);
    assert(ipc_pump() == 0U);

    /* 3. klog circular overwrite must stay alive without USB (>32 KiB logged) */
    log_init();
    g_usb_cfg = 0;
    g_fb_bytes = 0U;
    for (uint32_t i = 0U; i < 600U; i++) {
        klogf("line=%u payload_0123456789abcdef_0123456789abcdef_0123456789abcdef\n",
              (unsigned)i);
        if ((i & 7U) == 0U) {
            log_flush_poll();
        }
    }
    log_flush_poll();
    uint32_t seq = log_write_seq();
    assert(seq > 32768U);
    assert(g_fb_bytes > 16384U);

    char tail[256];
    uint32_t got = log_copy_tail(tail, sizeof(tail));
    assert(got > 0U && strstr(tail, "line=599 ") != NULL);

    /* 4. Configured USB with NO host reader must abort cleanly without self-feeding ring */
    log_init();
    g_fb_ready = 0;
    g_usb_cfg = 1;
    g_usb_tx_start_rc = 0;
    g_usb_tx_done = 0;
    g_usb_tx_starts = 0U;
    g_usb_tx_aborts = 0U;
    g_usb_rx_pkts = 0U;
    klogf("boot-line-without-reader\n");
    uint32_t seq_before = log_write_seq();
    log_flush_sync(200U); /* hits LOG_SYNC_TIMEOUT_MS (150 ms) -> aborts & stalls cleanly */
    assert(g_usb_tx_starts == 1U && g_usb_tx_aborts == 1U);
    assert(log_write_seq() == seq_before); /* no self-feeding klogf */
    assert(log_has_pending() == 0);
    /* Subsequent logs do not re-arm or block while stalled */
    klogf("second-line-while-stalled\n");
    log_flush_sync(1000U);
    assert(g_usb_tx_starts == 1U && log_has_pending() == 0);
    /* Host activity (EP2 OUT packet) triggers probe & clears stall when EP1 IN completes */
    g_usb_rx_pkts = 1U;
    g_usb_tx_done = 1;
    klogf("host-attached-line\n");
    log_flush_poll(); /* starts probe DMA */
    assert(g_usb_tx_starts == 2U);
    log_flush_poll(); /* completes DMA, clears stall */
    assert(log_has_pending() == 0);
    g_fb_ready = 1;

    printf("[PASS] test_kernel_edge (seq=%u, fb_bytes=%u, max_ticks=%u)\n",
           (unsigned)seq, (unsigned)g_fb_bytes,
           (unsigned)time_ms_to_ticks(0xFFFFFFFFU));
    return 0;
}
