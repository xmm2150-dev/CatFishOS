/*
 * lcd.c - MIPI DBI 8-bit ILI9341 LCD driver with GRA/DCC hardware DMA.
 *
 * Hardware-verified on Samsung GT-S5222 (SMD default, BOE optional):
 *   - MIPI DBI controller @ 0xE1000000 (CLC +0x00, ID +0x08=0xF7034301)
 *   - CGU/PCL clock array @ 0xE4800020 + 4*idx (docs/LCD.md §8 corrected)
 *   - 78 MHz PLL5 GRA DMA (~12.0 ms / 83 FPS full frame), dirty_bands updates
 *   - 1-wire pulse-dimming backlight on PCL 0x84 (idx 62, 0xE4800118)
 */

#include "lcd.h"
#include "delay.h"
#include "log.h"
#include "mmio.h"

#include <stddef.h>

/* ---- Block bases ---------------------------------------------------- */

/* MIPI DBI controller base is LCD_DBI_BASE from platform/mmio.h
 * (docs/LCD.md §1/§4, vendor CODE sub_4017C5C8).  HYPOTHESIS
 * (unverified on hardware): the block answers only while clocked.
 * docs/mmio_page_map.md maps 0xE1000000 as the USIF block base, which is
 * why this probe must tolerate a hang or a nonsense value. */

/* DBI controller register offsets.  docs/LCD.md §4 table (vendor
 * sub_4017C5C8 / sub_4017C524 / sub_4017B710 / sub_4017C404) plus
 * +0x00/+0x08 verified 2026-12-12 in code_image0_full.bin (0x405A45FC)
 * and docs/mmio_page_map.md:105 (0x00000003 / 0xF7034301). */
#define LCD_DBI_CLC         (LCD_DBI_BASE + 0x00U)
#define LCD_DBI_ID          (LCD_DBI_BASE + 0x08U)
#define LCD_DBI_CTRL        (LCD_DBI_BASE + 0x10U)
#define LCD_DBI_MODE        (LCD_DBI_BASE + 0x20U)
#define LCD_DBI_TIMING      (LCD_DBI_BASE + 0x24U)
#define LCD_DBI_CTRL2       (LCD_DBI_BASE + 0x28U)
#define LCD_DBI_PRELOAD0    (LCD_DBI_BASE + 0x2CU)
#define LCD_DBI_PRELOAD1    (LCD_DBI_BASE + 0x30U)
#define LCD_DBI_LEN         (LCD_DBI_BASE + 0x34U)
#define LCD_DBI_STATUS      (LCD_DBI_BASE + 0x38U)
#define LCD_DBI_B828        (LCD_DBI_BASE + 0x50U) /* +0x50..+0x64 */
#define LCD_DBI_FLAGS       (LCD_DBI_BASE + 0x78U)
#define LCD_DBI_DIM         (LCD_DBI_BASE + 0x7CU)
#define LCD_DBI_FIFO_RX_CFG (LCD_DBI_BASE + 0x90U)
#define LCD_DBI_RX_STATUS   (LCD_DBI_BASE + 0x9CU)
#define LCD_DBI_FIFO_TX_CFG (LCD_DBI_BASE + 0xA0U)
#define LCD_DBI_TX_LEVEL    (LCD_DBI_BASE + 0xA8U)
#define LCD_DBI_IRQ_EN      (LCD_DBI_BASE + 0xB0U)
#define LCD_DBI_IRQ_STATUS  (LCD_DBI_BASE + 0xB4U)
#define LCD_DBI_IRQ_STATUS2 (LCD_DBI_BASE + 0xB8U)
#define LCD_DBI_GRA_STAT    (LCD_DBI_BASE + 0xC0U)
#define LCD_DBI_GRA_CTRL    (LCD_DBI_BASE + 0xC4U)
#define LCD_DBI_GRA_CLR     (LCD_DBI_BASE + 0xCCU)

/* Infineon module CLC bits at 0xE1000000 +0x00 use SOC_CLC_* from mmio.h. */

/* SCU DBI/display clock gate (0xE49010B4 bit 6 = 0x40, fallback if DISS=1)
 * and PLL5 enable (0xE49010A0 bits 2|10 = 0x404 -> SCU+0x10C0[12:11]=2, 78 MHz).
 * Hardware note (2026-12-15): 0xE49010AC already holds 0x11210A0D from open_psi;
 * writing bit2 without bit10 (0x71b1f) or touching 0xE49010AC live hangs the bus,
 * whereas setting (0x404U) in one atomic RMW raises DBI from 26 MHz to 78 MHz (3x). */
#define LCD_SCU_CLK_GATE_REG 0xE49010B4U
#define LCD_SCU_CLK_DBI_EN   (1U << 6)
#define LCD_SCU_PLL_CTRL     0xE49010A0U
#define LCD_SCU_PLL5_EN_BITS ((1U << 2) | (1U << 10))

/* CGU clock-register array.
 *
 * CORRECTION of docs/LCD.md §8 (verified 2026-12-12 against the IDA dump
 * and a hardware dump):
 *   docs/LCD.md §8 lists the DBI clock resources as SCU registers
 *   0xE490007C..0xE49000B8.  That is wrong.  The vendor resource writer
 *   sub_401ECEB8 computes `0xE4800000 + 4*idx` (literal 0xE4800000,
 *   `str r1,[r2,#32]`, i.e. address + 0x20) and the reader sub_401ECC58
 *   reads the same expression through `ldr r0,[r0,#32]`.  The hardware
 *   dump reverse_samsungstar3/dumps/mmio/scan_all/scan_019_0xE4800000_0x1000.bin
 *   shows a clean 4-byte-strided array of clock words beginning at
 *   0xE4800020, whereas the SCU registers 0xE4900090..0xE49000BC read
 *   back all-ones (unmapped) in scan_all/scan_000_0xE4900000_0x2000.bin.
 *   Note the file names: there are TWO different scan sets sharing the
 *   scan_NNN prefix, and the same number means a different address in
 *   each.  In reg_dumps/: scan_003 = SCU 0xE4900000_0x100 (so this set
 *   DOES contain 0xE4900090..0xE49000BC all-ones), scan_004 = OneNAND
 *   0x4001E000.  In scan_all/: scan_000 = SCU 0xE4900000_0x2000 (same
 *   all-ones range, wider), scan_003 = OneNAND 0x4001E000_0x600.  Always
 *   cite the set together with the number.  Neither set reaches
 *   0xE49020A8 (scan_all/scan_000 stops at 0xE4901FFF).  So the array
 *   lives in the CGU block at 0xE4800020 + 4*idx.
 *
 *   Note that 0xE49020A8/AC/B0/B4 (read by lcd_probe_board) are NOT in
 *   that unmapped range and are NOT affected by this correction: the
 *   vendor pin-group code really does read them (sub_400B1AA4 /
 *   sub_400B1C70), so probing them is correct.
 *
 * The idx values below are the vendor table entries read from img0 at
 * VA 0x6348C564 + 14*reg (record layout {scu_idx, ?, mode0, ?,
 * mode1, 1, mode2}); see lcd_clock_state. */
/* CGU clock-register array lives at PCL_ARRAY_BASE (0xE4800020 + 4*idx, see mmio.h). */

/* Resource index -> vendor CGU table entry (docs/LCD.md §8 reg column).
 * Values are the first i16 of each 14-byte record; mode0/mode2 are the
 * programmed values, kept here so the write stage can reuse them. */
struct lcd_cgu_res {
    uint8_t  reg;      /* vendor resource id, as in docs/LCD.md §8 */
    uint8_t  idx;      /* CGU array index -> address LCD_CGU_ARRAY+4*idx */
    uint16_t mode0;    /* value for mode=0 (final) */
    uint16_t mode2;    /* value for mode=2 (first touch) */
};

static const struct lcd_cgu_res s_cgu_res[LCD_CGU_RES_COUNT] = {
    { 0x15U, 31U,   17U, 0x4100U },
    { 0x16U, 32U,   17U, 0x4100U },
    { 0x17U, 33U,   17U, 0x4100U },
    { 0x18U, 34U,   17U, 0x4100U },
    { 0x19U, 35U,   17U, 0x4100U },
    { 0x1AU, 36U,   17U, 0x4100U },
    { 0x1BU, 37U,   17U, 0x4100U },
    { 0x1CU, 38U,   17U, 0x4100U },
    { 0x12U, 41U,   16U, 0x4100U },
    { 0x21U, 42U,   16U, 0x4100U },
    { 0x1FU, 43U,   16U, 0x4100U },
    { 0x13U, 40U,   16U, 0x4100U },
    { 0x20U, 45U,    1U, 0x4100U },
    { 0x2CU, 46U, 1792U, 0x4100U },
};

