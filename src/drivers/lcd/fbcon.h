/*
 * fbcon.h - minimal 8x8 bitmap console over the LCD SDRAM framebuffer.
 */
#ifndef CATFISHOS_FBCON_H
#define CATFISHOS_FBCON_H

#include <stdint.h>

#define FBCON_FONT_W    8U
#define FBCON_FONT_H    8U
#define FBCON_COLS      (240U / FBCON_FONT_W) /* 30 columns */
#define FBCON_ROWS      (320U / FBCON_FONT_H) /* 40 rows    */

#define FBCON_COLOR_BLACK   0x0000U
#define FBCON_COLOR_WHITE   0xFFFFU
#define FBCON_COLOR_GRAY    0xCE79U
#define FBCON_COLOR_GREEN   0x07E0U
#define FBCON_COLOR_CYAN    0x07FFU
#define FBCON_COLOR_YELLOW  0xFFE0U
#define FBCON_COLOR_RED     0xF800U

/* Initialize the framebuffer console using lcd_framebuffer().
 * Clears the screen to bg and resets cursor to (0, 0).
 * Returns 0 on success, -1 if no LCD framebuffer is attached. */
int fbcon_init(uint16_t fg_rgb565, uint16_t bg_rgb565);

/* 1 once fbcon_init() has succeeded and output is enabled. */
int fbcon_is_ready(void);
void fbcon_set_enabled(int on);

/* Clear screen and home cursor. */
void fbcon_clear(void);

/* Draw one character into the framebuffer (marks dirty region; call
 * fbcon_flush() to push pixels over DBI). */
void fbcon_putc(char c);

/* Draw a NUL-terminated string into the framebuffer (does not flush). */
void fbcon_puts(const char *s);

/* Push dirty scanlines (or full screen on scroll) to the LCD panel. */
void fbcon_flush(void);

#endif /* CATFISHOS_FBCON_H */
