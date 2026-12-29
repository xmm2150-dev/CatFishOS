/*
 * app_sysmon.c - Scrollable CPU, RAM, kernel counters, and thread monitor.
 *
 * Contextual Up arrow: hidden when launched from Home (show_up = 0),
 * shown when pushed from Settings -> System monitor (show_up = 1).
 */
#include "ui_kit.h"

static struct ui_abi_threads s_threads;
static struct ui_scroll      s_sc;

static int32_t max_scroll(void) {
    uint32_t cnt = (s_threads.count <= UI_ABI_MAX_THREADS) ? s_threads.count : UI_ABI_MAX_THREADS;
    int32_t total = 170 + (int32_t)cnt * 20;
    return (total > UI_BODY_H) ? (total - UI_BODY_H) : 0;
}

static void sysmon_enter(int32_t arg) {
    (void)arg;
    ui_srv_refresh_caches();
    if (ui_srv_ctl(UI_CTL_GET_THREADS, &s_threads, sizeof(s_threads)) == 0 &&
        s_threads.count > UI_ABI_MAX_THREADS) {
        s_threads.count = UI_ABI_MAX_THREADS;
    }
    ui_kit_scroll_init(&s_sc, max_scroll());
}

static void sysmon_tick(void) {
    if (ui_srv_ctl(UI_CTL_GET_THREADS, &s_threads, sizeof(s_threads)) == 0 &&
        s_threads.count > UI_ABI_MAX_THREADS) {
        s_threads.count = UI_ABI_MAX_THREADS;
    }
    ui_kit_scroll_set_max(&s_sc, max_scroll());
    ui_srv_invalidate_band(UI_BODY_Y, UI_H);
}

static void sysmon_anim(uint32_t now_ms) {
    if (ui_kit_scroll_tick(&s_sc, now_ms)) {
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
    }
}