/* ---- Board state ---------------------------------------------------- */

/* PMU/AFE pad register.  0xE4A00220 bits[6:5] = pad function,
 * bits[8:7] = level; pin14 (LCD_RST) has function 3 (pad11).
 * Source: docs/LCD.md §8 (vendor sub_4009F408 / sub_4009F340). */
#define LCD_PMU_PAD0        (PMU_AFE_BASE + 0x220U)

#define LCD_PMU_PAD0_FUNC_MASK  0x60U    /* bits[6:5] */
#define LCD_PMU_PAD0_LEVEL_MASK 0x180U   /* bits[8:7] */
#define LCD_PMU_PAD0_FUNC_PAD11 0x60U    /* function 11 = pad11 (LCD_RST) */
#define LCD_PMU_PAD0_LEVEL_HIGH 0x180U   /* 3 = released, 0 = in reset */

/* ---- Hooks ---------------------------------------------------------- */

static lcd_battery_fn_t s_battery_fn;
static lcd_dma_wait_fn_t s_dma_wait_fn;
static volatile int s_dcc_irq_enabled;
static volatile int s_dcc_frame_done;
static volatile uint32_t s_dcc_irq_count;
static volatile uint32_t s_dcc_wfi_waits;

void lcd_set_battery_check_hook(lcd_battery_fn_t fn) {
    s_battery_fn = fn;
}

void lcd_set_dma_wait_hook(lcd_dma_wait_fn_t fn) {
    s_dma_wait_fn = fn;
}

void lcd_irq_enable(int on) {
    if (on) {
        wr32(LCD_DBI_GRA_CLR, rd32(LCD_DBI_GRA_CLR) | (1U << 10));
        mmio_barrier();
        s_dcc_irq_enabled = 1;
    } else {
        s_dcc_irq_enabled = 0;
        wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) & ~(1U << 10));
    }
}

void lcd_dcc_frm_irq_handler(uint32_t src) {
    (void)src;
    wr32(LCD_DBI_GRA_CLR, rd32(LCD_DBI_GRA_CLR) | (1U << 10));
    wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) & ~(1U << 10));
    mmio_barrier();
    s_dcc_frame_done = 1;
    s_dcc_irq_count++;
}

void lcd_get_dma_stats(uint32_t *irq_cnt, uint32_t *wfi_cnt, int *irq_enabled) {
    if (irq_cnt != NULL) {
        *irq_cnt = s_dcc_irq_count;
    }
    if (wfi_cnt != NULL) {
        *wfi_cnt = s_dcc_wfi_waits;
    }
    if (irq_enabled != NULL) {
        *irq_enabled = s_dcc_irq_enabled;
    }
}

#ifndef LCD_PANEL_BOE_DEFAULT
#define LCD_PANEL_BOE_DEFAULT 0
#endif

/* Busy gate.
 *
 * CORRECTION of docs/LCD.md §4 (verified 2026-12-12 by disassembly):
 * the section says "bit31 = busy (poll in C524/C404)".  It is NOT bit31.
 * Vendor sub_4017C524 and sub_4017C404 poll with
 *     ldr  r0,[r6,#56]   ; [0xE1000038]
 *     lsls r0,r0,#30     ; keep only bits[1:0], b1 -> b31, b0 -> b30
 *     bne  <retry>
 * so "busy" means (STATUS & 0x3) != 0, i.e. bit0 OR bit1.  Polling
 * bit31 instead would miss real busy states and could wedge forever.
 * Our probe read STATUS == 0, so both bits were clear and the earlier
 * "gate will pass" conclusion still holds. */
#define LCD_DBI_STATUS_BUSY_MASK 0x3U

/* Data port (write): docs/LCD.md §4, §5.3. */
#define LCD_DBI_TX_DATA     (LCD_DBI_BASE + 0x8000U)
#define LCD_DBI_RX_DATA     (LCD_DBI_BASE + 0xC000U)

/* TX FIFO level gate used by the vendor push helper: push only while
 * TX_LEVEL < 3 (sub_4017CAF4 / CAF4 loop). */
#define LCD_DBI_TX_LEVEL_MASK 0x1FU
#define LCD_DBI_TX_LEVEL_MAX  3U

/* Preload values for the read template R[0..6] = 00 15 03 02 13 03 12
 * and the write template R[7..13] = 00 07 01 01 06 02 05, each byte
 * masked to 5 bits and packed — docs/LCD.md §5.2 (proven). */
#define LCD_DBI_PRELOAD_READ0  0x00031500U
#define LCD_DBI_PRELOAD_READ1  0x12031302U
#define LCD_DBI_PRELOAD_WRITE0 0x00010700U
#define LCD_DBI_PRELOAD_WRITE1 0x05020601U

/* Bounded spin limits: never hang the CPU on an unproven block. */
#define LCD_SPIN_BUSY         100000U
#define LCD_SPIN_RX           100000U
#define LCD_SPIN_DMA          2000000U

int lcd_is_busy(void) {
    return ((rd32(LCD_DBI_STATUS) & LCD_DBI_STATUS_BUSY_MASK) != 0U) ? 1 : 0;
}

static int lcd_wait_not_busy(uint32_t limit) {
    for (uint32_t i = 0U; i < limit; i++) {
        if (!lcd_is_busy()) {
            return LCD_OK;
        }
    }
    return LCD_ERR_TIMEOUT;
}

/* fifo_configure(dir, size) — docs/LCD.md §4 (sub_4017C524).
 * Verified against IDA sub_4017C524(a1, a2, a3):
 *   a1 == 0 -> TX (FIFO_TX_CFG +0xA0 = ((size << 8) & 0x3FF) + 3)
 *   a1 == 1 -> RX (FIFO_RX_CFG +0x90 = ((size << 8) & 0x3FF) + 65538) */
#define LCD_DBI_DIR_TX 0U
#define LCD_DBI_DIR_RX 1U

static int lcd_fifo_configure(uint32_t dir, uint32_t size) {
    int rc = lcd_wait_not_busy(LCD_SPIN_BUSY);
    if (rc != LCD_OK) {
        return rc;
    }
    /* CTRL bit0 cleared (RMW keeps the rest). */
    wr32(LCD_DBI_CTRL, (rd32(LCD_DBI_CTRL) >> 1) << 1);
    uint32_t v = (size << 8) & 0x3FFU;
    if (dir == LCD_DBI_DIR_TX) {
        wr32(LCD_DBI_FIFO_TX_CFG, v + 3U);
    } else {
        wr32(LCD_DBI_FIFO_RX_CFG, v + 65538U);
    }
    return LCD_OK;
}

/* push one 32-bit word to the DBI/GRA data port, respecting TX FIFO gate. */
static int lcd_push32(uint32_t word) {
    for (uint32_t i = 0U; i < LCD_SPIN_BUSY; i++) {
        if ((rd32(LCD_DBI_TX_LEVEL) & LCD_DBI_TX_LEVEL_MASK) < LCD_DBI_TX_LEVEL_MAX) {
            wr32(LCD_DBI_TX_DATA, word);
            return LCD_OK;
        }
    }
    return LCD_ERR_TIMEOUT;
}

static int lcd_push(uint32_t byte) {
    return lcd_push32(byte & 0xFFU);
}

static void lcd_program_b828(const uint32_t words[6]) {
    for (uint32_t i = 0U; i < 6U; i++) {
        wr32(LCD_DBI_B828 + 4U * i, words[i]);
    }
}

static const uint32_t s_b828_default[6] = {
    0x14830820U,
    0x14830820U + 1U * 0x18C618C6U,
    0x14830820U + 2U * 0x18C618C6U,
    0x14830820U + 3U * 0x18C618C6U,
    0x14830820U + 4U * 0x18C618C6U,
    0x000003FEU,
};

/* Vendor 56->32 B828 crossbar from CODE sub_4017C05C(56, 32, a3) with
 * a3[1] == 1: GRA expands SDRAM RGB565 (bpp=2) to internal 24-bit RGB888
 * (fmt 56, 1 pixel/word) and B828 packs 24->16 RGB565 into [15:0] with
 * [7:0] shifted out first on the 8-bit DBI bus (CTRL2[6:4] = 3, 2B/word). */
static const uint32_t s_b828_gra_56_32[6] = {
    0x56933DCDU, 0x18A40EF6U, 0x460C2D47U, 0x5ED55272U, 0x779B6B38U, 0x000003FEU
};

