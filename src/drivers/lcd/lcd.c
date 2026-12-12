/*
 * lcd.c - LCD panel (MIPI DBI 8-bit -> ILI9341) read-only bring-up probe.
 *
 * WHY READ-ONLY.  docs/BRINGUP.md records repeated hard hangs where a
 * single MMIO access to a not-yet-clocked block stopped the AHB: the CPU
 * never returned, so no software timeout helped, and the only way to
 * localise the fault was one MMIO step per run with a flushed log line
 * before and after it.  The LCD path adds two blocks whose accessibility
 * in a ram-boot context is unproven (DBI 0xE1000000 and the CGU clock
 * array at 0xE4800020).  Therefore this driver's first stage writes
 * nothing at all: it takes snapshots and stops.  Writes are added in
 * later runs, after the log of this probe has been reviewed on hardware.
 *
 * Register facts, sources and the correction of docs/LCD.md §8 are in
 * the header comment of lcd.h and in each accessor below.
 */

#include "lcd.h"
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
 * sub_4017C5C8 / sub_4017C524 / sub_4017B710 / sub_4017C404). */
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
#define LCD_DBI_IRQ_STATUS  (LCD_DBI_BASE + 0xB4U)
#define LCD_DBI_IRQ_STATUS2 (LCD_DBI_BASE + 0xB8U)

#define LCD_DBI_STATUS_BUSY (1U << 31)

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
#define LCD_CGU_ARRAY       (USB_PHY_BASE + 0x20U)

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

/* SCU pin/board registers sampled by the pin-group machinery
 * (vendor sub_400B1AA4 / sub_400B1C70 read 0xE49020A8/AC/B0/B4).
 * docs/LCD.md §9.4 asks for exactly these in the first probe run. */
#define LCD_SCU_BASE        0xE4900000U
#define LCD_SCU_ID          (LCD_SCU_BASE + 0x00U)
#define LCD_SCU_PIN0        (LCD_SCU_BASE + 0x20A8U)
#define LCD_SCU_PIN1        (LCD_SCU_BASE + 0x20ACU)
#define LCD_SCU_PIN2        (LCD_SCU_BASE + 0x20B0U)
#define LCD_SCU_PIN3        (LCD_SCU_BASE + 0x20B4U)

/* PMU/AFE pad registers.  0xE4A00220 bits[6:5] = pad function,
 * bits[8:7] = level; pin14 (LCD_RST) has function 3 (pad11).
 * Source: docs/LCD.md §8 (vendor sub_4009F408 / sub_4009F340). */
#define LCD_PMU_PAD0        (PMU_AFE_BASE + 0x220U)
#define LCD_PMU_PAD1        (PMU_AFE_BASE + 0x224U)

#define LCD_PMU_PAD0_FUNC_MASK  0x60U    /* bits[6:5] */
#define LCD_PMU_PAD0_LEVEL_MASK 0x180U   /* bits[8:7] */
#define LCD_PMU_PAD0_FUNC_PAD11 0x60U    /* function 11 = pad11 (LCD_RST) */
#define LCD_PMU_PAD0_LEVEL_HIGH 0x180U   /* 3 = released, 0 = in reset */

/* Board words in SYSRAM owned by the ROM board patch / agent context.
 * READ ONLY: docs/ARCHITECTURE.md reserves SYSRAM for the agent. */
#define LCD_BOARD_MODE_A    0x0009F604U  /* camera/panel mode word */
#define LCD_BOARD_MODE_B    0x0009F608U

/* ---- Probes --------------------------------------------------------- */

int lcd_probe_board(struct lcd_board_state *out) {
    if (out == NULL) {
        return LCD_ERR_ARG;
    }
    out->scu_id     = rd32(LCD_SCU_ID);
    out->scu_pin0   = rd32(LCD_SCU_PIN0);
    out->scu_pin1   = rd32(LCD_SCU_PIN1);
    out->scu_pin2   = rd32(LCD_SCU_PIN2);
    out->scu_pin3   = rd32(LCD_SCU_PIN3);
    out->pmu_pad0   = rd32(LCD_PMU_PAD0);
    out->pmu_pad1   = rd32(LCD_PMU_PAD1);
    out->panel_word = rd32(LCD_PANEL_WORD_ADDR);
    out->board_a    = rd32(LCD_BOARD_MODE_A);
    out->board_b    = rd32(LCD_BOARD_MODE_B);
    return LCD_OK;
}

