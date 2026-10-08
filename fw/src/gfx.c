// 2D drawing for the DiaGauge FX: DMA2D register-to-memory fills, memory-to-memory blits, scalable 12x24 text,
// BMP viewer and screenshot writer on top of FatFs.
#include "gfx.h"
#include "font12x24.h"
#include "fatfs/ff.h"
#include <string.h>
#include <stdio.h>

uint32_t theme_c[11] = { RGB(16,20,24), RGB(28,34,40), RGB(36,44,52), RGB(60,70,80), RGB(200,208,216), RGB(110,120,130),
                         RGB(80,190,110), RGB(255,200,80), RGB(255,100,90), RGB(120,180,255), RGB(245,248,250) };   // slate until a theme is applied
void gfx_set_palette(const uint32_t *c11) { for (int i = 0; i < 11; i++) theme_c[i] = c11[i] & 0xFFFFFFu; }

static volatile uint8_t *FB = (volatile uint8_t *)SDRAM_BASE;   // current drawing target
static DMA2D_HandleTypeDef hdma2d;
static int dma2d_ok = 0;
void gfx_set_target(uint32_t fb_addr) { FB = (volatile uint8_t *)fb_addr; }
static int nomaint = 0;
void gfx_set_nomaint(int on) { nomaint = on; }   // skip cache maintenance after DMA2D (video strips: uncached source, unread destination)

void gfx_init(void) {
  __HAL_RCC_DMA2D_CLK_ENABLE();
  hdma2d.Instance = DMA2D;
  hdma2d.Init.Mode = DMA2D_R2M; hdma2d.Init.ColorMode = DMA2D_OUTPUT_RGB888; hdma2d.Init.OutputOffset = 0;
  dma2d_ok = HAL_DMA2D_Init(&hdma2d) == HAL_OK;
}

static int clip(int *x, int *y, int *w, int *h) {
  if (*x < 0) { *w += *x; *x = 0; }
  if (*y < 0) { *h += *y; *y = 0; }
  if (*x + *w > LCD_W) *w = LCD_W - *x;
  if (*y + *h > LCD_H) *h = LCD_H - *y;
  return *w > 0 && *h > 0;
}

void gfx_fill(int x, int y, int w, int h, uint32_t c) {
  if (!clip(&x, &y, &w, &h)) return;
  if (dma2d_ok) {
    hdma2d.Init.Mode = DMA2D_R2M; hdma2d.Init.OutputOffset = (uint32_t)(LCD_W - w);
    HAL_DMA2D_Init(&hdma2d);
    if (HAL_DMA2D_Start(&hdma2d, c & 0xFFFFFF, (uint32_t)FB + ((uint32_t)y * LCD_W + x) * 3, (uint32_t)w, (uint32_t)h) == HAL_OK) {
      HAL_DMA2D_PollForTransfer(&hdma2d, 200); SCB_CleanInvalidateDCache(); return;   // DMA2D wrote behind the cache
    }
  }
  uint8_t r = c >> 16, g = c >> 8, b = c;
  for (int yy = y; yy < y + h; yy++) { volatile uint8_t *p = FB + ((uint32_t)yy * LCD_W + x) * 3; for (int xx = 0; xx < w; xx++, p += 3) { p[0] = b; p[1] = g; p[2] = r; } }
}
void gfx_clear(uint32_t c) { gfx_fill(0, 0, LCD_W, LCD_H, c); }
void gfx_hline(int x, int y, int w, uint32_t c) { gfx_fill(x, y, w, 1, c); }
void gfx_vline(int x, int y, int h, uint32_t c) { gfx_fill(x, y, 1, h, c); }
void gfx_rect(int x, int y, int w, int h, uint32_t c) { gfx_hline(x, y, w, c); gfx_hline(x, y + h - 1, w, c); gfx_vline(x, y, h, c); gfx_vline(x + w - 1, y, h, c); }
void gfx_pixel(int x, int y, uint32_t c) {
  if (x < 0 || y < 0 || x >= LCD_W || y >= LCD_H) return;
  volatile uint8_t *p = FB + ((uint32_t)y * LCD_W + x) * 3; p[0] = (uint8_t)c; p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)(c >> 16);
}
void gfx_line(int x0, int y0, int x1, int y1, uint32_t c) {
  int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1, sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx - dy;
  for (;;) { gfx_pixel(x0, y0, c); if (x0 == x1 && y0 == y1) break; int e2 = 2 * err; if (e2 > -dy) { err -= dy; x0 += sx; } if (e2 < dx) { err += dx; y0 += sy; } }
}

