/*
 * app_recorder.c - RAM-backed Voice Recorder app (8 kHz Q15 PCM in heap).
 *
 * Limits: up to UI_REC_MAX_CLIPS clips x UI_REC_MAX_SEC s in the 60 MiB heap
 * (0 B in the 512 KiB static image). OneNAND persistence is deferred.
 */
#include "ui_kit.h"

#include <stddef.h>

static int     s_rec_act_hot = UI_ACT_HIT_NONE;
static int8_t  s_rec_hot = -1; /* 0=REC/STOP, 1=PLAY/STOP, 2=DEL, 3=MIC, 10+i=clip */
static uint8_t s_rec_sel;
static uint8_t s_rec_mic = 1U;

static void rec_fmt_mmss(char *dst, size_t cap, uint32_t sec) {
    size_t pos = 0U;
    ui_fmt_2d(dst, cap, &pos, sec / 60U);
    ui_fmt_ch(dst, cap, &pos, ':');
    ui_fmt_2d(dst, cap, &pos, sec % 60U);
}

static void rec_on_reset(void) {
    ui_srv_rec_clear_all();
    s_rec_act_hot = UI_ACT_HIT_NONE;
    s_rec_hot = -1;
    s_rec_sel = 0U;
    s_rec_mic = 1U;
}

static void rec_on_enter(void) {
    s_rec_act_hot = UI_ACT_HIT_NONE;
    s_rec_hot = -1;
}

static int rec_on_anim(uint32_t now_ms) {
    (void)now_ms;
    ui_srv_rec_pump();
    struct ui_rec_state rs;
    ui_srv_rec_get_state(&rs);
    return (rs.recording || rs.playing) ? 1 : 0;
}

