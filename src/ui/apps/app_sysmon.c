/*
 * app_sysmon.c - Live System Monitor app built on ui_page & ui_srv facade.
 */

#include "ui_kit.h"

#include <stddef.h>

#define SYSMON_FIXED_ROWS 7U

static struct ui_page         s_sys_pg;
static struct ui_thread_snap  s_sys_threads[UI_THREAD_MAX_SNAP];
static uint32_t               s_sys_nth;
static uint8_t                s_sys_init;

static void sysmon_refresh(void) {
    s_sys_nth = ui_srv_get_threads(s_sys_threads, UI_THREAD_MAX_SNAP);
    ui_list_set_count(&s_sys_pg.list, (uint16_t)(SYSMON_FIXED_ROWS + s_sys_nth));
}

static void sysmon_on_act(void *user, int hit_id) {
    (void)user;
    if (hit_id == UI_ACT_HIT_1) {
        sysmon_refresh();
        ui_request_render();
    }
}

static void sysmon_on_reset(void) {
    s_sys_init = 0U;
    ui_page_init(&s_sys_pg, "System Monitor", 1, NULL, &g_ic_menu_refresh);
    s_sys_pg.icon = &g_ic_app_sysmon;
    s_sys_pg.on_act = sysmon_on_act;
}

static void sysmon_on_enter(void) {
    if (!s_sys_init) {
        s_sys_init = 1U;
        ui_page_set_list(&s_sys_pg, UI_CONTENT_Y0, UI_H - UI_CONTENT_Y0, UI_ROW_H,
                         SYSMON_FIXED_ROWS);
    }
    ui_page_reset_hot(&s_sys_pg);
    sysmon_refresh();
}

