/*
 * lcd_dma.c - Framebuffer dirty-band tracking and GRA/DCC hardware DMA blit.
 */
#include "lcd_priv.h"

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
static volatile uint8_t s_presenting;
int              lcd_priv_panel_sleeping;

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

    uint32_t flags = irq_save();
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
        irq_restore(flags);
        return;
    }
    for (uint8_t i = 0U; i < n; i++) {
        s_dirty_bands[i] = tmp[i];
    }
    s_dirty_count = n;
    irq_restore(flags);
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

static int gra_exec_cmd(const uint32_t *words, uint32_t count, int enable_frm_irq) {
    uint32_t set_bits = (enable_frm_irq && lcd_priv_dcc_irq_enabled != 0 && lcd_priv_dma_wait_fn != NULL)
                        ? (1U << 10) : 0U;
    (void)mmio_rmw32(LCD_DBI_GRA_CTRL, (1U << 9) | (1U << 10), set_bits);
    for (uint32_t i = 0U; i < count; i++) {
        if (lcd_priv_push32(words[i]) != LCD_OK) {
            return LCD_ERR_TIMEOUT;
        }
    }
    if (lcd_priv_push32(0x13U) != LCD_OK) { /* GRA commit opcode (sub_4017B860) */
        return LCD_ERR_TIMEOUT;
    }
    (void)mmio_rmw32(LCD_DBI_GRA_CTRL, 0U, 1U << 9);

    int ok = 0;
    for (uint32_t i = 0U; i < LCD_SPIN_DMA; i++) {
        if ((rd32(LCD_DBI_GRA_STAT) & (1U << 9)) != 0U) {
            ok = 1;
            break;
        }
    }
    (void)mmio_rmw32(LCD_DBI_GRA_CLR, 0U, 1U << 9);
    if (!ok) {
        (void)mmio_rmw32(LCD_DBI_GRA_CTRL, 1U << 10, 0U);
    }
    return ok ? LCD_OK : LCD_ERR_TIMEOUT;
}

static int gra_write_reg(uint8_t reg_idx, uint32_t value) {
    uint32_t words[2] = {
        ((uint32_t)reg_idx << 8) | 0x14U,
        value
    };
    return gra_exec_cmd(words, 2U, 0);
}

static int lcd_dma_blit_impl(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             const uint16_t *src_base, uint16_t stride_px,
                             uint16_t src_x0, uint16_t src_y0) {
    if (lcd_priv_panel_sleeping != 0) {
        return LCD_ERR_SLEEPING;
    }
    uintptr_t phys = (uintptr_t)src_base;
    if (src_base == NULL || (phys & 3U) != 0U || phys < 0x60000000U ||
        phys >= 0x64000000U ||
        w == 0U || h == 0U || (uint32_t)stride_px < (uint32_t)src_x0 + (uint32_t)w ||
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

    if (lcd_priv_wait_not_busy(LCD_SPIN_BUSY) != LCD_OK) {
        return LCD_ERR_TIMEOUT;
    }

    /* Reconfigure DBI + GRA bridge (CODE sub_40089EC0 case 8 -> sub_4017C05C(56, 32, a3[1]=1)):
     * vendor panel tables (0x600A6D7C / 0x600A6CFC +0x34/+0x35) pass src=56 (XRGB8888,
     * 1 pixel/word from GRA), dst=32 (16-bit RGB565 on 8-bit DBI), which sets
     * CTRL2[6:4] = 3 (2 bytes/word) and programs B828 to pack 24->16 into [15:0]. */
    wr32(LCD_DBI_TIMING, ((rd32(LCD_DBI_TIMING) >> 1) << 1) | 1U);
    lcd_priv_set_preload(LCD_DBI_PRELOAD_DMA0, LCD_DBI_PRELOAD_DMA1);
    wr32(LCD_DBI_FLAGS, 0U);
    wr32(LCD_DBI_CTRL2, (rd32(LCD_DBI_CTRL2) & ~0x71U) | (3U << 4));
    lcd_priv_program_b828(lcd_priv_b828_gra_56_32);

    rc = lcd_priv_tx_begin();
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
        int use_irq = (lcd_priv_dcc_irq_enabled != 0 && lcd_priv_dma_wait_fn != NULL) ? 1 : 0;
        if (use_irq) {
            lcd_priv_dcc_frame_done = 0;
            (void)mmio_rmw32(LCD_DBI_GRA_CLR, 0U, 1U << 10);
            (void)mmio_rmw32(LCD_DBI_GRA_CTRL, 0U, 1U << 10);
        }
        rc = gra_exec_cmd(sched_cmd, 3U, use_irq);
        if (rc == LCD_OK) {
            if (use_irq) {
                if (!lcd_priv_dcc_frame_done) {
                    lcd_priv_dcc_wfi_waits++;
                    lcd_priv_dma_wait_fn(&lcd_priv_dcc_frame_done);
                }
                (void)mmio_rmw32(LCD_DBI_GRA_CTRL, 1U << 10, 0U);
                rc = lcd_priv_wait_not_busy(LCD_SPIN_DMA);
            } else {
                rc = lcd_priv_wait_not_busy(LCD_SPIN_DMA);
            }
        }
    }

restore_out:
    wr32(LCD_DBI_FLAGS, 0U);
    wr32(LCD_DBI_CTRL2, rd32(LCD_DBI_CTRL2) & ~((1U << 7) | (7U << 4)));
    (void)mmio_rmw32(LCD_DBI_GRA_CTRL, (1U << 9) | (1U << 10), 0U);
    (void)lcd_priv_xfer_end();
    lcd_priv_program_b828(lcd_priv_b828_default);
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
    if (((uintptr_t)pixels & 3U) == 0U && ((h == 1U) || ((w & 1U) == 0U))) {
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
    uint32_t flags = irq_save();
    if (lcd_priv_panel_sleeping != 0 || s_dirty_count == 0U || s_presenting != 0U) {
        irq_restore(flags);
        return LCD_OK;
    }
    s_presenting = 1U;
    struct lcd_dirty_band bands[LCD_MAX_DIRTY_BANDS];
    uint8_t count = s_dirty_count;
    for (uint8_t i = 0U; i < count; i++) {
        bands[i] = s_dirty_bands[i];
    }
    s_dirty_count = 0U;
    irq_restore(flags);

    int ret = LCD_OK;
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
            ret = rc;
            break;
        }
    }
    flags = irq_save();
    s_presenting = 0U;
    irq_restore(flags);
    return ret;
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
    /* Vendor seq C = {0x10, delay 120ms}, wake = {0x11, delay 120ms}.
     * Latch lcd_priv_panel_sleeping and wait for any in-flight present before
     * SLPIN's 120 ms wait so GRA DMA never races into a sleeping panel. */
    if (sleep != 0) {
        uint32_t flags = irq_save();
        lcd_priv_panel_sleeping = 1;
        irq_restore(flags);
        for (uint32_t i = 0U; i < 1000U && s_presenting != 0U; i++) {
            platform_udelay(50U);
        }
    }
    int rc = lcd_write_cmd(sleep ? 0x10U : 0x11U);
    if (rc != LCD_OK) {
        if (sleep != 0) {
            uint32_t flags = irq_save();
            lcd_priv_panel_sleeping = 0;
            irq_restore(flags);
        }
        return rc;
    }
    platform_mdelay(120U);
    uint32_t flags = irq_save();
    lcd_priv_panel_sleeping = (sleep != 0) ? 1 : 0;
    irq_restore(flags);
    return LCD_OK;
}