static void glyph(int x, int y, int scale, uint32_t fg, uint32_t bg, uint8_t ch) {
  if (ch < 32 || ch > 126) ch = '?';
  const uint16_t *g = FONT12x24[ch - 32];
  uint8_t fr = fg >> 16, fgn = fg >> 8, fb = fg, br = bg >> 16, bgn = bg >> 8, bb = bg;
  int transparent = (bg & 0xFF000000u) != 0;
  for (int gy = 0; gy < FONT_H; gy++) {
    uint16_t bits = g[gy];
    for (int sy = 0; sy < scale; sy++) {
      int yy = y + gy * scale + sy; if (yy < 0 || yy >= LCD_H) continue;
      volatile uint8_t *row = FB + ((uint32_t)yy * LCD_W) * 3;
      for (int gx = 0; gx < FONT_W; gx++) {
        int on = (bits >> (FONT_W - 1 - gx)) & 1;
        if (!on && transparent) continue;
        for (int sx = 0; sx < scale; sx++) {
          int xx = x + gx * scale + sx; if (xx < 0 || xx >= LCD_W) continue;
          volatile uint8_t *p = row + (uint32_t)xx * 3;
          if (on) { p[0] = fb; p[1] = fgn; p[2] = fr; } else { p[0] = bb; p[1] = bgn; p[2] = br; }
        }
      }
    }
  }
}
int gfx_text(int x, int y, int scale, uint32_t fg, uint32_t bg, const char *s) {
  if (scale < 1) scale = 1;
  for (; *s; s++) { glyph(x, y, scale, fg, bg, (uint8_t)*s); x += FONT_W * scale; }
  return x;
}
int gfx_text_width(int scale, const char *s) { return (int)strlen(s) * FONT_W * (scale < 1 ? 1 : scale); }
void gfx_text_center(int y, int scale, uint32_t fg, uint32_t bg, const char *s) { gfx_text((LCD_W - gfx_text_width(scale, s)) / 2, y, scale, fg, bg, s); }
void gfx_text_right(int xr, int y, int scale, uint32_t fg, uint32_t bg, const char *s) { gfx_text(xr - gfx_text_width(scale, s), y, scale, fg, bg, s); }

void gfx_blit_bgr(int x, int y, int w, int h, const uint8_t *bgr, int src_stride_px) {
  int sx0 = 0, sy0 = 0;
  if (x < 0) { sx0 = -x; w += x; x = 0; }
  if (y < 0) { sy0 = -y; h += y; y = 0; }
  if (x + w > LCD_W) w = LCD_W - x;
  if (y + h > LCD_H) h = LCD_H - y;
  if (w <= 0 || h <= 0) return;
  const uint8_t *src = bgr + ((uint32_t)sy0 * src_stride_px + sx0) * 3;
  if (dma2d_ok && (((uint32_t)src) & 3) == 0) {
    hdma2d.Init.Mode = DMA2D_M2M; hdma2d.Init.OutputOffset = (uint32_t)(LCD_W - w);
    hdma2d.LayerCfg[1].InputColorMode = DMA2D_INPUT_RGB888; hdma2d.LayerCfg[1].InputOffset = (uint32_t)(src_stride_px - w);
    hdma2d.LayerCfg[1].AlphaMode = DMA2D_NO_MODIF_ALPHA; hdma2d.LayerCfg[1].InputAlpha = 0xFF;
    HAL_DMA2D_Init(&hdma2d); HAL_DMA2D_ConfigLayer(&hdma2d, 1);
    if (HAL_DMA2D_Start(&hdma2d, (uint32_t)src, (uint32_t)FB + ((uint32_t)y * LCD_W + x) * 3, (uint32_t)w, (uint32_t)h) == HAL_OK) { HAL_DMA2D_PollForTransfer(&hdma2d, 500); if (!nomaint) SCB_CleanInvalidateDCache(); return; }
  }
  for (int yy = 0; yy < h; yy++) memcpy((void *)(FB + (((uint32_t)y + yy) * LCD_W + x) * 3), src + (uint32_t)yy * src_stride_px * 3, (size_t)w * 3);
}

