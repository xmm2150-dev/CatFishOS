/*
 * lcd.h - LCD panel (MIPI DBI 8-bit -> ILI9341, 240x320 RGB565) driver.
 *
 * Implements the full MIPI DBI bring-up and GRA hardware DMA graphics path derived from
 * vendor CODE (docs/LCD.md + IDA/binary verification):
 *   - DBI block base = 0xE1000000:
 *       +0x00 CLC (module clock control; reset=0x00000003, enable=0x100 via
 *             sub_405A45FC <- sub_40085284 callback 6 <- sub_4016D154),
 *       +0x08 ID  (0xF7034301),
 *       +0x8000 TX data port, +0xC000 RX data port (sub_4017C5C8 / sub_40155F54)
 *   - SCU clock gate = 0xE49010B4 bit 6 (sub_4020A798, fallback if DISS stays 1)
 *   - CGU clock array = 0xE4800020 + 4*idx (sub_401ECEB8 + scan_019)
 *   - LCD_RST = 0xE4A00220 pin 14 pad 11 (bits[6:5]=3, bits[8:7]=0/3)
 *   - Panel init sequences seq A (SMD 101 records default; BOE 170 records),
 *     window seq F (CASET 0x2A, PASET 0x2B, RAMWR 0x2C), ESD check reg 0x09==0x84
 *
 * NOTE on SYSRAM 0x9F638: in ram-boot, 0x9F638 lies inside open_psi_ram's
 * SVC stack (< 0x0009FFF0) and reads stack noise rather than a board id
 * (BRINGUP.md 2026-12-12).  Driver defaults to SMD and supports BOE via
 * lcd_init_panel() or LCD_PANEL_BOE=1.
 *
 *   - Backlight (LCD_BL_EN) = PCL 0x84 -> CGU slot 62 (0xE4800118):
 *     1-wire pulse-dimming (sub_40052938 / sub_400529D4, hardware-verified).
 */
#ifndef CATFISHOS_LCD_H
#define CATFISHOS_LCD_H

#include <stdint.h>

#ifndef LCD_SKIP_BACKLIGHT
#define LCD_SKIP_BACKLIGHT 0
#endif

#define LCD_WIDTH          240U
#define LCD_HEIGHT         320U
#define LCD_BYTES_PER_PIX  2U                          /* RGB565 */
#define LCD_FRAMEBUFFER_BYTES (LCD_WIDTH * LCD_HEIGHT * LCD_BYTES_PER_PIX)
#define LCD_FB_ALLOC_BYTES    ((LCD_FRAMEBUFFER_BYTES + 4095U) & ~4095U)

/* Board panel-select word (SYSRAM).  The ROM board patch may write it;
 * 0 means "no override" and the vendor default is the SMD glass.
 * READ ONLY from CatFishOS: SYSRAM 0x00080000..0x000BFFFF belongs to the
 * open_psi agent (docs/ARCHITECTURE.md memory table). */
#define LCD_PANEL_WORD_ADDR 0x0009F638U
#define LCD_PANEL_SMD       0x48U   /* 'H' - descriptors +0x00 type byte */
#define LCD_PANEL_BOE       0x4AU   /* 'J' */

/* Number of CGU resources the DBI bring-up path enables (docs/LCD.md §8). */
#define LCD_CGU_RES_COUNT   14U

/* Battery-presence guard hook (injected by kernel/main.c from pmu_battery_present()).
 * Fail-safe: NULL blocks backlight so boost IC cannot trigger brown-out resets. */
typedef int (*lcd_battery_fn_t)(void);
void lcd_set_battery_check_hook(lcd_battery_fn_t fn);

/* Full panel bring-up (CGU + DBI_CLC -> DBI init -> RST -> seq A -> clear
 * -> backlight -> 78 MHz PLL5). */
