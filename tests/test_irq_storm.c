/*
 * test_irq_storm.c - Host ASan/UBSan tests for DWC2 suspend/IRQ storm guard,
 * I2C stuck-SDA 9-clock recovery, and TSP EINT9 level-IRQ storm backoff.
 */
#include "dwc2.h"
#include "i2c.h"
#include "ipc.h"
#include "mm.h"
#include "mmio.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---------- Kernel / Thread Host Stubs ---------- */

static uint32_t g_ticks;

void klogf(const char *fmt, ...) { (void)fmt; }
uint32_t time_ticks(void) { return g_ticks; }
uint32_t uptime_ms(void) { return g_ticks * TIME_TICK_MS; }

thread_id_t thread_current_id(void) { return THREAD_MAIN_ID; }
static const struct cred g_root_cred = { CRED_UID_ROOT, CRED_GID_ROOT, CAP_ALL };
const struct cred *thread_current_cred(void) { return &g_root_cred; }
int sched_is_running(void) { return 0; }
void sched_wake_ipc_port(uint16_t port) { (void)port; }
void sched_wake_thread(thread_id_t id) { (void)id; }
void sched_commit_block_ipc_locked(uint16_t port, uint32_t wait_ticks, uint32_t saved_flags) {
    (void)port; (void)wait_ticks; (void)saved_flags;
}
uint32_t thread_reap(void) { return 0U; }
int sched_has_runnable_other(void) { return 0; }
void thread_sleep_ms(uint32_t ms) { (void)ms; }

/* ---------- DWC2 Mock Registers ---------- */

static uint32_t g_d_gahbcfg;
static uint32_t g_d_gusbcfg;
static uint32_t g_d_grstctl = (1U << 31);
static uint32_t g_d_gintsts;
static uint32_t g_d_gintmsk;
static uint32_t g_d_gotgint;
static uint32_t g_d_dcfg;
static uint32_t g_d_dctl;
static uint32_t g_d_dsts;
static uint32_t g_d_diepmsk;
static uint32_t g_d_doepmsk;
static uint32_t g_d_daintmsk;
static uint32_t g_d_diepctl[4];
static uint32_t g_d_diepint[4];
static uint32_t g_d_doepctl[4];
static uint32_t g_d_doepint[4];
static uint32_t g_d_doeptsiz[4];
static int      g_d_force_stuck_susp;

static void dwc2_recalc_gint(void) {
    g_d_gintsts &= ~((1U << 18) | (1U << 19));
    if ((g_d_diepint[0] & g_d_diepmsk) != 0U || (g_d_diepint[1] & g_d_diepmsk) != 0U) {
        g_d_gintsts |= (1U << 18);
    }
    if ((g_d_doepint[0] & g_d_doepmsk) != 0U || (g_d_doepint[2] & g_d_doepmsk) != 0U) {
        g_d_gintsts |= (1U << 19);
    }
    if (g_d_force_stuck_susp) {
        g_d_gintsts |= (1U << 11);
    }
}

static uint32_t host_test_dwc2_rd32(uint32_t addr) {
    dwc2_recalc_gint();
    if (addr == DWC2_BASE + 0x040U) return 0x4F54270AU; /* GSNPSID */
    if (addr == DWC2_BASE + 0x004U) return g_d_gotgint;
    if (addr == DWC2_BASE + 0x008U) return g_d_gahbcfg;
    if (addr == DWC2_BASE + 0x00CU) return g_d_gusbcfg;
    if (addr == DWC2_BASE + 0x010U) return g_d_grstctl;
    if (addr == DWC2_BASE + 0x014U) return g_d_gintsts;
    if (addr == DWC2_BASE + 0x018U) return g_d_gintmsk;
    if (addr == DWC2_BASE + 0x800U) return g_d_dcfg;
    if (addr == DWC2_BASE + 0x804U) return g_d_dctl;
    if (addr == DWC2_BASE + 0x808U) return g_d_dsts;
    if (addr == DWC2_BASE + 0x810U) return g_d_diepmsk;
    if (addr == DWC2_BASE + 0x814U) return g_d_doepmsk;
    if (addr == DWC2_BASE + 0x81CU) return g_d_daintmsk;
    if (addr >= DWC2_BASE + 0x900U && addr < DWC2_BASE + 0x980U) {
        uint32_t ep = (addr - (DWC2_BASE + 0x900U)) / 0x20U;
        uint32_t off = (addr - (DWC2_BASE + 0x900U)) % 0x20U;
        if (ep < 4U && off == 0x00U) return g_d_diepctl[ep];
        if (ep < 4U && off == 0x08U) return g_d_diepint[ep];
    }
    if (addr >= DWC2_BASE + 0xB00U && addr < DWC2_BASE + 0xB80U) {
        uint32_t ep = (addr - (DWC2_BASE + 0xB00U)) / 0x20U;
        uint32_t off = (addr - (DWC2_BASE + 0xB00U)) % 0x20U;
        if (ep < 4U && off == 0x00U) return g_d_doepctl[ep];
        if (ep < 4U && off == 0x08U) return g_d_doepint[ep];
        if (ep < 4U && off == 0x10U) return g_d_doeptsiz[ep];
    }
    return 0U;
}