static void rec_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    struct ui_rec_state rs;
    struct ui_audio_stats aud;
    ui_srv_rec_get_state(&rs);
    ui_srv_audio_get(&aud);

    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_actionbar(ctx, ox, 0, "Recorder", &g_ic_app_recorder, 1, NULL, NULL, s_rec_act_hot);
    gfx_set_clip(ctx, ox, UI_CONTENT_Y0, UI_W, UI_H);
    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, (int16_t)(UI_H - UI_CONTENT_Y0), t->bg);

    /* Status & timer panel */
    gfx_fill_rect(ctx, (int16_t)(ox + 8), 64, UI_W - 16, 78, t->card_bg);
    gfx_rect_outline(ctx, (int16_t)(ox + 8), 64, UI_W - 16, 78,
                     rs.recording ? GFX_RGB(0xE0, 0x40, 0x30) : t->divider);

    const char *st_lbl = rs.recording ? "REC" : (rs.playing ? "PLAY" : "READY");
    uint16_t st_col = rs.recording ? GFX_RGB(0xEE, 0x38, 0x28)
                    : (rs.playing ? t->accent : t->text_sec);
    gfx_draw_text(ctx, (int16_t)(ox + 16), 72, &g_font_ui_sm, st_lbl, st_col);

    char meta[36];
    size_t pos = 0U;
    ui_fmt_str(meta, sizeof(meta), &pos, "RAM ");
    ui_fmt_u32(meta, sizeof(meta), &pos, rs.clip_count);
    ui_fmt_ch(meta, sizeof(meta), &pos, '/');
    ui_fmt_u32(meta, sizeof(meta), &pos, UI_REC_MAX_CLIPS);
    ui_fmt_str(meta, sizeof(meta), &pos, " | ");
    ui_fmt_u32(meta, sizeof(meta), &pos, rs.total_bytes >> 10);
    ui_fmt_str(meta, sizeof(meta), &pos, "K");
    gfx_draw_text(ctx, (int16_t)(ox + 114), 72, &g_font_ui_sm, meta, t->text_sec);

    uint32_t cur_sec = rs.recording ? (rs.cur_samples / UI_REC_RATE_HZ)
                     : (rs.playing ? (rs.play_pos / UI_REC_RATE_HZ) : 0U);
    uint32_t max_sec = rs.playing ? (rs.play_len / UI_REC_RATE_HZ) : UI_REC_MAX_SEC;
    char tbuf[20], mbuf[8];
    rec_fmt_mmss(tbuf, sizeof(tbuf), cur_sec);
    rec_fmt_mmss(mbuf, sizeof(mbuf), max_sec);
    ui_draw_centered_text(ctx, (int16_t)(ox + UI_W / 2), 90, &g_font_ui_xl, tbuf,
                          t->text_pri, t->card_bg);
    pos = 0U;
    ui_fmt_str(meta, sizeof(meta), &pos, "/ ");
    ui_fmt_str(meta, sizeof(meta), &pos, mbuf);
    gfx_draw_text(ctx, (int16_t)(ox + 168), 96, &g_font_ui_sm, meta, t->text_sec);

    /* Level meter bar */
    int16_t bx = (int16_t)(ox + 16), bw = UI_W - 32;
    gfx_fill_rect(ctx, bx, 124, bw, 8, GFX_RGB(0x0A, 0x0A, 0x0A));
    uint32_t pct = rs.recording ? aud.mic_peak_pct
                 : ((rs.playing && rs.play_len > 0U)
                    ? ((rs.play_pos * 100U) / rs.play_len) : 0U);
    if (pct > 100U) pct = 100U;
    int16_t fw = (int16_t)(((uint32_t)bw * pct) / 100U);
    if (fw > 0) {
        gfx_fill_rect(ctx, bx, 124, fw, 8,
                      rs.recording ? GFX_RGB(0xEE, 0x44, 0x33) : t->accent);
    }

    /* Transport buttons */
    ui_kit_draw_key(ctx, (int16_t)(ox + 8), 150, 70, 36,
                    rs.recording ? "STOP" : "REC",
                    rs.recording ? GFX_RGB(0xA0, 0x24, 0x1E) : GFX_RGB(0x6E, 0x18, 0x14),
                    GFX_RGB(0xFF, 0xFF, 0xFF), s_rec_hot == 0);
    ui_kit_draw_key(ctx, (int16_t)(ox + 85), 150, 70, 36,
                    rs.playing ? "STOP" : "PLAY",
                    rs.playing ? t->accent_dark : GFX_RGB(0x26, 0x26, 0x26),
                    t->text_pri, s_rec_hot == 1);
    ui_kit_draw_key(ctx, (int16_t)(ox + 162), 150, 70, 36, "DEL",
                    GFX_RGB(0x26, 0x26, 0x26), t->text_pri, s_rec_hot == 2);

    /* Mic selector strip */
    ui_kit_draw_key(ctx, (int16_t)(ox + 8), 192, UI_W - 16, 26,
                    (s_rec_mic == 2U) ? "Input: Headset MIC2" : "Input: Main MIC1",
                    GFX_RGB(0x1C, 0x1C, 0x1C), t->text_sec, s_rec_hot == 3);

    /* Saved RAM clips list */
    gfx_draw_text(ctx, (int16_t)(ox + 10), 224, &g_font_ui_sm, "RAM RECORDINGS", t->text_sec);
    gfx_fill_rect(ctx, ox, 238, UI_W, 1, t->divider);
    if (rs.clip_count == 0U) {
        gfx_draw_text(ctx, (int16_t)(ox + 12), 252, &g_font_ui_sm,
                      "No clips (saved in RAM only)", t->text_sec);
    } else {
        for (uint32_t i = 0U; i < rs.clip_count && i < UI_REC_MAX_CLIPS; i++) {
            struct ui_rec_clip_info ci;
            if (ui_srv_rec_get_clip(i, &ci) != 0) continue;
            int16_t ry = (int16_t)(240 + (int16_t)(i * 20U));
            int sel = (s_rec_sel == (uint8_t)i);
            if (sel) {
                gfx_fill_rect(ctx, ox, ry, UI_W, 19, t->accent_dark);
            }
            char line[32];
            pos = 0U;
            ui_fmt_str(line, sizeof(line), &pos, "Clip ");
            ui_fmt_u32(line, sizeof(line), &pos, i + 1U);
            ui_fmt_str(line, sizeof(line), &pos, "  (");
            ui_fmt_str(line, sizeof(line), &pos, (ci.mic == 2U) ? "MIC2)" : "MIC1)");
            gfx_draw_text(ctx, (int16_t)(ox + 10), (int16_t)(ry + 3), &g_font_ui_sm,
                          line, sel ? GFX_RGB(0xFF, 0xFF, 0xFF) : t->text_pri);
            rec_fmt_mmss(tbuf, sizeof(tbuf), ci.sec);
            gfx_draw_text(ctx, (int16_t)(ox + 188), (int16_t)(ry + 3), &g_font_ui_sm,
                          tbuf, sel ? GFX_RGB(0xFF, 0xFF, 0xFF) : t->text_sec);
            gfx_fill_rect(ctx, ox, (int16_t)(ry + 19), UI_W, 1, t->divider);
        }
    }
    gfx_reset_clip(ctx);
}

