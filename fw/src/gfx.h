// 2D drawing for the DiaGauge FX framebuffer (800x480 RGB888 in SDRAM), DMA2D-accelerated fills and blits.
#pragma once
#include "board.h"
#include <stddef.h>

#define GFX_TRANSPARENT 0xFF000000u     // "no background" for text
#define RGB(r, g, b)    ((uint32_t)(((r) << 16) | ((g) << 8) | (b)))

// palette shared with the UI
#define C_BG      RGB(16, 20, 24)
#define C_PANEL   RGB(28, 34, 40)
#define C_LINE    RGB(60, 70, 80)
#define C_TEXT    RGB(200, 208, 216)
#define C_DIM     RGB(110, 120, 130)
#define C_ACCENT  RGB(80, 190, 110)
#define C_WARN    RGB(255, 200, 80)
#define C_BAD     RGB(255, 100, 90)
#define C_INFO    RGB(120, 180, 255)
#define C_WHITE   RGB(245, 248, 250)

void gfx_init(void);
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
