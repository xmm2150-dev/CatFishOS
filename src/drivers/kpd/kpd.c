/*
 * kpd.c - Keypad matrix driver (0xE4200000, ICU src 71) for GT-S5222.
 *
 * Register semantics from CODE key.c (0x4008F128..0x400901A4) and
 * docs/KEYPAD.md:
 *   - 0xE4200008 (+0x08): module ID (0x00004600, mmio_page_map.md)
 *   - 0xE4200010 (+0x10): [15:8]=scan interval / 10ms, [3:0]=(debounce/10ms)-1
 *   - 0xE4200018 (+0x18): matrix bits 0..31  (active-LOW: 0=pressed, 1=released)
 *   - 0xE420001C (+0x1C): matrix bits 32..63 (active-LOW: 0=pressed, 1=released)
 *   - 0xE4200084 (+0x84): IMSC bits [3:0] (0xF enables all 4 IRQ sources)
 *   - 0xE4200088 (+0x88): MIS  bits [3:0]
 *   - 0xE420008C (+0x8C): ICR  bits [3:0] (write 1 to clear)
 */

#include "kpd.h"
#include "log.h"
#include "mmio.h"

#include <stddef.h>

#define KPD_CLC             (KPD_BASE + 0x00U)
#define KPD_ID              (KPD_BASE + 0x08U)
#define KPD_CTRL            (KPD_BASE + 0x10U)
#define KPD_SCAN_LO         (KPD_BASE + 0x18U)
#define KPD_SCAN_HI         (KPD_BASE + 0x1CU)
#define KPD_IMSC            (KPD_BASE + 0x84U)
#define KPD_MIS             (KPD_BASE + 0x88U)
#define KPD_ICR             (KPD_BASE + 0x8CU)
#define KPD_ISR             (KPD_BASE + 0x90U)

#define KPD_IRQ_ALL         0x0FU

/* SCU+0x10C0 bits[14:13]: OPM domain 20 (sub_4020BB6C + table 0x634691E8):
 *   0 -> 13 MHz, 2 -> 32768 Hz, 1 -> off. */
#define KPD_SCU_CLK_REG     (SCU_BASE + 0x10C0U)
#define KPD_SCU_CLK_MASK    (3U << 13)
#define KPD_SCU_10B8_REG    (SCU_BASE + 0x10B8U)
#define KPD_SCU_10B4_REG    (SCU_BASE + 0x10B4U)
#define KPD_SCU_10A0_REG    (SCU_BASE + 0x10A0U)

/* PCL pinmux slots (0xE4800020 + 4*idx, CODE sub_4008F3C8 + 0x6348C564). */
#define KPD_PCL_ARRAY       (USB_PHY_BASE + 0x20U)

struct kpd_pcl_pin {
    uint8_t  reg;
    uint8_t  idx;
    uint16_t mode0;
};