/* CTRL2 phase bit (bit0): 1 = CMD phase, 0 = DATA phase (docs/LCD.md
 * §5.2/§5.3, helper 0x405A55D8 predecessor writes bits[1:0]). */
static void lcd_ctrl2_phase(uint32_t cmd_phase) {
    uint32_t v = rd32(LCD_DBI_CTRL2);
    v = cmd_phase ? (v | 1U) : (v & ~1U);
    wr32(LCD_DBI_CTRL2, v);
}

/* ---- Step 1: CGU clocks ------------------------------------------- */

/* Hardware-owned bit in a CGU clock word: 0x200 = clock request/running.
 *
 * HARDWARE FINDING (2026-12-12, step-1 run): writing 0x200 as 1 sticks
 * and reads back, but writing it as 0 does NOT clear it - the bit is
 * owned by the clock controller, not by the value in the vendor table.
 * Evidence from the run (5 mismatches, all of them exactly |0x200):
 *   idx=32 want=0x0011 got=0x0211   idx=41 want=0x0010 got=0x0210
 *   idx=42 want=0x0010 got=0x0210   idx=43 want=0x0010 got=0x0210
 *   idx=40 want=0x0010 got=0x0210
 * The exact same 5 indices are the ones whose PRE-write value already
 * had bit9 set (0xA300), and the control case confirms the semantics:
 * idx=46 was written 0x700 (which itself contains 0x200) and read back
 * as exactly 0x700.  So bit9 is set-in-1 / sticky-in-0.
 *
 * Vendor agreement: the ESD clock-gate helper sub_401ECCF2 does a
 * read-modify-write of ONLY 0x200, and only when (v & 0x100) && (v & 0x400)
 * - i.e. it treats this bit as a controller-owned clock line, never as a
 * value taken from the 14-byte CGU table.
 *
 * Consequence: readback must compare the writable bits, not the whole
 * word.  Comparing for exact equality (the first version of this test)
 * reported 5 false failures while the step had actually succeeded. */
#define LCD_CGU_HW_OWNED_BITS 0x200U

/* One CGU array access: 0xE4800020 + 4*idx.
 *
 * PROVEN 2026-12-12 (disassembly, not inference):
 *   sub_401ECDD8 is `bx lr` - an identity stub, NOT a constant 0.  So
 *   sub_401ECBDC computes  14*reg + 0x6348C564  (record = 14 bytes),
 *   and the record layout is {idx, f1, mode0, f3, mode1, 1, mode2}.
 *   sub_401ECB8C(reg,mode) takes value = record[2*mode + 2], then
 *   sub_401ECEB8 writes it to  0xE4800000 + 4*idx + 0x20.
 * Therefore our index arithmetic and table base were correct all along;
 * the earlier suspicion that the base might be off is disproved.
 *
 * The vendor skips array slot 73 (idx > 72 -> idx+1).  We never need a
 * slot above 46, so refuse anything >= 72 instead of silently wrapping
 * into the USB PHY region that starts right past the array. */
#define LCD_CGU_MAX_IDX 71U

static int lcd_cgu_write(uint8_t idx, uint32_t value) {
    if ((uint32_t)idx > LCD_CGU_MAX_IDX) {
        klog_err("[LCD] cgu idx=%u out of range\n", (unsigned)idx);
        return LCD_ERR_ARG;
    }
    wr32(PCL_REG(idx), value);
    return LCD_OK;
}

/* ---- Step 1: CGU clocks + DBI module CLC enable ------------------- */

int lcd_dbi_clc_enable(void) {
    uint32_t clc0 = rd32(LCD_DBI_CLC);
    uint32_t id   = rd32(LCD_DBI_ID);

    /* Match vendor sub_405A45FC(rmc=1, disr=0):
     *   1. set RMC bits[15:8] = 1
     *   2. clear DISR bit0 = 0
     *   3. poll DISS bit1 == 0 */
    uint32_t v = (clc0 & ~SOC_CLC_RMC_MASK) | SOC_CLC_RMC1;
    wr32(LCD_DBI_CLC, v);
    mmio_barrier();

    int active = (soc_clc_enable(LCD_DBI_CLC, rd32(LCD_DBI_CLC) & ~SOC_CLC_DISR,
                                 LCD_SPIN_BUSY) == 0) ? 1 : 0;

    uint32_t scu10b4 = rd32(LCD_SCU_CLK_GATE_REG);
    if (!active) {
        /* Fallback from vendor sub_4020A798 (clock resource 12 -> 0xE49010B4 bit6):
         * if DBI_CLC.DISS stays 1, enable the upstream SCU DBI clock gate and retry. */
        klog_dbg("[LCD] dbi clc DISS still 1 (clc=%x scu10b4=%x), enabling bit6\n",
                 (unsigned)rd32(LCD_DBI_CLC), (unsigned)scu10b4);
        (void)mmio_rmw32(LCD_SCU_CLK_GATE_REG, 0U, LCD_SCU_CLK_DBI_EN);
        active = (soc_clc_enable(LCD_DBI_CLC, SOC_CLC_RMC1, LCD_SPIN_BUSY) == 0) ? 1 : 0;
        scu10b4 = rd32(LCD_SCU_CLK_GATE_REG);
    }

    uint32_t clc1 = rd32(LCD_DBI_CLC);
    klog_dbg("[LCD] dbi clc: before=%x after=%x id=%x scu10b4=%x\n",
             (unsigned)clc0, (unsigned)clc1, (unsigned)id, (unsigned)scu10b4);
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }
    return active ? LCD_OK : LCD_ERR_TIMEOUT;
}

int lcd_clocks_enable(void) {
    klog_dbg("[LCD] step1 clocks: begin\n");
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }

    /* VENDOR ORDER, and it matters: sub_4017CCB8 (mode=2) runs BEFORE
     * sub_4017CBE0 (mode=0) - see sub_4017C5C8 in docs/LCD.md §5.1.
     * In addition, vendor sub_4015C374 -> sub_400850C4 -> sub_4016D154 ->
     * 0x405A45FC enables DBI_CLC (0xE1000000 +0x00) before any DBI config
     * register access. */
    uint32_t bad = 0U;

    /* Pass 1: mode=2 - clock request / bring-up value (0x4100). */
    for (uint32_t i = 0U; i < LCD_CGU_RES_COUNT; i++) {
        if (lcd_cgu_write(s_cgu_res[i].idx, (uint32_t)s_cgu_res[i].mode2) != LCD_OK) {
            return LCD_ERR_ARG;
        }
    }
    mmio_barrier();
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }

    /* Enable DBI module clock control (CLC +0x00) before touching +0x10..+0xB8. */
    int clc_rc = lcd_dbi_clc_enable();
    if (clc_rc != LCD_OK) {
        klog_err("[LCD] step1 clocks: DBI_CLC enable failed\n");
        return clc_rc;
    }

    /* Read back the mode=2 values we just wrote.  A real mismatch means
     * the value did not take (wrong address, gated block); a bit9
     * difference alone is the controller reporting "clock running". */
    uint32_t clk_owned = 0U;
    for (uint32_t i = 0U; i < LCD_CGU_RES_COUNT; i++) {
        uint32_t addr = PCL_REG(s_cgu_res[i].idx);
        uint32_t want = (uint32_t)s_cgu_res[i].mode2;
        uint32_t got = rd32(addr);
        int bit9 = ((got & LCD_CGU_HW_OWNED_BITS) != 0U) ? 1 : 0;
        if (((got ^ want) & ~LCD_CGU_HW_OWNED_BITS) != 0U) {
            bad++;
            klog_err("[LCD] cgu rb mismatch reg=%x idx=%u want=%x got=%x\n",
                     (unsigned)s_cgu_res[i].reg, (unsigned)s_cgu_res[i].idx,
                     (unsigned)want, (unsigned)got);
        } else if (bit9) {
            clk_owned++;
        }
        klog_dbg("[LCD] cgu idx=%u reg=%x want=%x got=%x b9=%u\n",
                 (unsigned)s_cgu_res[i].idx, (unsigned)s_cgu_res[i].reg,
                 (unsigned)want, (unsigned)got, (unsigned)bit9);
    }
    klog_dbg("[LCD] step1 clocks: done bad=%u clk_running=%u gate46=%x\n",
             (unsigned)bad, (unsigned)clk_owned,
             (unsigned)rd32(PCL_REG(46U)));
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }
    return (bad == 0U) ? LCD_OK : LCD_ERR_TIMEOUT;
}

/* ---- Step 2: DBI device_init -------------------------------------- */

