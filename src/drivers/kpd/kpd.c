/*
 * kpd.c - Keypad matrix driver (0xE4200000, ICU src 71) for GT-S5222.
 *
 * Register semantics from CODE key.c (0x4008F128..0x400901A4) and
 * docs/KEYPAD.md:
 *   - 0xE4200008 (+0x08): module ID (0x00004600)
 *   - 0xE4200010 (+0x10): [15:8]=scan/idle interval / 10ms, [3:0]=(debounce/10ms)-1
 *   - 0xE4200018 (+0x18): matrix bits 0..31  (active-LOW: 0=pressed, 1=released)
 *   - 0xE420001C (+0x1C): matrix bits 32..63 (active-LOW: 0=pressed, 1=released)
 *   - 0xE4200084 (+0x84): IMSC bits [3:0] (0xF enables all 4 IRQ sources)
 *   - 0xE4200088 (+0x88): MIS  bits [3:0]
 *   - 0xE420008C (+0x8C): ICR  bits [3:0] (write 1 to clear)
 */

#include "kpd.h"
#include "delay.h"
#include "log.h"
#include "mmio.h"

#include <stddef.h>

#define KPD_ID              (KPD_BASE + 0x08U)
#define KPD_CTRL            (KPD_BASE + 0x10U)
#define KPD_SCAN_LO         (KPD_BASE + 0x18U)
#define KPD_SCAN_HI         (KPD_BASE + 0x1CU)
#define KPD_RIS             (KPD_BASE + 0x80U)
#define KPD_IMSC            (KPD_BASE + 0x84U)
#define KPD_MIS             (KPD_BASE + 0x88U)
#define KPD_ICR             (KPD_BASE + 0x8CU)

#define KPD_IRQ_ALL         0x0FU
#define KPD_STORM_RETRY_MS  50U

/* SCU CGU controls for KPD bus + 32.768 kHz scan domain (CODE sub_4008F214 /
 * sub_40132FDC):
 *   - SCU+0x10B4 bit 24    : consumer 48 (32768 Hz) gate
 *   - SCU+0x10B8 [21:16]   : consumer 49 / domain 11 rate (52 MHz pattern 1,2)
 *   - SCU+0x10C0 [14:13]   : domain 20 (0 = 13 MHz)
 *   - SCU+0x10A0 bits 3|11 : clock-id 6 gate
 *   - SCU+0x10B0 bit 19=0, SCU+0x10C4 bits 5|17|24=1 : boot CGU enables */
#define KPD_SCU_CLK_REG     (SCU_BASE + 0x10C0U)
#define KPD_SCU_CLK_MASK    (3U << 13)
#define KPD_SCU_10A0_REG    (SCU_BASE + 0x10A0U)
#define KPD_SCU_10B0_REG    (SCU_BASE + 0x10B0U)
#define KPD_SCU_10B4_REG    (SCU_BASE + 0x10B4U)
#define KPD_SCU_10B8_REG    (SCU_BASE + 0x10B8U)
#define KPD_SCU_10C4_REG    (SCU_BASE + 0x10C4U)

/* PCL pinmux slots (0xE4800020 + 4*idx, CODE sub_4008F3C8 + 0x6348C564). */
struct kpd_pcl_pin {
    uint8_t  reg;
    uint8_t  idx;
    uint16_t mode0;
};

static const struct kpd_pcl_pin s_kpd_pins[4] = {
    { 0x42U, 0U, 0x2001U }, /* 0xE4800020 KP_IN0  (col 0) */
    { 0x43U, 1U, 0x2001U }, /* 0xE4800024 KP_IN1  (col 1) */
    { 0x4CU, 6U, 0x0010U }, /* 0xE4800038 KP_OUT5 (row 5) */
    { 0x48U, 7U, 0x1010U }, /* 0xE480003C KP_OUT0 (row 0) */
};

struct kpd_map_entry {
    uint8_t  key;
    uint8_t  is_hi;
    uint32_t bit;
};

/* Exact 2x2 physical matrix from CODE 0x6348F028 (64-entry table). */
static const struct kpd_map_entry s_kpd_map[4] = {
    { KPD_KEY_HOME,   0U, (1U << 0) }, /* idx 0:  row 0, col 0 */
    { KPD_KEY_POWER,  0U, (1U << 1) }, /* idx 1:  row 0, col 1 */
    { KPD_KEY_VOL_UP, 1U, (1U << 8) }, /* idx 40: row 5, col 0 */
    { KPD_KEY_VOL_DN, 1U, (1U << 9) }, /* idx 41: row 5, col 1 */
};