static const struct kpd_pcl_pin s_kpd_pins[4] = {
    { 0x42U, 0U, 0x2001U }, /* 0xE4800020 */
    { 0x43U, 1U, 0x2001U }, /* 0xE4800024 */
    { 0x4CU, 6U, 0x0010U }, /* 0xE4800038 */
    { 0x48U, 7U, 0x1010U }, /* 0xE480003C */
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

#define KPD_FALLBACK_POLL_MS 50U

static ipc_port_t s_kpd_svc_port = IPC_PORT_NONE;
static ipc_port_t s_kpd_dst_port = IPC_PORT_INPUT;
static uint32_t   s_kpd_timer_id;

static uint32_t s_dropped;
static uint32_t s_last_mask;
static uint32_t s_last_raw_lo;
static uint32_t s_last_raw_hi;

static volatile uint32_t s_irq_hits;
static uint32_t s_poll_count;
static volatile uint8_t s_irq_enabled;
static volatile uint8_t s_irq_storm_masked;

static void kpd_svc_handler(const struct ipc_msg *msg, void *ctx);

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

/* Enable the KPD scan clocks, replicating the traceable hardware effects
 * of stock sub_4008F214(1) (CGU consumers 48/49 around every register
 * access; lowisr/HISR wrappers in CODE call it before MIS/IMSC/scan):
 * consumer 48 runs at a single frequency index 3 = 32768 Hz
 * (sub_400A7290(48,3,3)); the 32768 Hz gate setter sub_40209C44
 * (clock type 0x0F) sets SCU+0x10B4 bit 24. Consumer 49 / domain 11
 * setter sub_4020A27C writes SCU+0x10B8 fields per chosen frequency
 * (26 MHz pattern (3,0) or 52 MHz pattern (1,2), both setters in
 * stock; (1,2) is currently written here — the (3,0) pattern was
 * hardware-dead in combination with all gates below); domain 20
 * setter sub_4020BB6C selects 13 MHz via
 * SCU+0x10C0[14:13]=0. Frequency fields alone are not an enable: the
 * 0x10B4 gate bit is also set here. Hardware status 2026-12-14: with
 * all of the above writes sticking, scan registers still stayed
 * static (0xFFFFFFFF) and MIS never set (SW-trigger MIS works, so
 * the fault is scan-engine clocking below MIS). Clock-id 6 gate
 * (SCU+0x10A0 bits 3+11) is the current candidate, tested below;
 * see docs/KEYPAD.md. Kept on permanently; stock idle-off
 * (sub_4008F214(0)) is a power optimisation. The exact
 * consumer-48 -> bit-24 mapping is not statically proven in image0
 * (parent/deps chain in image1 CGU code not traced). */
static void kpd_clocks_on(void)
{
    uint32_t v = rd32(KPD_SCU_10B4_REG);
    wr32(KPD_SCU_10B4_REG, v | (1U << 24));
    mmio_barrier();
    v = rd32(KPD_SCU_10B8_REG);
    wr32(KPD_SCU_10B8_REG, (v & ~(7U << 19 | 7U << 16)) | (1U << 19) | (2U << 16));
    mmio_barrier();
    v = rd32(KPD_SCU_CLK_REG);
    wr32(KPD_SCU_CLK_REG, v & ~KPD_SCU_CLK_MASK);
    mmio_barrier();
    /* Clock-id 6 gate (setter sub_4020C720(1): SCU+0x10A0 bits 3+11).
     * Inherited SCU+0x10A0 has clocks 5/6 off (bits 2,3,10,11 clear);
     * clock 6 is a pure boolean gate with no mux fields, so it is
     * tested first. If the scan stays dead, clock 5 is next
     * (SCU+0x10AC mux bits[14:11]=2, [10:8]=1 + bits 2+10 in 0x10A0). */
    v = rd32(KPD_SCU_10A0_REG);
    wr32(KPD_SCU_10A0_REG, v | (1U << 3) | (1U << 11));
    mmio_barrier();
    /* NOTE: a module-CLC write to KPD+0x00 (RMC=1/DISR=0, LCD/CAPCOM
     * pattern) was tested on hardware 2026-12-14 and the scan stayed
     * dead, so those writes were removed. KPD+0x00 is treated as an
     * unimplemented offset (no stock callsite); see docs/KEYPAD.md. */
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
    kpd_clocks_on();
    uint32_t lo = rd32(KPD_SCAN_LO);
    uint32_t hi = rd32(KPD_SCAN_HI);
    uint32_t mask = 0U;

    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t reg = s_kpd_map[i].is_hi ? hi : lo;
        /* Matrix inputs are active-LOW (0 = pressed). */
        if ((reg & s_kpd_map[i].bit) == 0U) {
            mask |= (1U << s_kpd_map[i].key);
        }
    }
    return mask;
}