int lcd_dbi_device_init(void) {
    klog_dbg("[LCD] step2 device_init: begin\n");
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }

    if ((rd32(LCD_DBI_CLC) & SOC_CLC_DISS) != 0U) {
        int clc_rc = lcd_dbi_clc_enable();
        if (clc_rc != LCD_OK) {
            return clc_rc;
        }
    }

    int rc = lcd_wait_not_busy(LCD_SPIN_BUSY);
    if (rc != LCD_OK) {
        klog_err("[LCD] device_init: still busy\n");
        return rc;
    }

    /* sub_4017CA38: CTRL.bit0=0 -> TIMING.bit0=1 -> sub_4017CBE0 (mode0). */
    wr32(LCD_DBI_CTRL, (rd32(LCD_DBI_CTRL) >> 1) << 1);
    wr32(LCD_DBI_TIMING, ((rd32(LCD_DBI_TIMING) >> 1) << 1) | 1U);
    mmio_barrier();

    /* Vendor sub_4017CBE0 + sub_4015F660: mode=0 final divider values, after TIMING. */
    for (uint32_t i = 0U; i < LCD_CGU_RES_COUNT; i++) {
        if (lcd_cgu_write(s_cgu_res[i].idx, (uint32_t)s_cgu_res[i].mode0) != LCD_OK) {
            return LCD_ERR_ARG;
        }
    }
    mmio_barrier();

    /* Match sub_4017C5C8 pre-transfer baseline:
     *   - clear FLAGS.bit0
     *   - program B828 words (+0x50..+0x64 = 0x14830820+n*0x18C618C6, 0x3FE)
     *   - set CTRL2.bit1=1 (R+0x14=1, docs/LCD.md §5.2), clear bits[6:4] & [3:2]
     *   - MODE[1:0] = 2 */
    wr32(LCD_DBI_FLAGS, (rd32(LCD_DBI_FLAGS) >> 1) << 1);
    lcd_program_b828(s_b828_default);
    wr32(LCD_DBI_CTRL2, (rd32(LCD_DBI_CTRL2) & ~0x7EU) | 0x02U);
    wr32(LCD_DBI_MODE, ((rd32(LCD_DBI_MODE) >> 2) << 2) | 2U);
    mmio_barrier();

    uint32_t ctrl  = rd32(LCD_DBI_CTRL);
    uint32_t tim   = rd32(LCD_DBI_TIMING);
    uint32_t mode  = rd32(LCD_DBI_MODE);
    uint32_t ctrl2 = rd32(LCD_DBI_CTRL2);
    klog_dbg("[LCD] step2 device_init: done ctrl=%x tim=%x mode=%x ctrl2=%x gate46=%x\n",
             (unsigned)ctrl, (unsigned)tim, (unsigned)mode, (unsigned)ctrl2,
             (unsigned)rd32(PCL_REG(46U)));
    (void)ctrl; (void)mode; (void)ctrl2;
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }
    /* TIMING.bit0 must now read 1 (§5.1/§5.2 expected TIMING=0x01). */
    return ((tim & 1U) != 0U) ? LCD_OK : LCD_ERR_WRITE_REJECTED;
}

/* ---- Step 3: LCD_RST release --------------------------------------- */

/* pin14 = LCD_RST lives in PMU 0xE4A00220: bits[6:5] = pad function
 * (3 = pad11), bits[8:7] = level (3 = released, 0 = in reset).
 * Source: docs/LCD.md §8 (sub_4009F408 / sub_4009F340).  RMW only these
 * fields — other bits in the register belong to USB PHY muxing and must
 * not be disturbed (dwc2.c masks bits[21:18] in the same register). */
int lcd_reset_pulse(void) {
    klog_dbg("[LCD] step3 reset: begin pad=%x\n",
             (unsigned)rd32(LCD_PMU_PAD0));
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }

    (void)mmio_rmw32(LCD_PMU_PAD0,
                     LCD_PMU_PAD0_FUNC_MASK | LCD_PMU_PAD0_LEVEL_MASK,
                     LCD_PMU_PAD0_FUNC_PAD11);
    platform_mdelay(50U);

    /* release reset (level 3) */
    (void)mmio_rmw32(LCD_PMU_PAD0, LCD_PMU_PAD0_LEVEL_MASK, LCD_PMU_PAD0_LEVEL_HIGH);
    platform_mdelay(50U);   /* vendor waits ~50 ms after reset release */

    uint32_t after = rd32(LCD_PMU_PAD0);

    /* Vendor sub_4015CD20 also pulses PCL 0x2C (CGU idx 46, 0xE48000D8) bit9:
     * 1 (0x700) -> 1ms -> 0 (0x500) -> 5ms -> 1 (0x700) -> 50ms. */
    uint32_t gate46_reg = PCL_REG(46U);
    wr32(gate46_reg, 0x700U);
    mmio_barrier();
    platform_mdelay(1U);
    wr32(gate46_reg, 0x500U);
    mmio_barrier();
    platform_mdelay(5U);
    wr32(gate46_reg, 0x700U);
    mmio_barrier();
    platform_mdelay(50U);

    klog_dbg("[LCD] step3 reset: done pad=%x gate46=%x\n",
             (unsigned)after, (unsigned)rd32(gate46_reg));
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }

    int ok = (((after & LCD_PMU_PAD0_FUNC_MASK) == LCD_PMU_PAD0_FUNC_PAD11) &&
              ((after & LCD_PMU_PAD0_LEVEL_MASK) == LCD_PMU_PAD0_LEVEL_HIGH)) ? 1 : 0;
    return ok ? LCD_OK : LCD_ERR_TIMEOUT;
}

/* ---- Low-level DBI PIO helpers (sub_4017C5C8 / C488 / C404) -------- */

static int lcd_tx_begin(void) {
    int rc = lcd_fifo_configure(LCD_DBI_DIR_TX, 2U);
    if (rc != LCD_OK) {
        return rc;
    }
    wr32(LCD_DBI_CTRL, ((rd32(LCD_DBI_CTRL) >> 1) << 1) | 1U);
    mmio_barrier();
    return LCD_OK;
}

static int lcd_xfer_end(void) {
    int rc = lcd_wait_not_busy(LCD_SPIN_BUSY);
    if (rc != LCD_OK) {
        return rc;
    }
    wr32(LCD_DBI_LEN,   (rd32(LCD_DBI_LEN)   >> 1) << 1);
    wr32(LCD_DBI_CTRL,  (rd32(LCD_DBI_CTRL)  >> 1) << 1);
    wr32(LCD_DBI_FLAGS, (rd32(LCD_DBI_FLAGS) >> 1) << 1);
    mmio_barrier();
    return LCD_OK;
}

static void lcd_set_preload(uint32_t p0, uint32_t p1) {
    wr32(LCD_DBI_PRELOAD0, p0);
    wr32(LCD_DBI_PRELOAD1, p1);
    /* CTRL2.bit1 = 1 (R+0x14 = 1, docs/LCD.md §5.2), clear bits[6:2]. */
    wr32(LCD_DBI_CTRL2, (rd32(LCD_DBI_CTRL2) & ~0x7EU) | 0x02U);
    wr32(LCD_DBI_MODE, ((rd32(LCD_DBI_MODE) >> 2) << 2) | 2U);
}

/* ---- Panel register reads (docs/LCD.md §5.4, sub_4017C5C8 case 0) -- */