// Ring segment by scanning the bounding box: radius test plus a sector test done with integer cross products against the
// start and end direction vectors (no per-pixel trig). Sweeps over 180 degrees test the complementary sector instead.
void gfx_arc(int cx, int cy, int r, int thick, int a0, int a1, uint32_t c) {
  if (r <= 0 || thick <= 0) return;
  if (thick > r) thick = r;
  int sweep = a1 - a0;
  if (sweep <= 0) return;
  if (sweep >= 360) sweep = 360;
  // sin/cos of the two angles, scaled by 1024, from a 91-entry quarter table (screen y points down: clockwise = increasing angle)
  static const int16_t SIN[91] = { 0,18,36,54,71,89,107,125,143,160,178,195,213,230,248,265,282,299,316,333,350,367,384,400,416,433,449,465,481,496,512,527,543,558,573,587,602,616,630,644,658,672,685,698,711,724,737,749,761,773,784,796,807,818,828,839,849,859,868,878,887,896,904,912,920,928,935,943,949,956,962,968,974,979,984,989,994,998,1002,1005,1008,1011,1014,1016,1018,1020,1022,1023,1023,1024,1024 };
  #define SN(a) ((a) % 360 < 90 ? SIN[(a) % 360] : (a) % 360 < 180 ? SIN[180 - (a) % 360] : (a) % 360 < 270 ? -SIN[(a) % 360 - 180] : -SIN[360 - (a) % 360])
  #define CS(a) SN((a) + 90)
  int n0 = ((a0 % 360) + 360) % 360, n1 = n0 + sweep;
  int sx = CS(n0), sy = SN(n0), ex = CS(n1), ey = SN(n1);
  int r2o = r * r, r2i = (r - thick) * (r - thick), full = sweep >= 360, small = sweep <= 180;
  for (int dy = -r; dy <= r; dy++) {
    int yy = cy + dy; if (yy < 0 || yy >= LCD_H) continue;
    for (int dx = -r; dx <= r; dx++) {
      int xx = cx + dx; if (xx < 0 || xx >= LCD_W) continue;
      int d2 = dx * dx + dy * dy; if (d2 > r2o || d2 < r2i) continue;
      if (!full) {
        long cs = (long)sx * dy - (long)sy * dx;     // cross(start, p) >= 0: p is clockwise of start
        long ce = (long)dx * ey - (long)dy * ex;     // cross(p, end)  >= 0: p is anticlockwise of end
        int in = small ? (cs >= 0 && ce >= 0) : !(cs < 0 && ce < 0);
        if (!in) continue;
      }
      volatile uint8_t *p = FB + ((uint32_t)yy * LCD_W + xx) * 3; p[0] = (uint8_t)c; p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)(c >> 16);
    }
  }
  #undef SN
  #undef CS
}

void gfx_bar(int x, int y, int w, int h, int pct, uint32_t fg, uint32_t bg) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  int f = (w - 2) * pct / 100;
  gfx_rect(x, y, w, h, C_LINE); gfx_fill(x + 1, y + 1, f, h - 2, fg); gfx_fill(x + 1 + f, y + 1, w - 2 - f, h - 2, bg);
}

// ---- BMP: 24-bit uncompressed, bottom-up (top-down with negative height also handled), nearest-neighbour fit
#define BMP_ROW ((uint8_t *)(SDRAM_BASE + 4u * 1024u * 1024u))    // scratch row buffer in SDRAM
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

