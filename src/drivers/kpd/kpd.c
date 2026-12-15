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
#include "icu.h"
#include "log.h"
#include "mmio.h"
#include "time.h"

#include <stddef.h>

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
#define KPD_SCU_10B0_REG    (SCU_BASE + 0x10B0U)
#define KPD_SCU_10B4_REG    (SCU_BASE + 0x10B4U)
#define KPD_SCU_10B8_REG    (SCU_BASE + 0x10B8U)
#define KPD_SCU_10C4_REG    (SCU_BASE + 0x10C4U)
#define KPD_SCU_10A0_REG    (SCU_BASE + 0x10A0U)

/* PCL pinmux slots (0xE4800020 + 4*idx, CODE sub_4008F3C8 + 0x6348C564). */
#define KPD_PCL_ARRAY       (USB_PHY_BASE + 0x20U)
/* Manual GPIO modes on PCL (pmb8876-gpio.h): PS=bit8, DATA=bit9, DIR=bit10, PDPU=13..14. */
#define KPD_PCL_GPIO_IN_PU  0x2100U
#define KPD_PCL_GPIO_OUT_LO 0x0500U
#define KPD_PCL_DATA_BIT    (1U << 9)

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

    /* Boot CGU init bits from CODE sub_40132FDC missing at ram-boot reset
     * (scan_000): SCU+0x10B0 &= ~bit19, SCU+0x10C4 |= bit5 | bit17 | bit24. */
    v = rd32(KPD_SCU_10B0_REG);
    wr32(KPD_SCU_10B0_REG, v & ~(1U << 19));
    mmio_barrier();
    v = rd32(KPD_SCU_10C4_REG);
    wr32(KPD_SCU_10C4_REG, v | (1U << 5) | (1U << 17) | (1U << 24));
    mmio_barrier();
}

void kpd_read_raw(uint32_t *lo, uint32_t *hi) {
    if (lo != NULL) {
        *lo = rd32(KPD_SCAN_LO);
    }
    if (hi != NULL) {
        *hi = rd32(KPD_SCAN_HI);
    }
}

uint32_t kpd_diag_gpio_scan(void) {
    uint32_t pre[4], post[4];
    for (uint32_t i = 0U; i < 4U; i++) {
        pre[i] = rd32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx);
    }

    wr32(KPD_IMSC, 0U);
    mmio_barrier();

    /* Columns (idx 0, 1): manual GPIO input with internal pull-up. */
    wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[0].idx, KPD_PCL_GPIO_IN_PU);
    wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[1].idx, KPD_PCL_GPIO_IN_PU);

    /* Row 0 (idx 7 = 0x48) LOW, Row 5 (idx 6 = 0x4C) Hi-Z input pull-up. */
    wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[2].idx, KPD_PCL_GPIO_IN_PU);
    wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[3].idx, KPD_PCL_GPIO_OUT_LO);
    mmio_barrier();
    udelay(100U);
    uint32_t r0_c0 = rd32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[0].idx);
    uint32_t r0_c1 = rd32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[1].idx);

    /* Row 5 (idx 6 = 0x4C) LOW, Row 0 (idx 7 = 0x48) Hi-Z input pull-up. */
    wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[3].idx, KPD_PCL_GPIO_IN_PU);
    wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[2].idx, KPD_PCL_GPIO_OUT_LO);
    mmio_barrier();
    udelay(100U);
    uint32_t r5_c0 = rd32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[0].idx);
    uint32_t r5_c1 = rd32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[1].idx);

    for (uint32_t i = 0U; i < 4U; i++) {
        wr32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx,
             (uint32_t)s_kpd_pins[i].mode0);
    }
    mmio_barrier();
    udelay(50U);
    for (uint32_t i = 0U; i < 4U; i++) {
        post[i] = rd32(KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx);
    }
    wr32(KPD_ICR, KPD_IRQ_ALL);
    mmio_barrier();
    if (s_irq_enabled != 0U) {
        wr32(KPD_IMSC, KPD_IRQ_ALL);
        mmio_barrier();
    }

    uint32_t mask = 0U;
    if ((r0_c0 & KPD_PCL_DATA_BIT) == 0U) { mask |= KPD_MASK_HOME; }
    if ((r0_c1 & KPD_PCL_DATA_BIT) == 0U) { mask |= KPD_MASK_POWER; }
    if ((r5_c0 & KPD_PCL_DATA_BIT) == 0U) { mask |= KPD_MASK_VOL_UP; }
    if ((r5_c1 & KPD_PCL_DATA_BIT) == 0U) { mask |= KPD_MASK_VOL_DN; }

    klog_info("[KPD] gpio pre=%x,%x,%x,%x r0=%x,%x r5=%x,%x post=%x,%x,%x,%x\n",
              (unsigned)pre[0], (unsigned)pre[1], (unsigned)pre[2], (unsigned)pre[3],
              (unsigned)r0_c0, (unsigned)r0_c1,
              (unsigned)r5_c0, (unsigned)r5_c1,
              (unsigned)post[0], (unsigned)post[1], (unsigned)post[2], (unsigned)post[3]);
    return mask;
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

