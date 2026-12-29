/*
 * ui_shade.h - Pull-down AOSP 4.2 Quick Settings notification shade.
 */
#ifndef CATFISHOS_UI_SHADE_H
#define CATFISHOS_UI_SHADE_H

#include "ui_priv.h"

void ui_shade_reset(void);
int  ui_shade_is_open(void);
int  ui_shade_is_active(void);
int  ui_shade_is_opaque(int is_home);
void ui_shade_close(int animate);
int  ui_shade_handle_input(const struct ipc_msg *msg);
int  ui_shade_anim(void);
void ui_shade_render(struct gfx_ctx *ctx, int translucent);

#endif /* CATFISHOS_UI_SHADE_H */