int lcd_read_reg_seq(uint8_t reg, uint16_t *out, uint8_t count) {
    if (out == NULL || count == 0U) {
        return LCD_ERR_ARG;
    }
    lcd_set_preload(LCD_DBI_PRELOAD_READ0, LCD_DBI_PRELOAD_READ1);
    if (lcd_tx_begin() != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }
    lcd_ctrl2_phase(1U); /* CMD phase */
    if (lcd_push((uint32_t)reg) != LCD_OK) {
        (void)lcd_xfer_end();
        return LCD_ERR_TIMEOUT;
    }
    if (lcd_xfer_end() != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }

    /* Single multi-byte RX burst (sub_4017C488(1, 2, count, 0)):
     * keeps CTRL.bit0 asserted across all `count` bytes so ILI9341 does
     * not drop CS# after the dummy byte k=0. */
    lcd_ctrl2_phase(0U); /* DATA phase */
    if (lcd_fifo_configure(LCD_DBI_DIR_RX, 2U) != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }
    wr32(LCD_DBI_CTRL, ((rd32(LCD_DBI_CTRL) >> 1) << 1) | 1U);
    wr32(LCD_DBI_LEN, (2U * (uint32_t)count) - 1U);
    mmio_barrier();

    for (uint8_t k = 0U; k < count; k++) {
        uint32_t ready = 0U;
        for (uint32_t i = 0U; i < LCD_SPIN_RX; i++) {
            if ((rd32(LCD_DBI_RX_STATUS) & 0xFU) != 0U) {
                ready = 1U;
                break;
            }
        }
        if (!ready) {
            uint32_t rxs = rd32(LCD_DBI_RX_STATUS);
            uint32_t st  = rd32(LCD_DBI_STATUS);
            (void)lcd_xfer_end();
            klog_err("[LCD] read_reg(%x)[%u]: rx timeout rxs=%x st=%x\n",
                     (unsigned)reg, (unsigned)k, (unsigned)rxs, (unsigned)st);
            return LCD_ERR_TIMEOUT;
        }
        uint32_t raw = rd32(LCD_DBI_RX_DATA);
        if ((raw & 0xFFFF0000U) != 0U) {
            klog_dbg("[LCD] read_reg(%x)[%u] raw32=%x\n",
                     (unsigned)reg, (unsigned)k, (unsigned)raw);
        }
        out[k] = (uint16_t)(raw & 0xFFFFU);
    }
    if (lcd_xfer_end() != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }
    return LCD_OK;
}

int lcd_read_reg(uint8_t reg, uint16_t *out) {
    return lcd_read_reg_seq(reg, out, 1U);
}

uint16_t lcd_read_id(void) {
    /* Vendor sub_4015CAC4 -> sub_4015F134 reads reg 0x09 twice: first word
     * is the MIPI DBI dummy/first phase, second word is RDDST[31:24]
     * (expected 0x84 once seq A has run SLPOUT + MADCTL + DISPON). */
    uint16_t buf[2] = { 0xFFFFU, 0xFFFFU };
    if (lcd_read_reg_seq((uint8_t)LCD_ID_REG, buf, 2U) != LCD_OK) {
        return 0xFFFFU;
    }
    klog_dbg("[LCD] read_reg(09): b0=%x b1=%x (expect %x post-seqA)\n",
             (unsigned)buf[0], (unsigned)buf[1], (unsigned)LCD_ID_EXPECTED);
    if (CATFISHOS_DEBUG) {
        log_flush_sync(200000U);
    }
    if (buf[1] == LCD_ID_EXPECTED) {
        return buf[1];
    }
    if (buf[0] == LCD_ID_EXPECTED) {
        return buf[0];
    }
    return buf[1];
}

/* ---- Compact panel init sequences (sub_4017C5C8 case 2) -----------
 * Encoding:
 *   0xFF, <delay_ms>                    -> end active TX burst, delay ms
 *   <cmd>, <n_args>, <a0..a_{n-1}>      -> CMD phase + n_args DATA bytes */

/* Exact SMD ('H', 0x48) seq A (101 records -> 133 B) from VA 0x6348BDF0. */
static const uint8_t s_seq_a_smd[] = {
    0xffU, 0x01U, 0xffU, 0x0aU, 0xffU, 0x28U, 0xffU, 0x28U, 0xffU, 0x28U, 0xcfU, 0x03U, 0x00U, 0xe3U, 0xf0U, 0xedU,
    0x04U, 0x64U, 0x03U, 0x12U, 0x81U, 0xcbU, 0x05U, 0x39U, 0x2cU, 0x00U, 0x34U, 0x06U, 0xf7U, 0x01U, 0x20U, 0xeaU,
    0x02U, 0x00U, 0x00U, 0xc0U, 0x01U, 0x1bU, 0xc1U, 0x01U, 0x11U, 0xc5U, 0x02U, 0x22U, 0x3dU, 0xc7U, 0x01U, 0x00U,
    0xe8U, 0x03U, 0x85U, 0x00U, 0x78U, 0x35U, 0x01U, 0x00U, 0x36U, 0x01U, 0x08U, 0x3aU, 0x01U, 0x05U, 0xb1U, 0x02U,
    0x00U, 0x17U, 0xb5U, 0x04U, 0x02U, 0x02U, 0x0aU, 0x14U, 0xb6U, 0x02U, 0x0aU, 0xd2U, 0xf6U, 0x03U, 0x01U, 0x30U,
    0x00U, 0xf2U, 0x01U, 0x02U, 0x26U, 0x01U, 0x01U, 0xe0U, 0x0fU, 0x0fU, 0x25U, 0x20U, 0x0cU, 0x0eU, 0x07U, 0x52U,
    0xa4U, 0x47U, 0x09U, 0x16U, 0x07U, 0x1fU, 0x0fU, 0x00U, 0xe1U, 0x0fU, 0x00U, 0x1aU, 0x1eU, 0x03U, 0x0dU, 0x05U,
    0x30U, 0x62U, 0x41U, 0x05U, 0x0eU, 0x08U, 0x20U, 0x30U, 0x0fU, 0x11U, 0x00U, 0xffU, 0x28U, 0xffU, 0x28U, 0xffU,
    0x28U, 0x29U, 0x00U, 0xffU, 0x28U,
};

/* Exact BOE ('J', 0x4A) seq A (170 records -> 199 B) from VA 0x6348B4F4. */
static const uint8_t s_seq_a_boe[] = {
    0xffU, 0x01U, 0xffU, 0x0aU, 0xffU, 0x28U, 0xcfU, 0x03U, 0x00U, 0xfbU, 0x30U, 0xedU, 0x04U, 0x64U, 0x03U, 0x12U,
    0x81U, 0xe8U, 0x03U, 0x85U, 0x00U, 0x60U, 0xcbU, 0x05U, 0x39U, 0x2cU, 0x00U, 0x34U, 0x02U, 0xf7U, 0x01U, 0x20U,
    0xeaU, 0x02U, 0x00U, 0x00U, 0xc0U, 0x01U, 0x15U, 0xc1U, 0x01U, 0x12U, 0xc5U, 0x02U, 0x1fU, 0x4cU, 0xb1U, 0x02U,
    0x00U, 0x19U, 0xb6U, 0x02U, 0x0aU, 0xc2U, 0x36U, 0x01U, 0x08U, 0x3aU, 0x01U, 0x55U, 0xb4U, 0x01U, 0x00U, 0xf2U,
    0x01U, 0x03U, 0x26U, 0x01U, 0x01U, 0xe0U, 0x0fU, 0x0aU, 0x12U, 0x17U, 0x05U, 0x0cU, 0x07U, 0x43U, 0x88U, 0x34U,
    0x07U, 0x0eU, 0x02U, 0x0dU, 0x0bU, 0x0bU, 0xe1U, 0x0fU, 0x05U, 0x19U, 0x23U, 0x01U, 0x10U, 0x07U, 0x34U, 0x47U,
    0x45U, 0x04U, 0x09U, 0x0dU, 0x30U, 0x33U, 0x0fU, 0xe2U, 0x10U, 0x00U, 0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x8aU,
    0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x8aU, 0x00U, 0xe3U, 0x40U, 0x00U, 0x00U, 0x00U, 0x00U, 0x48U,
    0x48U, 0x48U, 0x49U, 0x4bU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x4aU, 0x49U, 0x49U,
    0x48U, 0x48U, 0x48U, 0x48U, 0x48U, 0x48U, 0x48U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U,
    0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U,
    0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x47U, 0x00U, 0x00U, 0x00U, 0x00U, 0x11U, 0x00U, 0xffU, 0x28U, 0xffU,
    0x28U, 0xffU, 0x28U, 0x29U, 0x00U, 0xffU, 0x28U,
};

static int lcd_write_seq(const uint8_t *seq, uint32_t len) {
    if (seq == NULL || len == 0U) {
        return LCD_ERR_ARG;
    }
    lcd_set_preload(LCD_DBI_PRELOAD_WRITE0, LCD_DBI_PRELOAD_WRITE1);
    int active = 0;

    uint32_t i = 0U;
    while (i + 1U < len) {
        uint8_t cmd = seq[i++];
        uint8_t val = seq[i++];
        if (cmd == 0xFFU) {
            if (active) {
                if (lcd_xfer_end() != LCD_OK) {
                    return LCD_ERR_TIMEOUT;
                }
                active = 0;
            }
            platform_mdelay((uint32_t)val);
            continue;
        }
        if ((uint32_t)val > len - i) {
            if (active) {
                (void)lcd_xfer_end();
            }
            return LCD_ERR_ARG;
        }
        if (!active) {
            if (lcd_tx_begin() != LCD_OK) {
                return LCD_ERR_TIMEOUT;
            }
            active = 1;
        }
        lcd_ctrl2_phase(1U);
        if (lcd_push((uint32_t)cmd) != LCD_OK) {
            (void)lcd_xfer_end();
            return LCD_ERR_TIMEOUT;
        }
        if (val > 0U) {
            lcd_ctrl2_phase(0U);
            for (uint8_t k = 0U; k < val; k++) {
                if (lcd_push((uint32_t)seq[i++]) != LCD_OK) {
                    (void)lcd_xfer_end();
                    return LCD_ERR_TIMEOUT;
                }
            }
        }
    }
    if (i != len) {
        if (active) {
            (void)lcd_xfer_end();
        }
        return LCD_ERR_ARG;
    }
    return active ? lcd_xfer_end() : LCD_OK;
}