static ipc_port_t s_kpd_svc_port = IPC_PORT_NONE;
static ipc_port_t s_kpd_dst_port = IPC_PORT_INPUT;
static uint32_t   s_storm_timer_id;

static uint32_t          s_dropped;
static uint32_t          s_last_mask;
static volatile uint32_t s_irq_hits;
static volatile uint8_t  s_irq_enabled;
static volatile uint8_t  s_irq_storm_masked;

static void kpd_svc_handler(const struct ipc_msg *msg, void *ctx);

static void kpd_clocks_on(void) {
    (void)mmio_rmw32(KPD_SCU_10B4_REG, 0U, (1U << 24));
    (void)mmio_rmw32(KPD_SCU_10B8_REG, (7U << 19) | (7U << 16), (1U << 19) | (2U << 16));
    (void)mmio_rmw32(KPD_SCU_CLK_REG, KPD_SCU_CLK_MASK, 0U);
    (void)mmio_rmw32(KPD_SCU_10A0_REG, 0U, (1U << 3) | (1U << 11));
    (void)mmio_rmw32(KPD_SCU_10B0_REG, (1U << 19), 0U);
    (void)mmio_rmw32(KPD_SCU_10C4_REG, 0U, (1U << 5) | (1U << 17) | (1U << 24));
}

static void kpd_emit_event(uint8_t key, uint8_t pressed, uint32_t mask) {
    if (!ipc_is_initialized() || s_kpd_dst_port == IPC_PORT_NONE) {
        s_dropped++;
        return;
    }
    struct ipc_msg ev = {
        .type = pressed ? IPC_MSG_KEY_DOWN : IPC_MSG_KEY_UP,
        .src = s_kpd_svc_port,
        .dst = s_kpd_dst_port,
        .arg = { (uint32_t)key, (uint32_t)pressed, mask, s_irq_hits }
    };
    if (ipc_send(s_kpd_dst_port, &ev) != IPC_OK) {
        s_dropped++;
    }
}

void kpd_read_raw(uint32_t *lo, uint32_t *hi) {
    if (lo != NULL) {
        *lo = rd32(KPD_SCAN_LO);
    }
    if (hi != NULL) {
        *hi = rd32(KPD_SCAN_HI);
    }
}

uint32_t kpd_pressed_mask(void) {
    uint32_t lo = rd32(KPD_SCAN_LO);
    uint32_t hi = rd32(KPD_SCAN_HI);
    uint32_t mask = 0U;

    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t reg = s_kpd_map[i].is_hi ? hi : lo;
        if ((reg & s_kpd_map[i].bit) == 0U) {
            mask |= (1U << s_kpd_map[i].key);
        }
    }
    return mask;
}

int kpd_init(void) {
    s_dropped = 0U;
    s_irq_hits = 0U;
    s_irq_enabled = 0U;
    s_irq_storm_masked = 0U;
    if (s_storm_timer_id != 0U) {
        (void)ipc_timer_cancel(s_storm_timer_id);
        s_storm_timer_id = 0U;
    }

    kpd_clocks_on();

    uint32_t id = rd32(KPD_ID);
    if (id != KPD_ID_EXPECTED) {
        klog_err("[KPD] bad module id=%x (want %x)\n",
                 (unsigned)id, (unsigned)KPD_ID_EXPECTED);
        return KPD_ERR_BAD_ID;
    }

    wr32(KPD_IMSC, 0U);
    mmio_barrier();

    /* Stock CODE sub_4008FB4C(): scan/idle = 1000ms/10 (0x64 << 8),
     * debounce = (30/10 - 1) = 2 (bits[3:0]), preserving bits[7:4] (0xA) -> 0x64A2. */
    uint32_t ctrl = rd32(KPD_CTRL);
    uint32_t ctrl_new = (ctrl & ~0x0000FF0FU) | (0x64U << 8) | 2U;
    wr32(KPD_CTRL, ctrl_new);
    wr32(KPD_ICR, KPD_IRQ_ALL);
    mmio_barrier();

    uint32_t pcl[4];
    for (uint32_t i = 0U; i < 4U; i++) {
        wr32(PCL_REG(s_kpd_pins[i].idx), (uint32_t)s_kpd_pins[i].mode0);
    }
    mmio_barrier();
    platform_udelay(50U);
    for (uint32_t i = 0U; i < 4U; i++) {
        pcl[i] = rd32(PCL_REG(s_kpd_pins[i].idx));
    }

    s_last_mask = kpd_pressed_mask();

    if (ipc_is_initialized()) {
        if (s_kpd_svc_port == IPC_PORT_NONE &&
            ipc_port_alloc("kpd_svc", &s_kpd_svc_port) != IPC_OK) {
            return KPD_ERR_ARG;
        }
        if (ipc_port_bind(s_kpd_svc_port, kpd_svc_handler, NULL) != IPC_OK) {
            return KPD_ERR_ARG;
        }
    }

    klog_info("[KPD] ready id=%x ctrl=%x pcl=%x,%x,%x,%x mask=%x\n",
              (unsigned)id, (unsigned)rd32(KPD_CTRL),
              (unsigned)pcl[0], (unsigned)pcl[1],
              (unsigned)pcl[2], (unsigned)pcl[3],
              (unsigned)s_last_mask);
    return KPD_OK;
}