int lcd_probe_dbi(struct lcd_dbi_state *out) {
    if (out == NULL) {
        return LCD_ERR_ARG;
    }
    out->ctrl         = rd32(LCD_DBI_CTRL);
    out->mode         = rd32(LCD_DBI_MODE);
    out->timing       = rd32(LCD_DBI_TIMING);
    out->ctrl2        = rd32(LCD_DBI_CTRL2);
    out->preload0     = rd32(LCD_DBI_PRELOAD0);
    out->preload1     = rd32(LCD_DBI_PRELOAD1);
    out->len          = rd32(LCD_DBI_LEN);
    out->status       = rd32(LCD_DBI_STATUS);
    for (uint32_t i = 0U; i < 6U; i++) {
        out->b828[i] = rd32(LCD_DBI_B828 + 4U * i);
    }
    out->flags        = rd32(LCD_DBI_FLAGS);
    out->dim          = rd32(LCD_DBI_DIM);
    out->fifo_rx_cfg  = rd32(LCD_DBI_FIFO_RX_CFG);
    out->rx_status    = rd32(LCD_DBI_RX_STATUS);
    out->fifo_tx_cfg  = rd32(LCD_DBI_FIFO_TX_CFG);
    out->tx_level     = rd32(LCD_DBI_TX_LEVEL);
    out->irq_status   = rd32(LCD_DBI_IRQ_STATUS);
    out->irq_status2  = rd32(LCD_DBI_IRQ_STATUS2);
    return LCD_OK;
}

int lcd_probe_clocks(struct lcd_clock_state *out) {
    if (out == NULL) {
        return LCD_ERR_ARG;
    }
    for (uint32_t i = 0U; i < LCD_CGU_RES_COUNT; i++) {
        out->cgu[i] = rd32(LCD_CGU_ARRAY + 4U * (uint32_t)s_cgu_res[i].idx);
    }
    return LCD_OK;
}

/* ---- Orchestrated probe -------------------------------------------- */

/* Print one board-state line.  Kept separate so the caller controls
 * exactly when the ring is flushed. */
static void lcd_log_board(const struct lcd_board_state *b) {
    klog_info("[LCD] board scu=%x pin=%x,%x,%x,%x pad=%x,%x panel=%x mode=%x,%x\n",
              (unsigned)b->scu_id,
              (unsigned)b->scu_pin0, (unsigned)b->scu_pin1,
              (unsigned)b->scu_pin2, (unsigned)b->scu_pin3,
              (unsigned)b->pmu_pad0, (unsigned)b->pmu_pad1,
              (unsigned)b->panel_word,
              (unsigned)b->board_a, (unsigned)b->board_b);
}

static void lcd_log_dbi(const struct lcd_dbi_state *d) {
    klog_info("[LCD] dbi ctrl=%x mode=%x tim=%x ctrl2=%x\n",
              (unsigned)d->ctrl, (unsigned)d->mode,
              (unsigned)d->timing, (unsigned)d->ctrl2);
    klog_info("[LCD] dbi pre=%x,%x len=%x st=%x fl=%x dim=%x\n",
              (unsigned)d->preload0, (unsigned)d->preload1,
              (unsigned)d->len, (unsigned)d->status,
              (unsigned)d->flags, (unsigned)d->dim);
    klog_info("[LCD] dbi fifo rxc=%x rxs=%x txc=%x txl=%x irq=%x,%x\n",
              (unsigned)d->fifo_rx_cfg, (unsigned)d->rx_status,
              (unsigned)d->fifo_tx_cfg, (unsigned)d->tx_level,
              (unsigned)d->irq_status, (unsigned)d->irq_status2);
    /* B828 pattern (+0x50..+0x64), docs/LCD.md §4/§9.3: vendor writes
     * these six words before every transfer; purpose unresolved.  Logged
     * so the probe also captures their reset/leftover state. */
    klog_info("[LCD] dbi b828 %x %x %x %x %x %x\n",
              (unsigned)d->b828[0], (unsigned)d->b828[1],
              (unsigned)d->b828[2], (unsigned)d->b828[3],
              (unsigned)d->b828[4], (unsigned)d->b828[5]);
}