int kpd_init(void) {
    s_dropped = 0U;
    s_irq_hits = 0U;
    s_poll_count = 0U;
    s_irq_enabled = 0U;
    s_irq_storm_masked = 0U;
    if (s_kpd_timer_id != 0U) {
        (void)ipc_timer_cancel(s_kpd_timer_id);
        s_kpd_timer_id = 0U;
    }

    klog_info("[KPD] probe: begin\n");
    log_flush_sync(200000U);

    /* E0 (read-only): KPD+0x00/+0x04 and SCU CGU status words. A real
     * CLC at +0x00 would read a defined reset value; 0xFFFFFFFF means
     * the offset is unimplemented. No writes to KPD+0x00 here. */
    uint32_t kpd00 = rd32(KPD_CLC);
    uint32_t kpd04 = rd32(KPD_BASE + 0x04U);
    uint32_t scu10a0 = rd32(SCU_BASE + 0x10A0U);
    uint32_t scu10c8 = rd32(SCU_BASE + 0x10C8U);
    uint32_t scu10b4_before = rd32(KPD_SCU_10B4_REG);
    uint32_t scu10b8_before = rd32(KPD_SCU_10B8_REG);
    uint32_t scu10c0_before = rd32(KPD_SCU_CLK_REG);
    kpd_clocks_on();
    uint32_t scu10b4_after = rd32(KPD_SCU_10B4_REG);
    uint32_t scu10b8_after = rd32(KPD_SCU_10B8_REG);
    uint32_t scu10c0_after = rd32(KPD_SCU_CLK_REG);

    uint32_t id = rd32(KPD_ID);
    uint32_t raw_lo = 0U;
    uint32_t raw_hi = 0U;
    kpd_read_raw(&raw_lo, &raw_hi);

    klog_info("[KPD] probe id=%x kpd00=%x kpd04=%x scu10a0=%x scu10c8=%x scu10b4=%x->%x scu10b8=%x->%x scu10c0=%x->%x scan=%x,%x\n",
              (unsigned)id, (unsigned)kpd00, (unsigned)kpd04,
              (unsigned)scu10a0, (unsigned)scu10c8,
              (unsigned)scu10b4_before, (unsigned)scu10b4_after,
              (unsigned)scu10b8_before, (unsigned)scu10b8_after,
              (unsigned)scu10c0_before, (unsigned)scu10c0_after,
              (unsigned)raw_lo, (unsigned)raw_hi);
    log_flush_sync(200000U);

    if (id != KPD_ID_EXPECTED) {
        klog_err("[KPD] bad module id=%x (want %x)\n",
                 (unsigned)id, (unsigned)KPD_ID_EXPECTED);
        return KPD_ERR_BAD_ID;
    }

    wr32(KPD_IMSC, 0U);
    mmio_barrier();

    /* Scan/idle interval = 20ms (2 << 8), debounce = 20ms ((20/10 - 1) = 1).
     * Stock order (sub_4008FB4C): timings + ICR before the PCL pin writes. */
    uint32_t ctrl = rd32(KPD_CTRL);
    uint32_t ctrl_new = (ctrl & ~0x0000FF0FU) | (2U << 8) | 1U;
    wr32(KPD_CTRL, ctrl_new);
    wr32(KPD_ICR, KPD_IRQ_ALL);
    mmio_barrier();

    uint32_t ctrl_after = rd32(KPD_CTRL);

    /* Configure the 4 keypad matrix PCL pins. E2: mode2 (0x4100)
     * first-touch phase before mode0, as proven for DBI pins in the
     * LCD driver (vendor order mode2 -> mode0). Bit9 readback after
     * each phase is logged; KB: stock key init writes mode0 only in
     * the traced path, so this phase is a hardware discriminator. */
    uint32_t pcl_before[4];
    uint32_t pcl_mode2[4];
    uint32_t pcl_after[4];
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t addr = KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx;
        pcl_before[i] = rd32(addr);
        wr32(addr, 0x4100U);
        mmio_barrier();
        pcl_mode2[i] = rd32(addr);
    }
    log_flush_sync(200000U);
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t addr = KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx;
        wr32(addr, (uint32_t)s_kpd_pins[i].mode0);
        mmio_barrier();
        pcl_after[i] = rd32(addr);
        klog_dbg("[KPD] pcl 0x%x (idx %u): %x->%x->%x\n",
                 (unsigned)s_kpd_pins[i].reg, (unsigned)s_kpd_pins[i].idx,
                 (unsigned)pcl_before[i], (unsigned)pcl_mode2[i],
                 (unsigned)pcl_after[i]);
    }
    kpd_read_raw(&raw_lo, &raw_hi);
    s_last_raw_lo = raw_lo;
    s_last_raw_hi = raw_hi;
    s_last_mask = kpd_pressed_mask();

    klog_info("[KPD] ctrl=%x->%x pcl=%x,%x,%x,%x post=%x,%x mask=%x\n",
              (unsigned)ctrl, (unsigned)ctrl_after,
              (unsigned)pcl_after[0], (unsigned)pcl_after[1],
              (unsigned)pcl_after[2], (unsigned)pcl_after[3],
              (unsigned)raw_lo, (unsigned)raw_hi, (unsigned)s_last_mask);
    log_flush_sync(200000U);

    /* E1: software IRQ trigger discriminator (stock sub_4008F2E4/F2FC
     * write KPD_ISR=1). IMSC=1 is bracketed around the trigger: repo
     * evidence does not establish whether MIS reads raw or masked
     * pending, so an unmasked read is required for a negative result
     * to mean anything. Src71 has no handler registered yet; the ICU
     * dispatcher's prio-0 path handles a spurious line safely.
     * Cleared via ICR, IMSC restored to 0. */
    {
        wr32(KPD_IMSC, 1U);
        mmio_barrier();
        uint32_t mis_before = rd32(KPD_MIS);
        wr32(KPD_ISR, 1U);
        mmio_barrier();
        uint32_t mis_after = rd32(KPD_MIS);
        wr32(KPD_ICR, KPD_IRQ_ALL);
        mmio_barrier();
        wr32(KPD_IMSC, 0U);
        mmio_barrier();
        klog_info("[KPD] swtrig mis=%x->%x\n", (unsigned)mis_before,
                  (unsigned)mis_after);
    }
    log_flush_sync(200000U);

    if (ipc_is_initialized()) {
        if (s_kpd_svc_port == IPC_PORT_NONE &&
            ipc_port_alloc("kpd_svc", &s_kpd_svc_port) != IPC_OK) {
            return KPD_ERR_ARG;
        }
        if (ipc_port_bind(s_kpd_svc_port, kpd_svc_handler, NULL) != IPC_OK) {
            return KPD_ERR_ARG;
        }
        (void)ipc_timer_add(s_kpd_svc_port, KPD_FALLBACK_POLL_MS, 1, 0U,
                            &s_kpd_timer_id);
    }
    return KPD_OK;
}