static void kpd_scan_and_emit(void) {
    uint32_t cur = kpd_pressed_mask();
    uint32_t changed = cur ^ s_last_mask;

    if (changed != 0U) {
        for (uint32_t i = 0U; i < 4U; i++) {
            uint8_t key = s_kpd_map[i].key;
            uint32_t bit = 1U << key;
            if ((changed & bit) != 0U) {
                kpd_emit_event(key, ((cur & bit) != 0U) ? 1U : 0U, cur);
            }
        }
        s_last_mask = cur;
    }

    if (s_irq_storm_masked != 0U) {
        if (s_irq_enabled == 0U) {
            s_irq_storm_masked = 0U;
            return;
        }
        /* KPD_IMSC is 0 while masked, so KPD_MIS always reads 0; inspect KPD_RIS. */
        uint32_t ris = rd32(KPD_RIS) & KPD_IRQ_ALL;
        if (ris != 0U) {
            wr32(KPD_ICR, ris);
            mmio_barrier();
        }
        if ((rd32(KPD_RIS) & KPD_IRQ_ALL) == 0U) {
            s_irq_storm_masked = 0U;
            wr32(KPD_IMSC, KPD_IRQ_ALL);
            mmio_barrier();
        } else if (s_storm_timer_id == 0U && s_kpd_svc_port != IPC_PORT_NONE) {
            /* One-shot recovery timer only if RIS stayed stuck after ICR clear. */
            (void)ipc_timer_add(s_kpd_svc_port, KPD_STORM_RETRY_MS, 0, 0U,
                                &s_storm_timer_id);
        }
    }
}

static void kpd_svc_handler(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg != NULL && msg->type == IPC_MSG_TIMER_ALARM) {
        s_storm_timer_id = 0U;
    }
    kpd_scan_and_emit();
}

void kpd_set_target_port(ipc_port_t dst) {
    s_kpd_dst_port = dst;
}

void kpd_irq_enable(int on) {
    uint32_t flags = irq_save();
    uint32_t old_timer = s_storm_timer_id;
    s_storm_timer_id = 0U;
    wr32(KPD_ICR, KPD_IRQ_ALL);
    mmio_barrier();
    s_irq_storm_masked = 0U;
    s_irq_enabled = on ? 1U : 0U;
    wr32(KPD_IMSC, on ? KPD_IRQ_ALL : 0U);
    mmio_barrier();
    irq_restore(flags);
    if (old_timer != 0U) {
        (void)ipc_timer_cancel(old_timer);
    }
}

void kpd_irq_handler(uint32_t src) {
    s_irq_hits++;

    uint32_t mis = rd32(KPD_MIS) & KPD_IRQ_ALL;
    if (mis != 0U) {
        wr32(KPD_ICR, mis);
        mmio_barrier();
    }

    /* Level-stuck safety: if ICR failed to drop MIS, mask KPD IMSC so
     * the IPC service handler recovers without an IRQ storm. */
    if ((rd32(KPD_MIS) & KPD_IRQ_ALL) != 0U) {
        wr32(KPD_IMSC, 0U);
        mmio_barrier();
        s_irq_storm_masked = 1U;
    }

    if (s_kpd_svc_port != IPC_PORT_NONE) {
        struct ipc_msg ev = {
            .type = IPC_MSG_IRQ_EVENT,
            .src = IPC_PORT_NONE,
            .dst = s_kpd_svc_port,
            .arg = { src, mis, 0U, 0U }
        };
        (void)ipc_send_from_isr(s_kpd_svc_port, &ev);
    }
}

const char *kpd_key_name(uint8_t key) {
    switch (key) {
    case KPD_KEY_HOME:   return "HOME";
    case KPD_KEY_POWER:  return "POWER";
    case KPD_KEY_VOL_UP: return "VOL_UP";
    case KPD_KEY_VOL_DN: return "VOL_DN";
    default:             return "?";
    }
}

uint32_t kpd_irq_count(void) {
    return s_irq_hits;
}

uint32_t kpd_dropped_events(void) {
    return s_dropped;
}