int gfx_show_bmp(const char *path, char *err, size_t errn) {
  FIL f; UINT n; uint8_t hdr[54];
  if (f_open(&f, path, FA_READ) != FR_OK) { snprintf(err, errn, "cannot open %s", path); return -1; }
  if (f_read(&f, hdr, 54, &n) != FR_OK || n != 54 || hdr[0] != 'B' || hdr[1] != 'M') { f_close(&f); snprintf(err, errn, "not a BMP"); return -2; }
  uint32_t off = rd32(hdr + 10); int32_t w = (int32_t)rd32(hdr + 18), h = (int32_t)rd32(hdr + 22);
  uint16_t bpp = rd16(hdr + 28); uint32_t comp = rd32(hdr + 30);
  int topdown = h < 0; if (topdown) h = -h;
  if (bpp != 24 || (comp != 0 && comp != 3) || w <= 0 || h <= 0 || w > 4096) { f_close(&f); snprintf(err, errn, "need 24-bit uncompressed BMP (got %u bpp, comp %lu)", bpp, (unsigned long)comp); return -3; }
  uint32_t stride = ((uint32_t)w * 3 + 3) & ~3u;
  // fit: scale down if larger than the panel, never up
  int ow = w, oh = h;
  if (ow > LCD_W || oh > LCD_H) {
    if ((uint32_t)ow * LCD_H > (uint32_t)oh * LCD_W) { oh = (int)((uint32_t)h * LCD_W / (uint32_t)w); ow = LCD_W; }
    else { ow = (int)((uint32_t)w * LCD_H / (uint32_t)h); oh = LCD_H; }
  }
  int ox = (LCD_W - ow) / 2, oy = (LCD_H - oh) / 2;
  gfx_clear(RGB(0, 0, 0));
  int last_src = -1;
  for (int dy = 0; dy < oh; dy++) {
    int sy = (int)((uint32_t)dy * (uint32_t)h / (uint32_t)oh);
    int file_row = topdown ? sy : (h - 1 - sy);
    if (sy != last_src) {
      if (f_lseek(&f, off + (FSIZE_t)file_row * stride) != FR_OK || f_read(&f, BMP_ROW, stride, &n) != FR_OK || n != stride) { f_close(&f); snprintf(err, errn, "read error at row %d", sy); return -4; }
      last_src = sy;
    }
    volatile uint8_t *dst = FB + (((uint32_t)oy + dy) * LCD_W + ox) * 3;
    if (ow == w) memcpy((void *)dst, BMP_ROW, (size_t)w * 3);
    else for (int dx = 0; dx < ow; dx++) { const uint8_t *s = BMP_ROW + ((uint32_t)dx * (uint32_t)w / (uint32_t)ow) * 3; dst[dx * 3] = s[0]; dst[dx * 3 + 1] = s[1]; dst[dx * 3 + 2] = s[2]; }
  }
  f_close(&f);
  snprintf(err, errn, "%s: %ldx%ld shown at %dx%d", path, (long)w, (long)h, ow, oh);
  return 0;
}

int gfx_screenshot(const char *path) {
  FIL f; UINT n; uint8_t hdr[54] = {0};
  uint32_t img = (uint32_t)LCD_W * LCD_H * 3, total = 54 + img;
  hdr[0] = 'B'; hdr[1] = 'M'; hdr[2] = total; hdr[3] = total >> 8; hdr[4] = total >> 16; hdr[5] = total >> 24; hdr[10] = 54;
  hdr[14] = 40; hdr[18] = LCD_W & 0xFF; hdr[19] = LCD_W >> 8; hdr[22] = LCD_H & 0xFF; hdr[23] = LCD_H >> 8; hdr[26] = 1; hdr[28] = 24;
  hdr[34] = img; hdr[35] = img >> 8; hdr[36] = img >> 16; hdr[37] = img >> 24;
  if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
  if (f_write(&f, hdr, 54, &n) != FR_OK) { f_close(&f); return -2; }
  for (int y = LCD_H - 1; y >= 0; y--) {   // BMP rows are bottom-up; the framebuffer is already B,G,R and 800*3 is a multiple of 4
    if (f_write(&f, (const void *)(FB + (uint32_t)y * LCD_W * 3), LCD_W * 3, &n) != FR_OK || n != LCD_W * 3) { f_close(&f); return -3; }
  }
  f_close(&f);
  return 0;
}