int lcd_write_reg(uint8_t reg, const uint8_t *params, uint16_t len) {
    if (len > 0U && params == NULL) {
        return LCD_ERR_ARG;
    }
    lcd_set_preload(LCD_DBI_PRELOAD_WRITE0, LCD_DBI_PRELOAD_WRITE1);
    if (lcd_tx_begin() != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }
    lcd_ctrl2_phase(1U);
    if (lcd_push((uint32_t)reg) != LCD_OK) {
        (void)lcd_xfer_end();
        return LCD_ERR_TIMEOUT;
    }
    if (len > 0U) {
        lcd_ctrl2_phase(0U);
        for (uint16_t i = 0U; i < len; i++) {
            if (lcd_push((uint32_t)params[i]) != LCD_OK) {
                (void)lcd_xfer_end();
                return LCD_ERR_TIMEOUT;
            }
        }
    }
    return lcd_xfer_end();
}

int lcd_write_cmd(uint8_t cmd) {
    return lcd_write_reg(cmd, NULL, 0U);
}

int lcd_write_data8(uint8_t val) {
    lcd_set_preload(LCD_DBI_PRELOAD_WRITE0, LCD_DBI_PRELOAD_WRITE1);
    if (lcd_tx_begin() != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }
    lcd_ctrl2_phase(0U);
    if (lcd_push((uint32_t)val) != LCD_OK) {
        (void)lcd_xfer_end();
        return LCD_ERR_TIMEOUT;
    }
    return lcd_xfer_end();
}

/* ---- Windowing, pixel streaming and framebuffer -------------------- */

#define LCD_MAX_DIRTY_BANDS 3U
#define LCD_DIRTY_MERGE_GAP 16U
#define LCD_DIRTY_FULL_ROWS 208U /* collapse >=65% dirty rows to 1 full blit */

struct lcd_dirty_band {
    uint16_t y0;
    uint16_t y1;
};

/* Hardware-verified datasheet-safe DMA pixel preload at 78 MHz:
 * 0x00010500 / 0x02010401 yields 12.0 ms full frame (83 FPS, ~78.3 ns/byte
 * > ILI9341 tWC >= 66 ns, and R[13]=2 = 25.6 ns > tWRL/tWRH >= 15 ns), while
 * command/init PIO sequences keep conservative WRITE0/1. */
#define LCD_DBI_PRELOAD_DMA0 0x00010500U
#define LCD_DBI_PRELOAD_DMA1 0x02010401U

static uint16_t *s_framebuffer;
static uint16_t  s_line_buf[LCD_WIDTH] __attribute__((aligned(32)));
static struct lcd_dirty_band s_dirty_bands[LCD_MAX_DIRTY_BANDS];
static uint8_t   s_dirty_count;
static int       s_panel_sleeping;

void lcd_attach_framebuffer(uint16_t *fb) {
    s_framebuffer = fb;
    s_dirty_count = 0U;
}

uint16_t *lcd_framebuffer(void) {
    return s_framebuffer;
}

void lcd_mark_dirty(uint16_t y0, uint16_t y1) {
    if (y1 > LCD_HEIGHT) {
        y1 = LCD_HEIGHT;
    }
    if (y0 >= y1) {
        return;
    }

    uint8_t keep = 0U;
    for (uint8_t i = 0U; i < s_dirty_count; i++) {
        struct lcd_dirty_band b = s_dirty_bands[i];
        if ((uint32_t)y0 <= (uint32_t)b.y1 + LCD_DIRTY_MERGE_GAP &&
            (uint32_t)b.y0 <= (uint32_t)y1 + LCD_DIRTY_MERGE_GAP) {
            if (b.y0 < y0) {
                y0 = b.y0;
            }
            if (b.y1 > y1) {
                y1 = b.y1;
            }
        } else {
            s_dirty_bands[keep++] = b;
        }
    }

    struct lcd_dirty_band tmp[LCD_MAX_DIRTY_BANDS + 1U];
    uint8_t n = 0U;
    int inserted = 0;
    for (uint8_t i = 0U; i < keep; i++) {
        if (!inserted && y0 < s_dirty_bands[i].y0) {
            tmp[n++] = (struct lcd_dirty_band){ y0, y1 };
            inserted = 1;
        }
        tmp[n++] = s_dirty_bands[i];
    }
    if (!inserted) {
        tmp[n++] = (struct lcd_dirty_band){ y0, y1 };
    }

    while (n > LCD_MAX_DIRTY_BANDS) {
        uint8_t best = 0U;
        uint16_t best_gap = (uint16_t)(tmp[1].y0 - tmp[0].y1);
        for (uint8_t i = 1U; (uint8_t)(i + 1U) < n; i++) {
            uint16_t gap = (uint16_t)(tmp[i + 1U].y0 - tmp[i].y1);
            if (gap < best_gap) {
                best_gap = gap;
                best = i;
            }
        }
        tmp[best].y1 = tmp[best + 1U].y1;
        for (uint8_t i = (uint8_t)(best + 1U); (uint8_t)(i + 1U) < n; i++) {
            tmp[i] = tmp[i + 1U];
        }
        n--;
    }

    uint32_t rows = 0U;
    for (uint8_t i = 0U; i < n; i++) {
        rows += (uint32_t)(tmp[i].y1 - tmp[i].y0);
    }
    if (rows >= LCD_DIRTY_FULL_ROWS) {
        s_dirty_bands[0] = (struct lcd_dirty_band){ 0U, LCD_HEIGHT };
        s_dirty_count = 1U;
        return;
    }
    for (uint8_t i = 0U; i < n; i++) {
        s_dirty_bands[i] = tmp[i];
    }
    s_dirty_count = n;
}

int lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    if (x0 > x1 || y0 > y1 || x1 >= LCD_WIDTH || y1 >= LCD_HEIGHT) {
        return LCD_ERR_ARG;
    }
    /* Match vendor seq F: CASET(0x2A), PASET(0x2B), RAMWR(0x2C). */
    const uint8_t caset[4] = {
        (uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xFFU),
        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFFU),
    };
    const uint8_t paset[4] = {
        (uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xFFU),
        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFFU),
    };
    int rc = lcd_write_reg(0x2AU, caset, 4U);
    if (rc != LCD_OK) {
        return rc;
    }
    rc = lcd_write_reg(0x2BU, paset, 4U);
    if (rc != LCD_OK) {
        return rc;
    }
    return lcd_write_cmd(0x2CU);
}

static int lcd_dma_blit_impl(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             const uint16_t *src_base, uint16_t stride_px,
                             uint16_t src_x0, uint16_t src_y0);

int lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565) {
    if (w == 0U || h == 0U ||
        (uint32_t)x + (uint32_t)w > LCD_WIDTH ||
        (uint32_t)y + (uint32_t)h > LCD_HEIGHT) {
        return LCD_ERR_ARG;
    }
    if (s_framebuffer != NULL) {
        for (uint16_t row = 0U; row < h; row++) {
            uint16_t *dst = s_framebuffer + ((uint32_t)(y + row) * LCD_WIDTH) + x;
            for (uint16_t col = 0U; col < w; col++) {
                dst[col] = rgb565;
            }
        }
        return lcd_dma_blit_impl(x, y, w, h, s_framebuffer, LCD_WIDTH, x, y);
    }
    for (uint16_t col = 0U; col < w; col++) {
        s_line_buf[col] = rgb565;
    }
    for (uint16_t row = 0U; row < h; row++) {
        int rc = lcd_dma_blit_impl(x, (uint16_t)(y + row), w, 1U, s_line_buf, w, 0U, 0U);
        if (rc != LCD_OK) {
            return rc;
        }
    }
    return LCD_OK;
}