static void sysmon_draw(struct gfx_ctx *ctx) {
    const struct ui_theme *t = ui_srv_theme();
    struct ui_abi_stats st;
    if (ui_srv_get_stats(&st) != 0) {
        st.cpu_mhz = 0U; st.cpu_load_pct = 0U;
        st.mm_used_bytes = 0U; st.mm_total_bytes = 1U;
        st.ipc_sent = 0U; st.wfi_idle = 0U;
        st.irq_total = 0U; st.ctx_switches = 0U;
        st.lcd_dma_irqs = 0U; st.lcd_dma_wfis = 0U;
    }
    struct ui_strbuf sb;
    char line[48];

    gfx_fill_rect(ctx, 0, UI_BODY_Y, UI_W, UI_BODY_H, t->bg);

    struct gfx_clip saved;
    gfx_clip_push(ctx, 0, UI_BODY_Y, UI_W, UI_H, &saved);
    int16_t y = (int16_t)(UI_BODY_Y + 12 - ui_kit_scroll_px(&s_sc));

    ui_sb_init(&sb, line, sizeof(line));
    ui_sb_puts(&sb, "CPU  ");
    ui_sb_u32(&sb, st.cpu_mhz);
    ui_sb_puts(&sb, " MHz  (");
    ui_sb_u32(&sb, st.cpu_load_pct);
    ui_sb_puts(&sb, "%)");
    gfx_draw_text(ctx, 16, y, &g_font_sm, line, t->text);
    ui_kit_draw_progress(ctx, 16, (int16_t)(y + 16), UI_W - 32, 6,
                         st.cpu_load_pct, 100U, CM_BG_EMPTY, CM_TEAL_500);
    y = (int16_t)(y + 32);

    uint32_t used_kb = st.mm_used_bytes / 1024U;
    uint32_t tot_kb = st.mm_total_bytes / 1024U;
    ui_sb_init(&sb, line, sizeof(line));
    ui_sb_puts(&sb, "RAM  ");
    ui_sb_u32(&sb, used_kb);
    ui_sb_puts(&sb, " / ");
    ui_sb_u32(&sb, tot_kb);
    ui_sb_puts(&sb, " KiB");
    gfx_draw_text(ctx, 16, y, &g_font_sm, line, t->text);
    ui_kit_draw_progress(ctx, 16, (int16_t)(y + 16), UI_W - 32, 8,
                         used_kb, tot_kb ? tot_kb : 1U, CM_BG_EMPTY, CM_TEAL_500);
    y = (int16_t)(y + 34);

    ui_kit_draw_divider(ctx, 0, y, UI_W, t->divider);
    y = (int16_t)(y + 8);

    ui_sb_init(&sb, line, sizeof(line));
    ui_sb_puts(&sb, "IPC sent / WFI: ");
    ui_sb_u32(&sb, st.ipc_sent);
    ui_sb_puts(&sb, " / ");
    ui_sb_u32(&sb, st.wfi_idle);
    gfx_draw_text(ctx, 16, y, &g_font_sm, line, t->muted);
    y = (int16_t)(y + 18);

    ui_sb_init(&sb, line, sizeof(line));
    ui_sb_puts(&sb, "IRQs / Ctx: ");
    ui_sb_u32(&sb, st.irq_total);
    ui_sb_puts(&sb, " / ");
    ui_sb_u32(&sb, st.ctx_switches);
    gfx_draw_text(ctx, 16, y, &g_font_sm, line, t->muted);
    y = (int16_t)(y + 18);

    ui_sb_init(&sb, line, sizeof(line));
    ui_sb_puts(&sb, "LCD DMA irq/wfi: ");
    ui_sb_u32(&sb, st.lcd_dma_irqs);
    ui_sb_puts(&sb, " / ");
    ui_sb_u32(&sb, st.lcd_dma_wfis);
    gfx_draw_text(ctx, 16, y, &g_font_sm, line, t->muted);
    y = (int16_t)(y + 22);

    ui_kit_draw_divider(ctx, 0, y, UI_W, t->divider);
    y = (int16_t)(y + 8);
    ui_kit_draw_section_hdr(ctx, 16, y, "THREADS", t->is_dark ? CM_TEAL_200 : CM_TEAL_700);
    y = (int16_t)(y + 18);

    for (uint32_t i = 0U; i < s_threads.count && i < UI_ABI_MAX_THREADS; i++) {
        if (y + 20 > UI_BODY_Y && y < UI_H) {
            ui_sb_init(&sb, line, sizeof(line));
            ui_sb_puts(&sb, s_threads.rows[i].is_user ? "app  " : "sys  ");
            ui_sb_puts(&sb, s_threads.rows[i].name);
            gfx_draw_text_clipped(ctx, 16, y, 140, &g_font_sm, line, t->text);
            char sws[16];
            ui_sb_init(&sb, sws, sizeof(sws));
            ui_sb_u32(&sb, s_threads.rows[i].switches);
            int16_t sw_w = gfx_measure_text(&g_font_sm, sws);
            gfx_draw_text(ctx, (int16_t)(UI_W - 16 - sw_w), y, &g_font_sm, sws, t->muted);
        }
        y = (int16_t)(y + 20);
    }

    ui_kit_scroll_draw_bar(&s_sc, ctx, UI_BODY_Y, UI_BODY_H, t->muted);
    gfx_clip_pop(ctx, &saved);

    ui_kit_draw_appbar(ctx, CM_BG_900, CM_BG_800, "System monitor",
                       ui_srv_is_subpage(), NULL);
}

static int sysmon_touch(int ev, int16_t x, int16_t y) {
    int ab = ui_kit_appbar_touch(ev, x, y, ui_srv_is_subpage(), 0);
    if (ab == UI_APPBAR_UP) {
        ui_srv_go_back();
        return 1;
    }
    if ((s_sc.dragging || y >= UI_BODY_Y) && ui_kit_scroll_touch(&s_sc, ev, ui_srv_now_ms())) {
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }
    return 0;
}

const struct ui_app_desc g_app_sysmon = {
    .id          = UI_SCR_SYSMON,
    .name        = "Sysmon",
    .icon        = &g_ic_app_sysmon,
    .in_launcher = 1U,
    .dock_slot   = -1,
    .on_enter    = sysmon_enter,
    .on_leave    = NULL,
    .on_tick_1s  = sysmon_tick,
    .on_anim     = sysmon_anim,
    .on_draw     = sysmon_draw,
    .on_touch    = sysmon_touch,
    .on_back     = NULL,
};
