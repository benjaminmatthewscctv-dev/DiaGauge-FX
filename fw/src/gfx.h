// 2D drawing for the DiaGauge FX framebuffer (800x480 RGB888 in SDRAM), DMA2D-accelerated fills and blits.
#pragma once
#include "board.h"
#include <stddef.h>

#define GFX_TRANSPARENT 0xFF000000u     // "no background" for text
#define RGB(r, g, b)    ((uint32_t)(((r) << 16) | ((g) << 8) | (b)))

// palette shared with the UI: the live theme (theme.c fills it; slate at boot)
extern uint32_t theme_c[11];
#define C_BG      theme_c[0]
#define C_PANEL   theme_c[1]
#define C_HEAD    theme_c[2]
#define C_LINE    theme_c[3]
#define C_TEXT    theme_c[4]
#define C_DIM     theme_c[5]
#define C_ACCENT  theme_c[6]
#define C_WARN    theme_c[7]
#define C_BAD     theme_c[8]
#define C_INFO    theme_c[9]
#define C_WHITE   theme_c[10]
void gfx_set_palette(const uint32_t *c11);

void gfx_init(void);
// ring segment: centre, outer radius, ring thickness, angles in degrees clockwise from 3 o'clock (a0 <= a1, sweep <= 360)
void gfx_arc(int cx, int cy, int r, int thick, int a0, int a1, uint32_t c);
void gfx_set_target(uint32_t fb_addr);   // draw into another buffer (default: the visible one at SDRAM_BASE)
void gfx_set_nomaint(int on);            // skip cache maintenance after DMA2D blits (video strips)
void gfx_fill(int x, int y, int w, int h, uint32_t c);
void gfx_clear(uint32_t c);
void gfx_rect(int x, int y, int w, int h, uint32_t c);
void gfx_hline(int x, int y, int w, uint32_t c);
void gfx_vline(int x, int y, int h, uint32_t c);
void gfx_line(int x0, int y0, int x1, int y1, uint32_t c);
void gfx_pixel(int x, int y, uint32_t c);
int  gfx_text(int x, int y, int scale, uint32_t fg, uint32_t bg, const char *s);   // returns x after the text
int  gfx_text_width(int scale, const char *s);
void gfx_text_center(int y, int scale, uint32_t fg, uint32_t bg, const char *s);
void gfx_text_right(int xr, int y, int scale, uint32_t fg, uint32_t bg, const char *s);
void gfx_blit_bgr(int x, int y, int w, int h, const uint8_t *bgr, int src_stride_px);   // DMA2D memory-to-memory
void gfx_bar(int x, int y, int w, int h, int pct, uint32_t fg, uint32_t bg);
int  gfx_show_bmp(const char *path, char *err, size_t errn);   // 24-bit BMP from the SD card, fitted and centred
int  gfx_screenshot(const char *path);                          // framebuffer -> 24-bit BMP on the SD card