int lcd_fill(uint16_t rgb565) {
    return lcd_fill_rect(0U, 0U, LCD_WIDTH, LCD_HEIGHT, rgb565);
}

static int gra_exec_cmd(const uint32_t *words, uint32_t count) {
    uint32_t ctrl = rd32(LCD_DBI_GRA_CTRL) & ~(1U << 9);
    if (s_dcc_irq_enabled != 0 && s_dma_wait_fn != NULL) {
        ctrl |= (1U << 10);
    } else {
        ctrl &= ~(1U << 10);
    }
    wr32(LCD_DBI_GRA_CTRL, ctrl);
    mmio_barrier();
    for (uint32_t i = 0U; i < count; i++) {
        if (lcd_push32(words[i]) != LCD_OK) {
            return LCD_ERR_TIMEOUT;
        }
    }
    if (lcd_push32(0x13U) != LCD_OK) { /* GRA commit opcode (sub_4017B860) */
        return LCD_ERR_TIMEOUT;
    }
    wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) | (1U << 9));
    mmio_barrier();

    int ok = 0;
    for (uint32_t i = 0U; i < LCD_SPIN_DMA; i++) {
        if ((rd32(LCD_DBI_GRA_STAT) & (1U << 9)) != 0U) {
            ok = 1;
            break;
        }
    }
    wr32(LCD_DBI_GRA_CLR, rd32(LCD_DBI_GRA_CLR) | (1U << 9));
    if (!ok) {
        wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) & ~(1U << 10));
    }
    mmio_barrier();
    return ok ? LCD_OK : LCD_ERR_TIMEOUT;
}

static int gra_write_reg(uint8_t reg_idx, uint32_t value) {
    uint32_t words[2] = {
        ((uint32_t)reg_idx << 8) | 0x14U,
        value
    };
    return gra_exec_cmd(words, 2U);
}

static int lcd_dma_blit_impl(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             const uint16_t *src_base, uint16_t stride_px,
                             uint16_t src_x0, uint16_t src_y0) {
    if (s_panel_sleeping != 0) {
        return LCD_ERR_SLEEPING;
    }
    uintptr_t phys = (uintptr_t)src_base;
    if (src_base == NULL || (phys & 3U) != 0U || phys < 0x60000000U ||
        phys >= 0x64000000U ||
        w == 0U || h == 0U || stride_px < (uint16_t)(src_x0 + w) ||
        (uint32_t)x + (uint32_t)w > LCD_WIDTH ||
        (uint32_t)y + (uint32_t)h > LCD_HEIGHT) {
        return LCD_ERR_ARG;
    }

    /* Clean cached pixel source range before handing SDRAM to GRA AHB DMA. */
    const uint16_t *dirty_start = src_base + ((uint32_t)src_y0 * stride_px);
    size_t dirty_bytes = (size_t)stride_px * (size_t)h * sizeof(uint16_t);
    dcache_clean_range(dirty_start, dirty_bytes);

    int rc = lcd_set_window(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    if (rc != LCD_OK) {
        return rc;
    }

    if (lcd_wait_not_busy(LCD_SPIN_BUSY) != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }

    /* Reconfigure DBI + GRA bridge (CODE sub_40089EC0 case 8 -> sub_4017C05C(56, 32, a3[1]=1)):
     * vendor panel tables (0x600A6D7C / 0x600A6CFC +0x34/+0x35) pass src=56 (XRGB8888,
     * 1 pixel/word from GRA), dst=32 (16-bit RGB565 on 8-bit DBI), which sets
     * CTRL2[6:4] = 3 (2 bytes/word) and programs B828 to pack 24->16 into [15:0]. */
    wr32(LCD_DBI_TIMING, ((rd32(LCD_DBI_TIMING) >> 1) << 1) | 1U);
    lcd_set_preload(LCD_DBI_PRELOAD_DMA0, LCD_DBI_PRELOAD_DMA1);
    wr32(LCD_DBI_FLAGS, 0U);
    wr32(LCD_DBI_CTRL2, (rd32(LCD_DBI_CTRL2) & ~0x71U) | (3U << 4));
    lcd_program_b828(s_b828_gra_56_32);

    rc = lcd_tx_begin();
    if (rc != LCD_OK) {
        goto restore_out;
    }
    wr32(LCD_DBI_CTRL2, rd32(LCD_DBI_CTRL2) | (1U << 7));
    wr32(LCD_DBI_IRQ_STATUS2, 0x383FU);
    wr32(LCD_DBI_IRQ_EN, (rd32(LCD_DBI_IRQ_EN) & ~0x30U) | 0x230U);
    wr32(LCD_DBI_GRA_CTRL, (rd32(LCD_DBI_GRA_CTRL) & ~0x100U) | 0x100U);
    mmio_barrier();

    /* GRA regs: 0=(bpp=2<<6 | bit5), 1=src SDRAM phys, 2=stride in pixels. */
    rc = gra_write_reg(0U, (2U << 6) | (1U << 5));
    if (rc == LCD_OK) {
        rc = gra_write_reg(1U, (uint32_t)phys & 0xFFFFFFFCU);
    }
    if (rc == LCD_OK) {
        rc = gra_write_reg(2U, (uint32_t)stride_px & 0x3FFU);
    }
    if (rc == LCD_OK) {
        uint16_t src_x1 = (uint16_t)(src_x0 + w - 1U);
        uint16_t src_y1 = (uint16_t)(src_y0 + h - 1U);
        uint32_t sched_cmd[3] = {
            0x0005FF17U, /* GRA_schedule_update (op 23, a6=0xFF, a7=5) */
            (((uint32_t)src_x0 & 0x3FFU) << 8) | (((uint32_t)src_y0 & 0x3FFU) << 20),
            (((uint32_t)src_x1 & 0x3FFU) << 8) | (((uint32_t)src_y1 & 0x3FFU) << 20),
        };
        int use_irq = (s_dcc_irq_enabled != 0 && s_dma_wait_fn != NULL) ? 1 : 0;
        if (use_irq) {
            s_dcc_frame_done = 0;
            wr32(LCD_DBI_GRA_CLR, rd32(LCD_DBI_GRA_CLR) | (1U << 10));
            wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) | (1U << 10));
            mmio_barrier();
        }
        rc = gra_exec_cmd(sched_cmd, 3U);
        if (rc == LCD_OK) {
            if (use_irq) {
                if (!s_dcc_frame_done) {
                    s_dcc_wfi_waits++;
                    s_dma_wait_fn(&s_dcc_frame_done);
                }
                wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) & ~(1U << 10));
                rc = lcd_wait_not_busy(LCD_SPIN_DMA);
            } else {
                rc = lcd_wait_not_busy(LCD_SPIN_DMA);
            }
        }
    }

restore_out:
    wr32(LCD_DBI_FLAGS, 0U);
    wr32(LCD_DBI_CTRL2, rd32(LCD_DBI_CTRL2) & ~((1U << 7) | (7U << 4)));
    wr32(LCD_DBI_GRA_CTRL, rd32(LCD_DBI_GRA_CTRL) & ~((1U << 9) | (1U << 10)));
    (void)lcd_xfer_end();
    lcd_program_b828(s_b828_default);
    wr32(LCD_DBI_IRQ_STATUS2, rd32(LCD_DBI_IRQ_STATUS));
    mmio_barrier();
    return rc;
}

int lcd_blit_rgb565(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                    const uint16_t *pixels) {
    if (pixels == NULL || w == 0U || h == 0U ||
        (uint32_t)x + (uint32_t)w > LCD_WIDTH ||
        (uint32_t)y + (uint32_t)h > LCD_HEIGHT) {
        return LCD_ERR_ARG;
    }
    if (s_framebuffer != NULL) {
        if (pixels != s_framebuffer) {
            for (uint16_t row = 0U; row < h; row++) {
                uint16_t *dst = s_framebuffer + ((uint32_t)(y + row) * LCD_WIDTH) + x;
                const uint16_t *src = pixels + ((uint32_t)row * w);
                for (uint16_t col = 0U; col < w; col++) {
                    dst[col] = src[col];
                }
            }
        }
        return lcd_dma_blit_impl(x, y, w, h, s_framebuffer, LCD_WIDTH, x, y);
    }
    if (((uintptr_t)pixels & 3U) == 0U) {
        return lcd_dma_blit_impl(x, y, w, h, pixels, w, 0U, 0U);
    }
    for (uint16_t row = 0U; row < h; row++) {
        const uint16_t *src = pixels + ((uint32_t)row * w);
        for (uint16_t col = 0U; col < w; col++) {
            s_line_buf[col] = src[col];
        }
        int rc = lcd_dma_blit_impl(x, (uint16_t)(y + row), w, 1U, s_line_buf, w, 0U, 0U);
        if (rc != LCD_OK) {
            return rc;
        }
    }
    return LCD_OK;
}