static void host_test_dwc2_wr32(uint32_t addr, uint32_t val) {
    if (addr == DWC2_BASE + 0x004U) { g_d_gotgint &= ~val; return; }
    if (addr == DWC2_BASE + 0x008U) { g_d_gahbcfg = val; return; }
    if (addr == DWC2_BASE + 0x00CU) { g_d_gusbcfg = val; return; }
    if (addr == DWC2_BASE + 0x010U) {
        g_d_grstctl = (val & ~(1U | (1U << 1) | (1U << 4) | (1U << 5))) | (1U << 31);
        return;
    }
    if (addr == DWC2_BASE + 0x014U) {
        g_d_gintsts &= ~(val & ~((1U << 18) | (1U << 19)));
        dwc2_recalc_gint();
        return;
    }
    if (addr == DWC2_BASE + 0x018U) { g_d_gintmsk = val; return; }
    if (addr == DWC2_BASE + 0x800U) { g_d_dcfg = val; return; }
    if (addr == DWC2_BASE + 0x804U) { g_d_dctl = val; return; }
    if (addr == DWC2_BASE + 0x810U) { g_d_diepmsk = val; return; }
    if (addr == DWC2_BASE + 0x814U) { g_d_doepmsk = val; return; }
    if (addr == DWC2_BASE + 0x81CU) { g_d_daintmsk = val; return; }
    if (addr >= DWC2_BASE + 0x900U && addr < DWC2_BASE + 0x980U) {
        uint32_t ep = (addr - (DWC2_BASE + 0x900U)) / 0x20U;
        uint32_t off = (addr - (DWC2_BASE + 0x900U)) % 0x20U;
        if (ep < 4U && off == 0x00U) {
            if ((val & (1U << 30)) != 0U) {
                g_d_diepctl[ep] = val & ~(1U << 31) & ~(1U << 30);
                g_d_diepint[ep] |= (1U << 1);
            } else {
                g_d_diepctl[ep] = val;
            }
        } else if (ep < 4U && off == 0x08U) {
            g_d_diepint[ep] &= ~val;
        }
        dwc2_recalc_gint();
        return;
    }
    if (addr >= DWC2_BASE + 0xB00U && addr < DWC2_BASE + 0xB80U) {
        uint32_t ep = (addr - (DWC2_BASE + 0xB00U)) / 0x20U;
        uint32_t off = (addr - (DWC2_BASE + 0xB00U)) % 0x20U;
        if (ep < 4U && off == 0x00U) {
            if ((val & (1U << 30)) != 0U) {
                g_d_doepctl[ep] = val & ~(1U << 31) & ~(1U << 30);
                g_d_doepint[ep] |= (1U << 1);
            } else {
                g_d_doepctl[ep] = val;
            }
        } else if (ep < 4U && off == 0x08U) {
            g_d_doepint[ep] &= ~val;
        } else if (ep < 4U && off == 0x10U) {
            g_d_doeptsiz[ep] = val;
        }
        dwc2_recalc_gint();
    }
}

static uint8_t g_tx_dummy[16];
static int     g_d_rearm_tx_next;
static uint32_t g_d_tx_completed;

