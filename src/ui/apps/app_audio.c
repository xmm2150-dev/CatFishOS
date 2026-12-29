/*
 * app_audio.c - Audio / DSP control panel with live VU peak/RMS bars.
 *
 * Contextual Up arrow: hidden when launched from Home (show_up = 0),
 * shown when pushed from Settings -> Sound (show_up = 1).
 */
#include "ui_kit.h"

#define AUD_VOL_Y   (UI_BODY_Y + 74)
#define AUD_MUTE_Y  (UI_BODY_Y + 106)
#define AUD_BTN_Y   (UI_BODY_Y + 156)

static struct ui_abi_audio_state s_aud;
static uint8_t s_vol_drag;

static void audio_refresh(void) {
    (void)ui_srv_ctl(UI_CTL_AUDIO_GET_STATE, &s_aud, sizeof(s_aud));
}

static void audio_enter(int32_t arg) {
    (void)arg;
    s_vol_drag = 0U;
    audio_refresh();
}

static void audio_leave(void) {
    s_vol_drag = 0U;
}

static void audio_tick(void) {
    audio_refresh();
    ui_srv_invalidate_band(UI_BODY_Y, UI_H);
}

static void audio_draw(struct gfx_ctx *ctx) {
    const struct ui_theme *t = ui_srv_theme();
    gfx_fill_rect(ctx, 0, UI_BODY_Y, UI_W, UI_BODY_H, t->bg);
    ui_kit_draw_appbar(ctx, CM_BG_900, CM_BG_700, "Audio", ui_srv_is_subpage(), NULL);

    uint16_t hdr_col = t->is_dark ? CM_TEAL_200 : CM_TEAL_700;
    int16_t y = UI_BODY_Y + 10;
    ui_kit_draw_section_hdr(ctx, 14, y, "DSP STATUS", hdr_col);
    y = (int16_t)(y + 16);
    gfx_draw_text(ctx, 14, y, &g_font_md,
                  !s_aud.available ? "Disabled in build" :
                  (s_aud.dsp_booted ? "TeakLite DSP ready" : "Offline"), t->text);
    y = (int16_t)(y + 22);
    ui_kit_draw_divider(ctx, 0, y, UI_W, t->divider);
    y = (int16_t)(y + 8);

    gfx_draw_text(ctx, 14, y, &g_font_md, "Output volume", t->text);
    char vbuf[8];
    struct ui_strbuf sb;
    ui_sb_init(&sb, vbuf, sizeof(vbuf));
    ui_sb_u32(&sb, s_aud.volume);
    int16_t vw = gfx_measure_text(&g_font_sm, vbuf);
    gfx_draw_text(ctx, (int16_t)(UI_W - 14 - vw), (int16_t)(y + 2), &g_font_sm, vbuf, t->muted);
    ui_kit_draw_seekbar(ctx, 14, AUD_VOL_Y, UI_W - 28,
                        s_aud.volume, 0U, 100U, t->divider, t->accent, t->accent);

    gfx_draw_text(ctx, 14, AUD_MUTE_Y, &g_font_md, "Mute", t->text);
    ui_kit_draw_switch(ctx, UI_W - 44, (int16_t)(AUD_MUTE_Y - 1), s_aud.muted, t->is_dark);
    y = (int16_t)(AUD_MUTE_Y + 26);
    ui_kit_draw_divider(ctx, 0, y, UI_W, t->divider);
    y = (int16_t)(y + 8);

    ui_kit_draw_section_hdr(ctx, 14, y, "TEST TONES", hdr_col);
    static const char *const cl[3] = { "CHIME", "BEEP", "ALERT" };
    for (int i = 0; i < 3; i++) {
        ui_kit_draw_flat_btn(ctx, (int16_t)(14 + i * 74), AUD_BTN_Y, 66, 26, cl[i],
                             CM_TEAL_500, CM_WHITE, 0, 1);
    }
    y = (int16_t)(AUD_BTN_Y + 36);
    ui_kit_draw_divider(ctx, 0, y, UI_W, t->divider);
    y = (int16_t)(y + 8);

    ui_kit_draw_section_hdr(ctx, 14, y, "MIC LEVEL (PEAK / RMS)", t->muted);
    y = (int16_t)(y + 16);
    ui_kit_draw_progress(ctx, 14, y, UI_W - 28, 7, s_aud.mic_peak_q15, 32767U,
                         t->divider, CM_GREEN);
    y = (int16_t)(y + 12);
    ui_kit_draw_progress(ctx, 14, y, UI_W - 28, 7, s_aud.mic_rms_q15, 32767U,
                         t->divider, CM_AMBER);
}

static int audio_touch(int ev, int16_t x, int16_t y) {
    int ab = ui_kit_appbar_touch(ev, x, y, ui_srv_is_subpage(), 0);
    if (ab == UI_APPBAR_UP) {
        ui_srv_go_back();
        return 1;
    }
    if (ev == UI_EV_DOWN && ui_pt_in(x, y, 10, (int16_t)(AUD_VOL_Y - 4), UI_W - 20, 28)) {
        s_vol_drag = 1U;
        uint32_t v = ui_kit_seekbar_hit(x, 14, UI_W - 28, 0U, 100U);
        if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)v, 0U) == 0) {
            s_aud.volume = (uint8_t)v;
        }
        ui_srv_invalidate_band((int16_t)(AUD_VOL_Y - 24), (int16_t)(AUD_VOL_Y + 28));
        return 1;
    }
    if (ev == UI_EV_MOVE && s_vol_drag) {
        uint32_t v = ui_kit_seekbar_hit(x, 14, UI_W - 28, 0U, 100U);
        if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)v, 0U) == 0) {
            s_aud.volume = (uint8_t)v;
        }
        ui_srv_invalidate_band((int16_t)(AUD_VOL_Y - 24), (int16_t)(AUD_VOL_Y + 28));
        return 1;
    }
    if (ev == UI_EV_UP) {
        if (s_vol_drag) {
            s_vol_drag = 0U;
            return 1;
        }
        if (!ui_srv_gesture_is_tap()) {
            return 0;
        }
        if (ui_pt_in(x, y, 0, (int16_t)(AUD_MUTE_Y - 6), UI_W, 30)) {
            uint32_t nm = s_aud.muted ? 0U : 1U;
            if (ui_srv_ctl(UI_CTL_AUDIO_SET_MUTE, (void *)(uintptr_t)nm, 0U) != 0) {
                ui_srv_toast("Audio unavailable");
            }
            audio_tick();
            return 1;
        }
        for (int i = 0; i < 3; i++) {
            if (ui_pt_in(x, y, (int16_t)(14 + i * 74), AUD_BTN_Y, 66, 28)) {
                int rc = ui_srv_ctl(UI_CTL_AUDIO_CHIME, (void *)(uintptr_t)i, 0U);
                ui_srv_toast((rc == 0) ? "Playing tone" : "Audio unavailable");
                return 1;
            }
        }
    }
    return 0;
}

const struct ui_app_desc g_app_audio = {
    .id          = UI_SCR_AUDIO,
    .name        = "Audio",
    .icon        = &g_ic_app_audio,
    .in_launcher = 1U,
    .dock_slot   = -1,
    .on_enter    = audio_enter,
    .on_leave    = audio_leave,
    .on_tick_1s  = audio_tick,
    .on_anim     = NULL,
    .on_draw     = audio_draw,
    .on_touch    = audio_touch,
    .on_back     = NULL,
};