static void sysmon_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    ui_page_begin(&s_sys_pg, ctx, ox, t->bg);

    struct ui_sys_stats st;
    ui_srv_get_stats(&st);
    char l0[48], r0[16];
    size_t pos;

    /* Row 0: CPU Load (26 MHz WFI duty cycle + calibrated clock + IRQs + sleep count) */
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, st.cpu_mhz);
    ui_fmt_str(l0, sizeof(l0), &pos, " MHz | ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.irq_total);
    ui_fmt_str(l0, sizeof(l0), &pos, " irq | slp ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.sleep_count);
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, st.cpu_load_pct);
    ui_fmt_ch(r0, sizeof(r0), &pos, '%');
    ui_draw_list_row(ctx, &s_sys_pg.list, ox, 0U, "CPU Load", l0, r0,
                     st.cpu_load_pct >= 75U, UI_ROW_PROGRESS, (int)st.cpu_load_pct);

    /* Row 1: Heap RAM */
    uint32_t tot_k = st.mm_total_bytes >> 10;
    uint32_t used_k = st.mm_used_bytes >> 10;
    int ram_pct = (tot_k > 0U) ? (int)((used_k * 100U) / tot_k) : 0;
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, used_k);
    ui_fmt_str(l0, sizeof(l0), &pos, " / ");
    ui_fmt_u32(l0, sizeof(l0), &pos, tot_k);
    ui_fmt_str(l0, sizeof(l0), &pos, " KiB | ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.mm_allocs);
    ui_fmt_str(l0, sizeof(l0), &pos, " allocs");
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, st.mm_free_bytes >> 20);
    ui_fmt_str(r0, sizeof(r0), &pos, " MiB");
    ui_draw_list_row(ctx, &s_sys_pg.list, ox, 1U, "Heap RAM Free", l0, r0, 0,
                     UI_ROW_PROGRESS, ram_pct);

    /* Row 2: Uncached DMA Pool */
    int dma_pct = (st.dma_total_bytes > 0U)
                ? (int)((st.dma_used_bytes * 100U) / st.dma_total_bytes) : 0;
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, st.dma_used_bytes >> 10);
    ui_fmt_str(l0, sizeof(l0), &pos, " / ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.dma_total_bytes >> 10);
    ui_fmt_str(l0, sizeof(l0), &pos, " KiB | Uncached");
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, st.dma_free_bytes >> 10);
    ui_fmt_str(r0, sizeof(r0), &pos, " KiB");
    ui_draw_list_row(ctx, &s_sys_pg.list, ox, 2U, "DMA Pool Free", l0, r0, 0,
                     UI_ROW_PROGRESS, dma_pct);

    /* Row 3: Display GRA DMA */
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, st.lcd_dma_irqs);
    ui_fmt_str(l0, sizeof(l0), &pos, " frm | ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.lcd_dma_wfis);
    ui_fmt_str(l0, sizeof(l0), &pos, " wfi | 83 FPS");
    ui_draw_list_row(ctx, &s_sys_pg.list, ox, 3U, "Display GRA DMA", l0,
                     st.lcd_dma_on ? "IRQ" : "POLL", st.lcd_dma_on, UI_ROW_PLAIN, 0);

    /* Row 4: Battery & PMIC */
    pos = 0U;
    if (st.battery_valid) {
        ui_fmt_u32(l0, sizeof(l0), &pos, st.battery_mv);
        ui_fmt_str(l0, sizeof(l0), &pos, " mV | ");
        ui_fmt_str(l0, sizeof(l0), &pos,
                   st.charging ? "Charging" : (st.charge_full ? "Full" : "MAX8985"));
        pos = 0U;
        ui_fmt_u32(r0, sizeof(r0), &pos, st.battery_pct);
        ui_fmt_ch(r0, sizeof(r0), &pos, '%');
        ui_draw_list_row(ctx, &s_sys_pg.list, ox, 4U, "Battery & PMIC", l0, r0,
                         st.charging, UI_ROW_PROGRESS, (int)st.battery_pct);
    } else {
        ui_fmt_str(l0, sizeof(l0), &pos,
                   st.battery_ok ? "MAX8985 PMIC (ADC pending)" : "No battery");
        ui_draw_list_row(ctx, &s_sys_pg.list, ox, 4U, "Battery & PMIC", l0,
                         st.battery_ok ? "--%" : "NONE", st.battery_ok, UI_ROW_PLAIN, 0);
    }

    /* Row 5: IPC & Timers */
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, st.ipc_sent);
    ui_fmt_str(l0, sizeof(l0), &pos, " sent | ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.wfi_idle);
    ui_fmt_str(l0, sizeof(l0), &pos, " wfi | drop ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.ipc_dropped);
    pos = 0U;
    ui_fmt_str(r0, sizeof(r0), &pos, "tmr ");
    ui_fmt_u32(r0, sizeof(r0), &pos, st.ipc_timers);
    ui_draw_list_row(ctx, &s_sys_pg.list, ox, 5U, "IPC & Scheduler", l0, r0,
                     1, UI_ROW_PLAIN, 0);

    /* Row 6: USB & Input */
    pos = 0U;
    ui_fmt_str(l0, sizeof(l0), &pos, "USB ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.dwc2_irqs);
    ui_fmt_str(l0, sizeof(l0), &pos, " | TSP ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.tsp_irq_hits);
    ui_fmt_str(l0, sizeof(l0), &pos, " | KPD ");
    ui_fmt_u32(l0, sizeof(l0), &pos, st.kpd_irq_hits);
    ui_draw_list_row(ctx, &s_sys_pg.list, ox, 6U, "USB & Input IRQs", l0,
                     st.usb_cfg ? "USB" : "BAT", st.usb_cfg, UI_ROW_PLAIN, 0);

    /* Rows 7..: Active Kernel & User Threads */
    for (uint32_t i = 0U; i < s_sys_nth; i++) {
        const char *st_s = (s_sys_threads[i].state == 1U) ? "RUN"
                         : ((s_sys_threads[i].state == 2U) ? "BLK" : "RDY");
        pos = 0U;
        ui_fmt_str(l0, sizeof(l0), &pos, "id=");
        ui_fmt_u32(l0, sizeof(l0), &pos, s_sys_threads[i].id);
        ui_fmt_str(l0, sizeof(l0), &pos, s_sys_threads[i].mode ? " SVC " : " USR ");
        ui_fmt_str(l0, sizeof(l0), &pos, st_s);
        ui_fmt_str(l0, sizeof(l0), &pos, " p");
        ui_fmt_u32(l0, sizeof(l0), &pos, s_sys_threads[i].prio);

        pos = 0U;
        ui_fmt_u32(r0, sizeof(r0), &pos, s_sys_threads[i].switches);
        ui_fmt_str(r0, sizeof(r0), &pos, " sw");
        ui_draw_list_row(ctx, &s_sys_pg.list, ox, SYSMON_FIXED_ROWS + i,
                         s_sys_threads[i].name, l0, r0,
                         s_sys_threads[i].state == 1U, UI_ROW_PLAIN, 0);
    }
    ui_page_end(&s_sys_pg, ctx, ox);
}

static int sysmon_on_input(const struct ipc_msg *msg) {
    return ui_page_handle_input(&s_sys_pg, msg);
}

static int sysmon_on_anim(uint32_t now_ms) {
    (void)now_ms;
    return ui_page_anim(&s_sys_pg);
}

static void sysmon_on_tick_1s(void) {
    sysmon_refresh();
    ui_request_render();
}

static void sysmon_w_render(struct gfx_ctx *ctx, const struct ui_rect *r,
                            uint8_t cols, uint8_t rows, int pressed) {
    const struct ui_theme *t = ui_theme_cur();
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    int16_t cx = (int16_t)(r->x + 2);
    int16_t cy = (int16_t)(r->y + 2);
    int16_t cw = (int16_t)(r->w - 4);
    int16_t ch = (int16_t)(r->h - 4);

    gfx_fill_round_rect(ctx, cx, cy, cw, ch, 4,
                        pressed ? t->accent_dark : GFX_RGB(0x00, 0x00, 0x00),
                        pressed ? 13U : 11U);
    gfx_fill_rect(ctx, cx, cy, cw, 1, t->accent);

    char hbuf[36];
    size_t pos;
    if (rows == 1U) {
        gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(cy + 6), (int16_t)(cw - 16),
                              &g_font_ui_sm, "STATUS", t->accent);
        pos = 0U;
        if (st.battery_valid) {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, "Bat ");
            ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.battery_pct);
            ui_fmt_ch(hbuf, sizeof(hbuf), &pos, '%');
            if (st.charging) {
                ui_fmt_str(hbuf, sizeof(hbuf), &pos, "+");
            }
        } else {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, st.battery_ok ? "Bat --%" : "No Bat");
        }
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, " | ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.cpu_mhz);
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, "M ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.cpu_load_pct);
        ui_fmt_ch(hbuf, sizeof(hbuf), &pos, '%');
        if (cols >= 3U) {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, " | ");
            ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.mm_free_bytes >> 20);
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, "M RAM");
        }
        gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(cy + 24), (int16_t)(cw - 16),
                              &g_font_ui_sm, hbuf, t->text_pri);
        return;
    }

    gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(cy + 7), (int16_t)(cw - 16),
                          &g_font_ui_sm, "SYSTEM STATUS", t->accent);

    uint32_t free_mb = st.mm_free_bytes >> 20;
    uint32_t tot_mb  = st.mm_total_bytes >> 20;
    pos = 0U;
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, "RAM: ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, free_mb);
    if (cols >= 3U) {
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, " / ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, tot_mb);
    }
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, " MB");
    gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(cy + 25), (int16_t)(cw - 16),
                          &g_font_ui_sm, hbuf, t->text_pri);

    int16_t bar_w = (int16_t)(cw - 16);
    gfx_fill_rect(ctx, (int16_t)(cx + 8), (int16_t)(cy + 44), bar_w, 2, t->divider);
    uint32_t tot_k = st.mm_total_bytes >> 10;
    uint32_t used_k = st.mm_used_bytes >> 10;
    int16_t used_px = (tot_k > 0U)
                    ? (int16_t)((used_k * (uint32_t)bar_w) / tot_k) : 4;
    if (used_px < 4) {
        used_px = 4;
    }
    gfx_fill_rect(ctx, (int16_t)(cx + 8), (int16_t)(cy + 44), used_px, 2, t->accent);

    pos = 0U;
    if (st.battery_valid) {
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, "Bat ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.battery_pct);
        ui_fmt_ch(hbuf, sizeof(hbuf), &pos, '%');
        if (st.charging) {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, " Chg");
        } else if (st.charge_full) {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, " Full");
        }
    } else {
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, st.battery_ok ? "Bat --%" : "No Bat");
    }
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, " | ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.cpu_mhz);
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, "M ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.cpu_load_pct);
    ui_fmt_ch(hbuf, sizeof(hbuf), &pos, '%');
    gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(cy + 56), (int16_t)(cw - 16),
                          &g_font_ui_sm, hbuf, t->text_sec);

    if (ch >= 88) {
        pos = 0U;
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, "IRQs ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.irq_total);
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, " | Up ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.uptime_ms / 1000U);
        ui_fmt_ch(hbuf, sizeof(hbuf), &pos, 's');
        gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(cy + 76), (int16_t)(cw - 16),
                              &g_font_ui_sm, hbuf, t->text_sec);
    }
}

static const struct ui_widget_desc s_sysmon_widgets[1] = {
    {
        "org.catfishos.sysmon.status", "System Status",
        4U, 2U, 2U, 1U, 4U, 2U,
        sysmon_w_render, NULL
    }
};

static const struct ui_screen_ops s_sysmon_ops = {
    "SysMon", sysmon_on_enter, sysmon_on_reset, sysmon_on_render,
    sysmon_on_input, NULL, sysmon_on_anim, sysmon_on_tick_1s, NULL
};

const struct ui_app_manifest g_app_sysmon = {
    "org.catfishos.sysmon", "SysMon", UI_APP_CAT_DIAGNOSTIC, &g_ic_app_sysmon, &s_sysmon_ops,
    s_sysmon_widgets, 1U
};