static void lcd_log_clocks(const struct lcd_clock_state *c) {
    /* Two lines: 7 resources each, matching the vendor order in §8. */
    klog_info("[LCD] cgu %x %x %x %x %x %x %x\n",
              (unsigned)c->cgu[0], (unsigned)c->cgu[1], (unsigned)c->cgu[2],
              (unsigned)c->cgu[3], (unsigned)c->cgu[4], (unsigned)c->cgu[5],
              (unsigned)c->cgu[6]);
    klog_info("[LCD] cgu %x %x %x %x %x %x %x\n",
              (unsigned)c->cgu[7], (unsigned)c->cgu[8], (unsigned)c->cgu[9],
              (unsigned)c->cgu[10], (unsigned)c->cgu[11], (unsigned)c->cgu[12],
              (unsigned)c->cgu[13]);
}

/* Board state first: it touches only blocks already exercised by the
 * agent (SCU, PMU) plus plain SYSRAM words, so a hang here would be a
 * surprise and narrows down to those blocks. */
static int lcd_stage_board(void) {
    struct lcd_board_state b;
    klog_info("[LCD] stage board: begin\n");
    log_flush_sync(200000U);
    if (lcd_probe_board(&b) != LCD_OK) {
        return LCD_ERR_ARG;
    }
    lcd_log_board(&b);
    log_flush_sync(200000U);
    klog_info("[LCD] stage board: done\n");
    return LCD_OK;
}

/* Clocks second: the CGU array is addressed through the corrected base.
 * A hang here would confirm the block is not clocked in our context. */
static int lcd_stage_clocks(void) {
    struct lcd_clock_state c;
    klog_info("[LCD] stage clocks: begin\n");
    log_flush_sync(200000U);
    if (lcd_probe_clocks(&c) != LCD_OK) {
        return LCD_ERR_ARG;
    }
    lcd_log_clocks(&c);
    log_flush_sync(200000U);
    klog_info("[LCD] stage clocks: done\n");
    return LCD_OK;
}

/* DBI last: least proven block, highest hang risk.  Reading the RX data
 * port is deliberately avoided (it would consume FIFO contents). */
static int lcd_stage_dbi(void) {
    struct lcd_dbi_state d;
    klog_info("[LCD] stage dbi: begin\n");
    log_flush_sync(200000U);
    if (lcd_probe_dbi(&d) != LCD_OK) {
        return LCD_ERR_ARG;
    }
    lcd_log_dbi(&d);
    log_flush_sync(200000U);
    klog_info("[LCD] stage dbi: done busy=%u\n",
              (unsigned)((d.status & LCD_DBI_STATUS_BUSY) != 0U));
    return LCD_OK;
}

int lcd_bringup_probe(void) {
    klog_info("[LCD] probe start (read-only, no MMIO writes)\n");
    log_flush_sync(400000U);

    int rc = lcd_stage_board();
    if (rc != LCD_OK) {
        klog_info("[LCD] probe aborted at board stage\n");
        return rc;
    }

    rc = lcd_stage_clocks();
    if (rc != LCD_OK) {
        klog_info("[LCD] probe aborted at clocks stage\n");
        return rc;
    }

    rc = lcd_stage_dbi();
    if (rc != LCD_OK) {
        klog_info("[LCD] probe aborted at dbi stage\n");
        return rc;
    }

    klog_info("[LCD] probe done\n");
    log_flush_sync(400000U);
    return LCD_OK;
}

int lcd_init(void) {
    /* Not wired to the panel yet: this stage is a read-only probe.  The
     * write sequence (CGU clocks -> DBI device_init -> RST pulse ->
     * ID oracle reg 0x09 == 0x84 -> seq A -> CASET/PASET/RAMWR) is
     * specified in docs/LCD.md §5/§6/§10 and starts in the next run,
     * one step at a time, per docs/BRINGUP.md. */
    klog_info("[LCD] lcd_init: panel writes not implemented yet (read-only stage)\n");
    return LCD_ERR_NOT_IMPLEMENTED;
}