static void on_usb_test_event(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg != NULL && msg->type == IPC_MSG_IRQ_EVENT) {
        usb_poll_ep0();
        (void)dwc2_poll_rx();
        if (dwc2_bulk_in_done()) {
            g_d_tx_completed++;
            if (g_d_rearm_tx_next) {
                (void)dwc2_bulk_in_start(g_tx_dummy, sizeof(g_tx_dummy));
                g_d_diepint[1] = (1U << 0); /* next chunk ready before service completes */
            }
        }
        dwc2_irq_service_complete();
    }
}

/* ---------- I2C / TSP Mock Registers & Callbacks ---------- */

static uint32_t g_i2c_scl;
static uint32_t g_i2c_sda_reg;
static uint32_t g_i2c_clks_to_release;
static uint32_t g_i2c_tx_clks;
static int      g_i2c_sda_stuck;

static uint32_t host_test_i2c_rd32(uint32_t addr) {
    if (addr == 0xE4800030U) return g_i2c_scl;
    if (addr == 0xE4800034U) {
        if (g_i2c_sda_stuck) return g_i2c_sda_reg & ~0x0200U;
        if (g_i2c_tx_clks >= 9U && g_i2c_sda_reg == 0x1100U) {
            return g_i2c_sda_reg & ~0x0200U; /* slave ACK */
        }
        return g_i2c_sda_reg | 0x0200U;
    }
    return 0x1300U | 0x0200U;
}

static void host_test_i2c_wr32(uint32_t addr, uint32_t val) {
    if (addr == 0xE4800030U) {
        uint32_t prev = g_i2c_scl & 0x0200U;
        g_i2c_scl = val;
        if (prev == 0U && (val & 0x0200U) != 0U) {
            if (g_i2c_sda_stuck) {
                if (g_i2c_clks_to_release > 0U && --g_i2c_clks_to_release == 0U) {
                    g_i2c_sda_stuck = 0;
                    g_i2c_tx_clks = 0U;
                }
            } else {
                g_i2c_tx_clks++;
            }
        }
    } else if (addr == 0xE4800034U) {
        uint32_t prev_sda = g_i2c_sda_reg & 0x0200U;
        g_i2c_sda_reg = val;
        if ((g_i2c_scl & 0x0200U) != 0U && prev_sda != 0U && (val & 0x0200U) == 0U &&
            val != 0x1100U) {
            g_i2c_tx_clks = 0U; /* START */
        } else if ((g_i2c_scl & 0x0200U) != 0U && (val & 0x0200U) != 0U) {
            g_i2c_tx_clks = 0U; /* STOP */
        }
    }
}

static uint32_t g_tsp_eint_mask;
static uint32_t g_tsp_eint_stat;
static uint32_t g_tsp_trig_level;
static uint32_t g_tsp_trig_edge;
static uint32_t g_tsp_trig_deb;
static uint32_t g_tsp_pcl;
static int      g_tsp_pin_stuck_low;
static int      g_tsp_keep_pin_low_on_ack;
static int      g_tsp_fail_io;

static uint32_t host_test_tsp_rd32(uint32_t addr) {
    if (addr == SCU_BASE + 0x2100U) return g_tsp_eint_mask;
    if (addr == SCU_BASE + 0x2104U) return g_tsp_pin_stuck_low ? (g_tsp_eint_stat | (1U << 5)) : g_tsp_eint_stat;
    if (addr == SCU_BASE + 0x500U)  return g_tsp_trig_level;
    if (addr == SCU_BASE + 0x03CU)  return g_tsp_trig_edge;
    if (addr == SCU_BASE + 0x038U)  return g_tsp_trig_deb;
    if (addr == USB_PHY_BASE + 0x20U + 4U * 10U) return g_tsp_pcl;
    return 0U;
}

static void host_test_tsp_wr32(uint32_t addr, uint32_t val) {
    if (addr == SCU_BASE + 0x2100U) { g_tsp_eint_mask = val; return; }
    if (addr == SCU_BASE + 0x210CU) {
        g_tsp_eint_stat &= ~val;
        return;
    }
    if (addr == SCU_BASE + 0x500U)  { g_tsp_trig_level = val; return; }
    if (addr == SCU_BASE + 0x03CU)  { g_tsp_trig_edge = val; return; }
    if (addr == SCU_BASE + 0x038U)  { g_tsp_trig_deb = val; return; }
    if (addr == USB_PHY_BASE + 0x20U + 4U * 10U) { g_tsp_pcl = val; }
}