static uint32_t kpd_read_sync(uint32_t addr, uint32_t stage) {
    cp15_drain_write_buffer();
    exc_set_stage(stage);
    uint32_t v = rd32(addr);
    if (v == 0xDEADCAFEU) {
        mmio_barrier();
    }
    cp15_drain_write_buffer();
    return v;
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
    exc_set_stage(0x4B500001U);
    log_flush_sync(200000U);
    cp15_drain_write_buffer();

    /* Capture SCU CGU state, then enable KPD clocks before touching any
     * KPD register (docs/KEYPAD.md §1,§5: +0x00/+0x04/+0x80 are unimplemented
     * in hardware/CODE and +0x00 triggered AXI SLVERR dfsr=0x1406). */
    uint32_t scu10a0 = kpd_read_sync(SCU_BASE + 0x10A0U, 0x4B500002U);
    uint32_t scu10c8 = kpd_read_sync(SCU_BASE + 0x10C8U, 0x4B500003U);
    uint32_t scu10b0_before = kpd_read_sync(KPD_SCU_10B0_REG, 0x4B500004U);
    uint32_t scu10b4_before = kpd_read_sync(KPD_SCU_10B4_REG, 0x4B500005U);
    uint32_t scu10b8_before = kpd_read_sync(KPD_SCU_10B8_REG, 0x4B500006U);
    uint32_t scu10c0_before = kpd_read_sync(KPD_SCU_CLK_REG, 0x4B500007U);
    uint32_t scu10c4_before = kpd_read_sync(KPD_SCU_10C4_REG, 0x4B500008U);
    exc_set_stage(0x4B500009U);
    kpd_clocks_on();
    cp15_drain_write_buffer();
    uint32_t scu10b0_after = kpd_read_sync(KPD_SCU_10B0_REG, 0x4B50000AU);
    uint32_t scu10b4_after = kpd_read_sync(KPD_SCU_10B4_REG, 0x4B50000BU);
    uint32_t scu10b8_after = kpd_read_sync(KPD_SCU_10B8_REG, 0x4B50000CU);
    uint32_t scu10c0_after = kpd_read_sync(KPD_SCU_CLK_REG, 0x4B50000DU);
    uint32_t scu10c4_after = kpd_read_sync(KPD_SCU_10C4_REG, 0x4B50000EU);

    uint32_t id = kpd_read_sync(KPD_ID, 0x4B50000FU);
    uint32_t raw_lo = 0U;
    uint32_t raw_hi = 0U;
    exc_set_stage(0x4B500010U);
    kpd_read_raw(&raw_lo, &raw_hi);

    klog_info("[KPD] probe id=%x scu10a0=%x scu10c8=%x scu10b0=%x->%x scu10b4=%x->%x scu10b8=%x->%x scu10c0=%x->%x scu10c4=%x->%x scan=%x,%x\n",
              (unsigned)id,
              (unsigned)scu10a0, (unsigned)scu10c8,
              (unsigned)scu10b0_before, (unsigned)scu10b0_after,
              (unsigned)scu10b4_before, (unsigned)scu10b4_after,
              (unsigned)scu10b8_before, (unsigned)scu10b8_after,
              (unsigned)scu10c0_before, (unsigned)scu10c0_after,
              (unsigned)scu10c4_before, (unsigned)scu10c4_after,
              (unsigned)raw_lo, (unsigned)raw_hi);
    log_flush_sync(200000U);

    if (id != KPD_ID_EXPECTED) {
        exc_set_stage(0U);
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

    /* Configure the 4 keypad matrix PCL pins with stock mode0 directly
     * (CODE sub_4008F3C8). Avoid mode2 pull-down (0x4100) pre-touch, which
     * discharged pulled-up column lines (PCL[0/1]) right before readback. */
    uint32_t pcl_before[4];
    uint32_t pcl_after[4];
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t addr = KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx;
        pcl_before[i] = rd32(addr);
        wr32(addr, (uint32_t)s_kpd_pins[i].mode0);
    }
    mmio_barrier();
    udelay(50U);
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t addr = KPD_PCL_ARRAY + 4U * (uint32_t)s_kpd_pins[i].idx;
        pcl_after[i] = rd32(addr);
        klog_dbg("[KPD] pcl 0x%x (idx %u): %x->%x\n",
                 (unsigned)s_kpd_pins[i].reg, (unsigned)s_kpd_pins[i].idx,
                 (unsigned)pcl_before[i], (unsigned)pcl_after[i]);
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
    exc_set_stage(0U);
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
