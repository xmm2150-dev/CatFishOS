/*
 * lcd.h - LCD panel (MIPI DBI 8-bit -> ILI9341, 240x320) driver.
 *
 * STAGE: read-only bring-up probe.  Nothing in this stage writes to the
 * panel, its DBI controller, its clocks or its reset pin: the driver only
 * takes register snapshots.  That ordering is deliberate and follows
 * docs/BRINGUP.md ("one MMIO step per run, log before and after each"):
 * an MMIO access to an unclocked block hangs the AHB and no CPU-side
 * timeout can recover it, so the first run must not issue writes.
 *
 * Facts and their sources (docs/LCD.md, vendor CODE):
 *   - transport = MIPI DBI block at 0xE1000000, TX data port +0x8000,
 *     RX data port +0xC000          -> docs/LCD.md §1/§4 (sub_4017C5C8)
 *   - panel descriptor select word in SYSRAM 0x9F638
 *                                   -> docs/LCD.md §7 (sub_4015CA4C)
 *   - DBI clock resources are CGU entries; the CGU register array the
 *     vendor code actually touches is 0xE4800020 + 4*idx, NOT the SCU
 *     block 0xE4900000 -> verified 2026-12-12 against the IDA dump
 *     (sub_401ECEB8: literal 0xE4800000, `str r1,[r2,#32]` after
 *     `r2 = 0xE4800000 + 4*idx`) and against the hardware dump
 *     reverse_samsungstar3/dumps/mmio/scan_all/scan_019_0xE4800000_0x1000.bin
 *     (a clean 4-byte-strided array of clock words starts at +0x20).
 */
#ifndef OPEN_OS_LCD_H
#define OPEN_OS_LCD_H

#include <stdint.h>

#define LCD_WIDTH          240U
#define LCD_HEIGHT         320U
#define LCD_BYTES_PER_PIX  2U                          /* RGB565 */
#define LCD_FRAMEBUFFER_BYTES (LCD_WIDTH * LCD_HEIGHT * LCD_BYTES_PER_PIX)

/* Board panel-select word (SYSRAM).  The ROM board patch may write it;
 * 0 means "no override" and the vendor default is the SMD glass.
 * READ ONLY from open_os: SYSRAM 0x00080000..0x000BFFFF belongs to the
 * open_psi agent (docs/ARCHITECTURE.md memory table). */
#define LCD_PANEL_WORD_ADDR 0x0009F638U
#define LCD_PANEL_SMD       0x48U   /* 'H' - descriptors +0x00 type byte */
#define LCD_PANEL_BOE       0x4AU   /* 'J' */

/* Number of CGU resources the DBI bring-up path enables (docs/LCD.md §8). */
#define LCD_CGU_RES_COUNT   14U

/* Board-level pin/clock/power state around the panel. */
struct lcd_board_state {
    uint32_t scu_id;      /* SCU+0x00 : boot/module id word */
    uint32_t scu_pin0;    /* 0xE49020A8 */
    uint32_t scu_pin1;    /* 0xE49020AC */
    uint32_t scu_pin2;    /* 0xE49020B0 */
    uint32_t scu_pin3;    /* 0xE49020B4 */
    uint32_t pmu_pad0;    /* 0xE4A00220 : pin14 = LCD_RST function+level */
    uint32_t pmu_pad1;    /* 0xE4A00224 */
    uint32_t panel_word;  /* SYSRAM 0x9F638 */
    uint32_t board_a;     /* SYSRAM 0x9F604 : camera/panel mode word */
    uint32_t board_b;     /* SYSRAM 0x9F608 */
};

/* DBI controller registers (offsets from LCD_DBI_BASE, docs/LCD.md §4).
 * The two data ports (+0x8000 / +0xC000) are intentionally NOT sampled:
 * reading the RX port consumes FIFO data and would perturb the block. */
struct lcd_dbi_state {
    uint32_t ctrl;         /* +0x10 */
    uint32_t mode;         /* +0x20 */
    uint32_t timing;       /* +0x24 */
    uint32_t ctrl2;        /* +0x28 */
    uint32_t preload0;     /* +0x2C */
    uint32_t preload1;     /* +0x30 */
    uint32_t len;          /* +0x34 */
    uint32_t status;       /* +0x38 : bit31 = busy */
    uint32_t b828[6];      /* +0x50..+0x64 : 6-word pattern, purpose open */
    uint32_t flags;        /* +0x78 */
    uint32_t dim;          /* +0x7C */
    uint32_t fifo_rx_cfg;  /* +0x90 */
    uint32_t rx_status;    /* +0x9C */
    uint32_t fifo_tx_cfg;  /* +0xA0 */
    uint32_t tx_level;     /* +0xA8 */
    uint32_t irq_status;   /* +0xB4 */
    uint32_t irq_status2;  /* +0xB8 */
};

/* CGU clock words for the resources the DBI path uses. */
struct lcd_clock_state {
    uint32_t cgu[LCD_CGU_RES_COUNT]; /* 0xE4800020 + 4*idx, idx in lcd.c */
};

/* Individual snapshots.  Split so a hang is localised to one log stage. */
int lcd_probe_board(struct lcd_board_state *out);
int lcd_probe_dbi(struct lcd_dbi_state *out);
int lcd_probe_clocks(struct lcd_clock_state *out);

/* Orchestrated read-only probe: three stages, each preceded by a flushed
 * log marker, so the last printed line identifies the block that hung. */
int lcd_bringup_probe(void);

/* Full panel bring-up (clocks -> DBI init -> RST -> seq A -> RAMWR).
 * NOT IMPLEMENTED yet: this stage is read-only on purpose.  Returns
 * LCD_ERR_NOT_IMPLEMENTED and logs how to enable it. */
#define LCD_OK                  0
#define LCD_ERR_ARG            (-1)
#define LCD_ERR_NOT_IMPLEMENTED (-2)
int lcd_init(void);

#endif /* OPEN_OS_LCD_H */