static void kpd_scan_and_emit(void) {
    kpd_clocks_on();
    s_poll_count++;
    if ((s_poll_count % 20U) == 0U) {
        klog_dbg("[KPD] poll=%u irq=%u mis=%x raw=%x,%x\n",
                 (unsigned)s_poll_count, (unsigned)s_irq_hits,
                 (unsigned)(rd32(KPD_MIS) & KPD_IRQ_ALL),
                 (unsigned)rd32(KPD_SCAN_LO), (unsigned)rd32(KPD_SCAN_HI));
    }
    uint32_t lo = 0U;
    uint32_t hi = 0U;
    kpd_read_raw(&lo, &hi);
    if (lo != s_last_raw_lo || hi != s_last_raw_hi) {
        klog_info("[KPD] raw=%x,%x (d=%x,%x irq=%u)\n",
                  (unsigned)lo, (unsigned)hi,
                  (unsigned)(lo ^ s_last_raw_lo),
                  (unsigned)(hi ^ s_last_raw_hi),
                  (unsigned)s_irq_hits);
        s_last_raw_lo = lo;
        s_last_raw_hi = hi;
    }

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

    if (s_irq_storm_masked) {
        uint32_t mis = rd32(KPD_MIS) & KPD_IRQ_ALL;
        if (mis != 0U) {
            wr32(KPD_ICR, mis);
            mmio_barrier();
        }
        if ((rd32(KPD_MIS) & KPD_IRQ_ALL) == 0U && s_irq_enabled) {
            s_irq_storm_masked = 0U;
            wr32(KPD_IMSC, KPD_IRQ_ALL);
            mmio_barrier();
        }
    }
}

static void kpd_svc_handler(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    kpd_scan_and_emit();

    if (s_irq_storm_masked != 0U) {
        /* Level-stuck storm active (IMSC=0): keep recovery timer armed until
         * MIS drops and IMSC is safely re-enabled. */
        if (s_kpd_timer_id == 0U && s_kpd_svc_port != IPC_PORT_NONE) {
            (void)ipc_timer_add(s_kpd_svc_port, KPD_FALLBACK_POLL_MS, 1, 0U,
                                &s_kpd_timer_id);
        }
    }
    /* The fallback timer stays armed even after clean IRQ events: cancelling
     * it on the first clean IRQ previously left only the (then broken) IRQ
     * path. Revisit once IRQ delivery is proven on hardware. */
    (void)msg;
}

void kpd_set_target_port(ipc_port_t dst) {
    s_kpd_dst_port = dst;
}

void kpd_irq_enable(int on) {
    wr32(KPD_ICR, KPD_IRQ_ALL);
    mmio_barrier();
    s_irq_storm_masked = 0U;
    s_irq_enabled = on ? 1U : 0U;
    wr32(KPD_IMSC, on ? KPD_IRQ_ALL : 0U);
    mmio_barrier();
}

void kpd_irq_handler(uint32_t src) {
    s_irq_hits++;
    kpd_clocks_on();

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
