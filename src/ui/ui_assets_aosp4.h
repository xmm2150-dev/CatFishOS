/*
 * ui_assets_aosp4.h - Authentic AOSP android-4.0.4_r2.1 (Apache 2.0) assets.
 *
 * Battery (SystemUI drawable-mdpi/stat_sys_battery_*.png), Holo scrubber,
 * volume icons (ic_audio_vol*.png), and AnalogClock dial/hands (clock_*.png).
 */
#ifndef CATFISHOS_UI_ASSETS_AOSP4_H
#define CATFISHOS_UI_ASSETS_AOSP4_H

#include "ui_assets.h"

#include <stdint.h>

/* 1 byte/px grayscale+alpha: low nibble = luma (0..15), high nibble = alpha (0..15). */
struct gfx_icon_la4 {
    uint8_t        w;
    uint8_t        h;
    uint8_t        pivot_x;
    uint8_t        pivot_y;
    const uint8_t *la4;
};

#define UI_ICS_BAT_LEVELS 8U

extern const struct gfx_icon_rgb565 g_ic_ics_bat[UI_ICS_BAT_LEVELS];
extern const struct gfx_icon_rgb565 g_ic_ics_bat_chg[UI_ICS_BAT_LEVELS];
extern const struct gfx_icon_rgb565 g_ic_holo_scrubber;

extern const struct gfx_icon_la4 g_ic_aosp_vol;
extern const struct gfx_icon_la4 g_ic_aosp_vol_mute;
extern const struct gfx_icon_la4 g_ic_aosp_clock_dial;
extern const struct gfx_icon_la4 g_ic_aosp_clock_hour;
extern const struct gfx_icon_la4 g_ic_aosp_clock_min;

#endif /* CATFISHOS_UI_ASSETS_AOSP4_H */