int lcd_present(void) {
    if (s_framebuffer == NULL) {
        return LCD_ERR_NOMEM;
    }
    if (s_panel_sleeping != 0 || s_dirty_count == 0U) {
        return LCD_OK;
    }
    struct lcd_dirty_band bands[LCD_MAX_DIRTY_BANDS];
    uint8_t count = s_dirty_count;
    for (uint8_t i = 0U; i < count; i++) {
        bands[i] = s_dirty_bands[i];
    }
    s_dirty_count = 0U;
    for (uint8_t i = 0U; i < count; i++) {
        uint16_t y0 = bands[i].y0;
        uint16_t h = (uint16_t)(bands[i].y1 - y0);
        int rc = lcd_dma_blit_impl(0U, y0, LCD_WIDTH, h,
                                   s_framebuffer, LCD_WIDTH, 0U, y0);
        if (rc != LCD_OK) {
            /* Re-queue any unblitted bands so they are never silently dropped. */
            for (uint8_t j = i; j < count; j++) {
                lcd_mark_dirty(bands[j].y0, bands[j].y1);
            }
            return rc;
        }
    }
    return LCD_OK;
}

int lcd_present_full(void) {
    lcd_mark_dirty(0U, LCD_HEIGHT);
    return lcd_present();
}

int lcd_display_on(int on) {
    /* Vendor seq B = {0x28} (DISPOFF), runtime on = {0x29} (DISPON). */
    return lcd_write_cmd(on ? 0x29U : 0x28U);
}

int lcd_sleep(int sleep) {
    /* Vendor seq C = {0x10, delay 120ms}, wake = {0x11, delay 120ms}. */
    int rc = lcd_write_cmd(sleep ? 0x10U : 0x11U);
    if (rc != LCD_OK) {
        return rc;
    }
    platform_mdelay(120U);
    s_panel_sleeping = (sleep != 0) ? 1 : 0;
    return LCD_OK;
}

/* Backlight control: PCL 0x84 -> CGU array idx 62 (0xE4800118).
 * Verified in CODE sub_40052938 / sub_400529D4 / sub_40118220 & 0x6348C564:
 *   m0 = 0x4500 (output LOW), bit9 (0x200) = output data (0x4700 = HIGH).
 * 1-wire pulse-dimming boost IC: threshold/pulse table 0x6349E494. */
#define LCD_BL_PCL_REG      PCL_REG(62U)
#define LCD_BL_PCL_LOW      0x4500U
#define LCD_BL_PCL_HIGH     0x4700U

static uint8_t lcd_bl_pulses_for_pct(uint8_t percent) {
    if (percent == 0U) {
        return 0U;
    }
    if (percent >= 100U) {
        return 7U;
    }
    if (percent >= 80U) {
        return 12U;
    }
    if (percent >= 60U) {
        return 17U;
    }
    if (percent >= 40U) {
        return 24U;
    }
    return 31U;
}

int lcd_set_backlight(uint8_t percent) {
    static uint8_t s_bl_pulses = 0U;
    static uint8_t s_nobat_logged = 0U;
    uint32_t before = rd32(LCD_BL_PCL_REG);
    uint8_t pulses = lcd_bl_pulses_for_pct(percent);
    int bat_ok = (s_battery_fn != NULL) ? s_battery_fn() : 0;

    if (pulses > 0U && !bat_ok) {
        wr32(LCD_BL_PCL_REG, LCD_BL_PCL_LOW);
        mmio_barrier();
        s_bl_pulses = 0U;
        if (s_nobat_logged == 0U) {
            s_nobat_logged = 1U;
            klog_err("[LCD] backlight blocked: no battery\n");
        }
        return LCD_ERR_NO_BATTERY;
    }
    s_nobat_logged = 0U;

    if (pulses == 0U) {
        wr32(LCD_BL_PCL_REG, LCD_BL_PCL_LOW);
        mmio_barrier();
        platform_mdelay(3U);
        s_bl_pulses = 0U;
        klog_dbg("[LCD] backlight: off pcl84=%x->%x\n",
                 (unsigned)before, (unsigned)rd32(LCD_BL_PCL_REG));
        return LCD_OK;
    }

    if (s_bl_pulses != pulses || (before & LCD_BL_PCL_HIGH) != LCD_BL_PCL_HIGH) {
        /* Reset single-wire controller with >=2ms LOW, then mask IRQs only for
         * the ~62 us pulse burst so preemption/IRQs cannot exceed the 2ms reset
         * threshold or vary with 26/208 MHz DVFS. */
        wr32(LCD_BL_PCL_REG, LCD_BL_PCL_LOW);
        mmio_barrier();
        platform_mdelay(3U);

        uint32_t flags = irq_save();
        for (uint8_t i = 0U; i < pulses; i++) {
            wr32(LCD_BL_PCL_REG, LCD_BL_PCL_LOW);
            mmio_barrier();
            platform_udelay(1U);
            wr32(LCD_BL_PCL_REG, LCD_BL_PCL_HIGH);
            mmio_barrier();
            platform_udelay(1U);
        }
        irq_restore(flags);
        platform_mdelay(1U);
        s_bl_pulses = pulses;
    }

    klog_dbg("[LCD] backlight: on pct=%u pulses=%u pcl84=%x->%x\n",
             (unsigned)percent, (unsigned)pulses,
             (unsigned)before, (unsigned)rd32(LCD_BL_PCL_REG));
    return LCD_OK;
}

/* ---- Orchestration ------------------------------------------------- */

int lcd_init_panel(enum lcd_panel_variant variant) {
    const char *panel_name = (variant == LCD_PANEL_VARIANT_BOE) ? "BOE" : "SMD";
    s_panel_sleeping = 0;

    if (lcd_clocks_enable() != LCD_OK) {
        klog_err("[LCD] lcd_init: stopped at clocks\n");
        return LCD_ERR_TIMEOUT;
    }
    if (lcd_dbi_device_init() != LCD_OK) {
        klog_err("[LCD] lcd_init: stopped at device_init\n");
        return LCD_ERR_WRITE_REJECTED;
    }
    if (lcd_reset_pulse() != LCD_OK) {
        klog_err("[LCD] lcd_init: stopped at reset\n");
        return LCD_ERR_TIMEOUT;
    }

    int seq_rc = (variant == LCD_PANEL_VARIANT_BOE)
               ? lcd_write_seq(s_seq_a_boe, (uint32_t)sizeof(s_seq_a_boe))
               : lcd_write_seq(s_seq_a_smd, (uint32_t)sizeof(s_seq_a_smd));
    if (seq_rc != LCD_OK) {
        klog_err("[LCD] seq A failed rc=%d\n", seq_rc);
        return seq_rc;
    }

    uint16_t id = lcd_read_id();
    if (id != LCD_ID_EXPECTED) {
        klog_dbg("[LCD] ESD check post-seqA: got %x want %x (continuing)\n",
                 (unsigned)id, (unsigned)LCD_ID_EXPECTED);
    } else {
        klog_dbg("[LCD] ESD check OK (%x) - panel active\n", (unsigned)id);
    }
    (void)id;

    int clr_rc = lcd_fill(0x0000U);
    if (clr_rc != LCD_OK) {
        klog_err("[LCD] clear failed rc=%d\n", clr_rc);
        return clr_rc;
    }

    uint32_t bl_pct = 0U;
#if LCD_SKIP_BACKLIGHT
    klog_info("[LCD] backlight skipped (LCD_SKIP_BACKLIGHT=1)\n");
#else
    if (lcd_set_backlight(100U) == LCD_OK) {
        bl_pct = 100U;
    }
#endif

    /* Enable 78 MHz PLL5 (SCU+0x10C0[12:11]=2) only after DBI/GRA/CGU init and
     * initial GRAM clear at 26 MHz; enabling it before mode0/GRA wedges dbi_c0=0. */
    (void)mmio_rmw32(LCD_SCU_PLL_CTRL, 0U, LCD_SCU_PLL5_EN_BITS);
    klog_info("[LCD] ready (%s, bl=%u%%)\n", panel_name, (unsigned)bl_pct);
    return LCD_OK;
}

int lcd_init(void) {
    return lcd_init_panel(LCD_PANEL_BOE_DEFAULT ? LCD_PANEL_VARIANT_BOE
                                                : LCD_PANEL_VARIANT_SMD);
}