static uint8_t g_tsp_last_reg;
static int mock_bus_init(void) { return 0; }
static int mock_probe(uint8_t addr7) { return (addr7 == TSP_I2C_ADDR7) ? 0 : -1; }
static int mock_write(uint8_t addr7, const uint8_t *buf, uint32_t len) {
    (void)addr7;
    if (g_tsp_fail_io) return -1;
    if (len >= 1U) {
        g_tsp_last_reg = buf[0];
        if (buf[0] == 0x03U && !g_tsp_keep_pin_low_on_ack) {
            g_tsp_pin_stuck_low = 0;
            g_tsp_eint_stat &= ~(1U << 5);
        }
    }
    return 0;
}
static int mock_read(uint8_t addr7, uint8_t *buf, uint32_t len) {
    (void)addr7;
    if (g_tsp_fail_io) return -1;
    memset(buf, 0, len);
    if (g_tsp_last_reg == 0x13U && len >= 2U) {
        buf[0] = 0x34U;
        buf[1] = 0x12U;
    }
    return 0;
}
static int mock_pmu_wr(uint8_t addr7, const uint8_t *buf, uint32_t len) {
    (void)addr7; (void)buf; (void)len;
    return 0;
}
static int mock_pmu_wrrd(uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
                         uint8_t *rx, uint32_t rx_len) {
    (void)addr7; (void)tx; (void)tx_len;
    memset(rx, 0, rx_len);
    return 0;
}
static void mock_delay_ms(uint32_t ms) { (void)ms; }

static void advance_ms(uint32_t ms) {
    uint32_t steps = (ms + TIME_TICK_MS - 1U) / TIME_TICK_MS;
    for (uint32_t i = 0U; i < steps; i++) {
        g_ticks++;
        ipc_on_tick_from_isr(g_ticks);
        (void)ipc_pump();
    }
}

/* ---------- Test Suites ---------- */