static int rec_hit(int16_t x, int16_t y) {
    if (y >= 150 && y < 186) {
        if (x >= 8 && x < 78)   return 0;
        if (x >= 85 && x < 155) return 1;
        if (x >= 162 && x < 232) return 2;
    }
    if (y >= 192 && y < 218 && x >= 8 && x < 232) {
        return 3;
    }
    if (y >= 240 && y < 320) {
        struct ui_rec_state rs;
        ui_srv_rec_get_state(&rs);
        int idx = (y - 240) / 20;
        if (idx >= 0 && (uint32_t)idx < rs.clip_count) {
            return 10 + idx;
        }
    }
    return -1;
}

static int rec_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0], y = (int16_t)msg->arg[1];
        s_rec_act_hot = ui_actionbar_hit(x, y, 1, 0, 0);
        s_rec_hot = (s_rec_act_hot == UI_ACT_HIT_NONE) ? (int8_t)rec_hit(x, y) : -1;
        if (s_rec_act_hot != UI_ACT_HIT_NONE || s_rec_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0], y = (int16_t)msg->arg[1];
        int ah = s_rec_act_hot;
        int8_t bh = s_rec_hot;
        s_rec_act_hot = UI_ACT_HIT_NONE;
        s_rec_hot = -1;
        if (ah == UI_ACT_HIT_BACK && ui_actionbar_hit(x, y, 1, 0, 0) == UI_ACT_HIT_BACK) {
            ui_go_back();
        } else if (bh >= 0 && rec_hit(x, y) == (int)bh) {
            struct ui_rec_state rs;
            ui_srv_rec_get_state(&rs);
            if (bh == 0) {
                if (rs.recording) {
                    ui_srv_rec_stop();
                    ui_srv_rec_get_state(&rs);
                    if (rs.clip_count > 0U) s_rec_sel = (uint8_t)(rs.clip_count - 1U);
                    ui_show_toast("Saved in RAM");
                } else {
                    int rc = ui_srv_rec_start(s_rec_mic);
                    if (rc != 0) ui_show_toast((rc == -1) ? "RAM limit reached" : ui_srv_audio_err_str(rc));
                }
            } else if (bh == 1) {
                if (rs.playing) {
                    ui_srv_rec_stop();
                } else if (rs.clip_count > 0U) {
                    int rc = ui_srv_rec_play(s_rec_sel);
                    if (rc != 0) ui_show_toast(ui_srv_audio_err_str(rc));
                }
            } else if (bh == 2) {
                if (rs.clip_count > 0U) {
                    ui_srv_rec_delete(s_rec_sel);
                    if (s_rec_sel > 0U) s_rec_sel--;
                }
            } else if (bh == 3) {
                s_rec_mic = (s_rec_mic == 1U) ? 2U : 1U;
            } else if (bh >= 10) {
                s_rec_sel = (uint8_t)(bh - 10);
            }
            ui_request_render();
        } else if (ah != UI_ACT_HIT_NONE || bh >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

static const struct ui_screen_ops s_rec_ops = {
    "Recorder", rec_on_enter, rec_on_reset, rec_on_render,
    rec_on_input, NULL, rec_on_anim, NULL, NULL
};

const struct ui_app_manifest g_app_recorder = {
    .id            = "org.catfishos.recorder",
    .label         = "Recorder",
    .category      = UI_APP_CAT_UTILITY,
    .icon          = &g_ic_app_recorder,
    .ops           = &s_rec_ops,
    .widgets       = NULL,
    .widget_count  = 0U
};