#define LCD_OK                   0
#define LCD_ERR_ARG             (-1)
#define LCD_ERR_NOT_IMPLEMENTED (-2)
#define LCD_ERR_TIMEOUT         (-3)
#define LCD_ERR_ID_MISMATCH     (-4)
#define LCD_ERR_WRITE_REJECTED  (-5)
#define LCD_ERR_NOMEM           (-6)
#define LCD_ERR_NO_BATTERY      (-7)
#define LCD_ERR_SLEEPING        (-8)

enum lcd_panel_variant {
    LCD_PANEL_VARIANT_SMD = 0, /* 0x48 ('H'), 101-record seq A (vendor default) */
    LCD_PANEL_VARIANT_BOE = 1  /* 0x4A ('J'), 170-record seq A */
};

int lcd_init(void);
int lcd_init_panel(enum lcd_panel_variant variant);

/* Write-stage steps, exposed so callers or diagnostics can invoke them.
 * Each returns LCD_OK or an LCD_ERR_* code. */
int lcd_dbi_clc_enable(void);  /* 0xE1000000 +0x00 CLC enable (RMC=1, DISR=0) */
int lcd_clocks_enable(void);   /* CGU mode2 -> DBI_CLC -> CGU mode0 */
int lcd_dbi_device_init(void); /* docs/LCD.md §5.1 + B828 + TIMING */
int lcd_reset_pulse(void);     /* 0xE4A00220 pin14: assert low -> release high */
int lcd_read_reg(uint8_t reg, uint16_t *out);
int lcd_read_reg_seq(uint8_t reg, uint16_t *out, uint8_t count);
uint16_t lcd_read_id(void);    /* read panel reg 0x09 (§5.4); expect 0x84 post-init */

/* DBI control/register commands and GRA/DCC hardware DMA framebuffer blits
 * (`0xE1000000` CMD 0x14/0x17/0x13, D-cache cleaned; no PIO pixel fallback). */
int lcd_write_cmd(uint8_t cmd);
int lcd_write_data8(uint8_t val);
int lcd_write_reg(uint8_t reg, const uint8_t *params, uint16_t len);
int lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);
int lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565);
int lcd_fill(uint16_t rgb565);
int lcd_blit_rgb565(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                    const uint16_t *pixels);
int lcd_display_on(int on);
int lcd_sleep(int sleep);
/* 1-wire pulse-dimming backlight control (PCL 0x84 -> CGU idx 62 / 0xE4800118).
 * percent=0 turns backlight off; 1..100 sets brightness via 7..31 pulses,
 * refusing to fire the boost IC (returns LCD_ERR_NO_BATTERY) when no battery
 * is present to prevent USB/SoC brown-out resets. */
int lcd_set_backlight(uint8_t percent);

/* Optional SDRAM framebuffer wired by kernel/main.c (kmalloc_aligned).
 * Direct draw calls (lcd_fill_rect / lcd_fill) use line-buffered GRA DMA if
 * no framebuffer is attached, and mirror into the framebuffer when attached. */
void lcd_attach_framebuffer(uint16_t *fb);
uint16_t *lcd_framebuffer(void);
void lcd_mark_dirty(uint16_t y0, uint16_t y1);
int lcd_present(void);
int lcd_present_full(void);

typedef void (*lcd_dma_wait_fn_t)(volatile const int *done_flag);
void lcd_set_dma_wait_hook(lcd_dma_wait_fn_t fn);
void lcd_irq_enable(int on);
void lcd_dcc_frm_irq_handler(uint32_t src);
void lcd_get_dma_stats(uint32_t *irq_cnt, uint32_t *wfi_cnt, int *irq_enabled);
int  lcd_is_busy(void);

/* Expected ESD/status check: vendor {reg=0x09, expected=0x84}
 * after seq A + DISPON (docs/LCD.md §5.4, sub_4015CAC4). */
#define LCD_ID_REG        0x09U
#define LCD_ID_EXPECTED   0x84U

#endif /* CATFISHOS_LCD_H */