static void test_dwc2_suspend_and_storm_guard(void) {
    ipc_init();
    assert(ipc_port_bind(IPC_PORT_USB, on_usb_test_event, NULL) == IPC_OK);
    dwc2_set_event_port(IPC_PORT_USB);
    assert(usb_log_init() == 0);
    dwc2_irq_enable(1);
    assert((g_d_gahbcfg & 1U) != 0U);

    /* Simulate host disconnect/suspend race: DSTS.SUSPSTS + USBSUSP + pending
     * EP1 IN & EP2 OUT completion flags, with usb_is_configured() called first. */
    g_d_dsts = (1U << 0); /* DSTS_SUSPSTS */
    g_d_gintsts = (1U << 11); /* GINTSTS_USBSUSP */
    g_d_diepint[1] = (1U << 0); /* XFERCOMPL */
    g_d_doepint[2] = (1U << 0); /* XFERCOMPL */

    assert(usb_is_configured() == 0);
    usb_irq_handler(9U);
    assert((g_d_gahbcfg & 1U) == 0U); /* masked in ISR */
    (void)ipc_pump();

    /* All residual EP1/EP2 and USBSUSP IRQs must be cleared, GLBLINTR restored. */
    assert(g_d_diepint[1] == 0U);
    assert(g_d_doepint[2] == 0U);
    assert((g_d_gintsts & g_d_gintmsk) == 0U);
    assert((g_d_gahbcfg & 1U) != 0U);
    assert(dwc2_irq_storms() == 0U);

    /* Simulate 40 consecutive back-to-back EP1 IN completions while configured
     * where the next transfer completes before dwc2_irq_service_complete() exits:
     * progress gate must keep dwc2_irq_storms() == 0 and preserve GINTMSK. */
    extern void host_test_dwc2_set_configured(uint32_t configured);
    host_test_dwc2_set_configured(1U);
    g_d_dsts = 0U;
    g_d_gintsts = 0U;
    g_d_diepint[1] = 0U;
    g_d_doepint[2] = 0U;
    assert(usb_is_configured() == 1);
    uint32_t msk_before = g_d_gintmsk;
    g_d_tx_completed = 0U;
    g_d_rearm_tx_next = 1;
    assert(dwc2_bulk_in_start(g_tx_dummy, sizeof(g_tx_dummy)) == 0);
    g_d_diepint[1] = (1U << 0);
    for (uint32_t i = 0U; i < 40U; i++) {
        usb_irq_handler(9U);
        (void)ipc_pump();
    }
    g_d_rearm_tx_next = 0;
    dwc2_bulk_in_abort();
    assert(g_d_tx_completed == 40U);
    assert(dwc2_irq_storms() == 0U);
    assert(g_d_gintmsk == msk_before);

    /* Simulate un-clearable stuck GINTSTS interrupt: storm guard must engage
     * after 32 zero-progress cycles and mask the stuck bit while keeping
     * USBRST and ENUMDONE unmasked. */
    g_d_force_stuck_susp = 1;
    for (uint32_t i = 0U; i < 40U; i++) {
        if ((host_test_dwc2_rd32(DWC2_BASE + 0x014U) & g_d_gintmsk) == 0U) {
            break;
        }
        usb_irq_handler(9U);
        (void)ipc_pump();
    }
    g_d_force_stuck_susp = 0;
    assert(dwc2_irq_storms() == 1U);
    assert((host_test_dwc2_rd32(DWC2_BASE + 0x014U) & g_d_gintmsk) == 0U);
    assert((g_d_gintmsk & ((1U << 12) | (1U << 13))) == ((1U << 12) | (1U << 13)));

    /* Simulate IPC_PORT_USB queue overflow in ISR: GLBLINTR must be masked, and
     * dwc2_irq_recover_if_needed() must drain and re-enable GLBLINTR cleanly. */
    dwc2_irq_enable(1);
    assert((g_d_gahbcfg & 1U) != 0U);
    struct ipc_msg fill;
    memset(&fill, 0, sizeof(fill));
    fill.type = IPC_MSG_IRQ_EVENT;
    for (uint32_t i = 0U; i < 128U; i++) {
        if (ipc_send_from_isr(IPC_PORT_USB, &fill) != IPC_OK) {
            break;
        }
    }
    g_d_gintsts = (1U << 11);
    usb_irq_handler(9U);
    assert((g_d_gahbcfg & 1U) == 0U); /* masked after queue overflow */
    assert(dwc2_irq_recover_if_needed() == 1);
    assert((g_d_gahbcfg & 1U) != 0U); /* recovered */
    assert(dwc2_irq_recover_if_needed() == 0);
    (void)ipc_pump();
}

static int is_i2c_pcl(uint32_t addr) {
    return (addr == PCL_REG(4U) || addr == PCL_REG(5U) ||
            addr == PCL_REG(8U) || addr == PCL_REG(44U));
}

static int is_tsp_mmio(uint32_t addr) {
    return (addr == PCL_REG(10U) ||
            addr == SCU_BASE + 0x038U || addr == SCU_BASE + 0x03CU ||
            addr == SCU_BASE + 0x500U || addr == SCU_BASE + 0x2100U ||
            addr == SCU_BASE + 0x2104U || addr == SCU_BASE + 0x210CU);
}

uint32_t host_mmio_rd32(uint32_t addr) {
    if (is_i2c_pcl(addr))  return host_test_i2c_rd32(addr);
    if (is_tsp_mmio(addr)) return host_test_tsp_rd32(addr);
    return host_test_dwc2_rd32(addr);
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    if (is_i2c_pcl(addr))  { host_test_i2c_wr32(addr, val); return; }
    if (is_tsp_mmio(addr)) { host_test_tsp_wr32(addr, val); return; }
    host_test_dwc2_wr32(addr, val);
}

static uint32_t g_i2c_locks;
static uint32_t g_i2c_unlocks;
static void mock_i2c_lock(void) { g_i2c_locks++; }
static void mock_i2c_unlock(void) { g_i2c_unlocks++; }

