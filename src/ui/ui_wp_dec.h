/*
 * ui_wp_dec.h - Kernel-resident BC1 photo wallpaper decoder and metadata.
 */
#ifndef CATFISHOS_UI_WP_DEC_H
#define CATFISHOS_UI_WP_DEC_H

#include <stdint.h>

struct ui_wp_meta {
    const char *name;
    const char *short_name;
    const char *license;
    uint16_t    swatch;
};

uint32_t ui_wp_dec_count(void);
int      ui_wp_dec_meta(uint32_t idx, struct ui_wp_meta *out);
void     ui_wp_dec_blit(uint16_t *dst_fb, int16_t dst_w, int16_t dst_h,
                        int16_t dx, int16_t dy, int16_t dw, int16_t dh,
                        int16_t cx0, int16_t cy0, int16_t cx1, int16_t cy1,
                        uint32_t idx);

#endif /* CATFISHOS_UI_WP_DEC_H */
