/*
 * lcd_priv.h - Internal declarations shared between lcd.c and lcd_dma.c.
 */
#ifndef CATFISHOS_LCD_PRIV_H
#define CATFISHOS_LCD_PRIV_H

#include "lcd.h"
#include "delay.h"
#include "log.h"
#include "mmio.h"
#include <stddef.h>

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
#define LCD_DBI_B828        (LCD_DBI_BASE + 0x50U)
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

#define LCD_SPIN_BUSY       100000U
#define LCD_SPIN_RX         100000U
#define LCD_SPIN_DMA        2000000U

extern lcd_dma_wait_fn_t lcd_priv_dma_wait_fn;
extern volatile int      lcd_priv_dcc_irq_enabled;
extern volatile int      lcd_priv_dcc_frame_done;
extern volatile uint32_t lcd_priv_dcc_irq_count;
extern volatile uint32_t lcd_priv_dcc_wfi_waits;
extern int               lcd_priv_panel_sleeping;
extern const uint32_t    lcd_priv_b828_default[6];
extern const uint32_t    lcd_priv_b828_gra_56_32[6];

int  lcd_priv_wait_not_busy(uint32_t limit);
int  lcd_priv_push32(uint32_t word);
void lcd_priv_program_b828(const uint32_t words[6]);
int  lcd_priv_tx_begin(void);
int  lcd_priv_xfer_end(void);
void lcd_priv_set_preload(uint32_t p0, uint32_t p1);
void lcd_priv_dma_reset_fb(uint16_t *fb);

#endif