static void test_i2c_and_tsp_storm_backoff(void) {
    /* Verify i2c_ensure_idle recovers slave holding SDA low within 9 SCL clocks,
     * and lock/unlock hooks remain balanced across ACK, NACK, and stuck-bus paths. */
    g_i2c_locks = 0U;
    g_i2c_unlocks = 0U;
    i2c_set_lock_hooks(mock_i2c_lock, mock_i2c_unlock);
    assert(i2c_init(I2C_BUS_TSP) == I2C_OK);
    g_i2c_sda_stuck = 1;
    g_i2c_clks_to_release = 4U;
    assert(i2c_probe(I2C_BUS_TSP, TSP_I2C_ADDR7) == I2C_OK);
    assert(g_i2c_sda_stuck == 0);

    uint8_t tx_b[1] = { 0x01U };
    uint8_t rx_b[1] = { 0U };
    assert(i2c_write(I2C_BUS_TSP, TSP_I2C_ADDR7, tx_b, 1U) == I2C_OK);
    assert(i2c_read(I2C_BUS_TSP, TSP_I2C_ADDR7, rx_b, 1U) == I2C_OK);
    assert(i2c_write_read(I2C_BUS_TSP, TSP_I2C_ADDR7, tx_b, 1U, rx_b, 1U) == I2C_OK);

    /* Unreleasable stuck SDA -> I2C_ERR_BUS_BUSY with lock still released */
    g_i2c_sda_stuck = 1;
    g_i2c_clks_to_release = 99U;
    assert(i2c_probe(I2C_BUS_TSP, TSP_I2C_ADDR7) == I2C_ERR_BUS_BUSY);
    g_i2c_sda_stuck = 0;
    g_i2c_clks_to_release = 0U;
    assert(g_i2c_locks == 6U && g_i2c_unlocks == 6U);
    i2c_set_lock_hooks(NULL, NULL);

    ipc_init();
    static const struct tsp_ops ops = {
        .tsp_bus_init = mock_bus_init,
        .tsp_probe = mock_probe,
        .tsp_write = mock_write,
        .tsp_read = mock_read,
        .pmu_write = mock_pmu_wr,
        .pmu_write_read = mock_pmu_wrrd,
        .delay_ms = mock_delay_ms
    };
    tsp_set_ops(&ops);
    assert(tsp_init() == TSP_OK);
    tsp_irq_enable(1);
    assert((g_tsp_eint_mask & (1U << 5)) != 0U);

    /* Active drag with next report immediately asserting TSP_INT (TSP_OK):
     * must unmask EINT9 immediately without triggering storm backoff/lag. */
    g_tsp_fail_io = 0;
    g_tsp_keep_pin_low_on_ack = 1;
    g_tsp_pin_stuck_low = 1;
    g_tsp_eint_stat = (1U << 5);
    tsp_irq_handler(30U);
    (void)ipc_pump();
    struct tsp_state st;
    tsp_get_state(&st);
    assert(st.storm_masked == 0U);
    assert(st.storm_masks == 0U);
    assert((g_tsp_eint_mask & (1U << 5)) != 0U);
    g_tsp_keep_pin_low_on_ack = 0;

    /* Faulty I2C during EINT9: must stay masked and back off on timer instead of
     * immediately re-enabling level-LOW EINT9 into an infinite IRQ storm. */
    g_tsp_fail_io = 1;
    g_tsp_pin_stuck_low = 1;
    g_tsp_eint_stat = (1U << 5);
    tsp_irq_handler(30U);
    assert((g_tsp_eint_mask & (1U << 5)) == 0U);
    (void)ipc_pump();

    tsp_get_state(&st);
    assert(st.storm_masked == 1U);
    assert(st.storm_masks == 1U);
    assert((g_tsp_eint_mask & (1U << 5)) == 0U);

    /* Timer ticks while I2C still down -> stays masked; once I2C recovers, EINT9
     * unmasks cleanly and storm_masked clears. */
    advance_ms(120U);
    assert((g_tsp_eint_mask & (1U << 5)) == 0U);

    g_tsp_fail_io = 0;
    advance_ms(250U);
    tsp_get_state(&st);
    assert(st.storm_masked == 0U);
    assert((g_tsp_eint_mask & (1U << 5)) != 0U);

    /* Disabling IRQ (screen sleep) must mask EINT9 cleanly. */
    tsp_irq_enable(0);
    assert((g_tsp_eint_mask & (1U << 5)) == 0U);
}

int main(void) {
    test_dwc2_suspend_and_storm_guard();
    test_i2c_and_tsp_storm_backoff();
    printf("[PASS] test_irq_storm (dwc2 suspend/storm + i2c recovery + tsp backoff)\n");
    return 0;
}
