// Text console for the DiaGauge FX panel: 66 x 19 cells of a 12x24 bitmap font below the 24 px status bar.
// Understands \r \n \b \t \f, ESC[ cursor/clear/colour sequences (a practical subset of VT100), and a private
// wrapper ESC _ <cmd> ESC \ that hands board maintenance commands to a callback. The parser always runs; painting
// only happens while the terminal page is visible, and console_redraw() repaints the buffer when it comes back.
#include "board.h"
#include "font12x24.h"
#include <string.h>

#define FB ((volatile uint8_t *)SDRAM_BASE)
#define STATUS_H 24
#define COLS (LCD_W / FONT_W)                 // 66
#define ROWS ((LCD_H - STATUS_H) / FONT_H)    // 19
#define X0   ((LCD_W - COLS * FONT_W) / 2)
#define Y0   STATUS_H

typedef struct { uint8_t r, g, b; } rgb_t;

// 16-colour palette: cool dark ground, readable primaries, bright variants
static const rgb_t PAL[16] = {
  {16,20,24},{200,70,60},{80,190,110},{220,180,70},{80,140,230},{190,110,210},{70,190,200},{200,208,216},
  {90,100,110},{255,110,100},{120,235,150},{255,220,110},{130,180,255},{230,150,250},{110,230,240},{245,248,250},
};
#define DEFAULT_FG 7
#define DEFAULT_BG 0

static int cx = 0, cy = 0, fg = DEFAULT_FG, bg = DEFAULT_BG, bold = 0, cursor_on = 1, cursor_drawn = 0, visible = 1;
static int saved_cx = 0, saved_cy = 0;
static enum { S_NORMAL, S_ESC, S_CSI, S_APC, S_APC_ESC } st = S_NORMAL;
static int params[8], nparams; static char apc[192]; static unsigned apclen;
static void (*apc_cb)(const char *) = 0;

static inline rgb_t col(int idx) { return PAL[idx & 15]; }

static void cell_paint(int c, int r, uint8_t ch, rgb_t f, rgb_t b) {
  if (ch < 32 || ch > 126) ch = '?';
  const uint16_t *g = FONT12x24[ch - 32];
  for (int y = 0; y < FONT_H; y++) {
    volatile uint8_t *p = FB + ((Y0 + r * FONT_H + y) * LCD_W + X0 + c * FONT_W) * 3;
    uint16_t bits = g[y];
    for (int x = 0; x < FONT_W; x++, p += 3) {
      rgb_t k = (bits >> (FONT_W - 1 - x)) & 1 ? f : b;
      p[0] = k.b; p[1] = k.g; p[2] = k.r;
    }
  }
}

static uint8_t text[ROWS][COLS]; static uint8_t attr[ROWS][COLS];   // attr: fg | bg<<4

static void cell_draw(int c, int r) { if (visible) cell_paint(c, r, text[r][c], col(attr[r][c] & 15), col(attr[r][c] >> 4)); }
static void cursor_hide(void) { if (cursor_drawn) { cell_draw(cx, cy); cursor_drawn = 0; } }
static void cursor_show(void) {
  if (!cursor_on || cursor_drawn || !visible) return;
  cell_paint(cx, cy, text[cy][cx], col(attr[cy][cx] >> 4), col(attr[cy][cx] & 15));
  cursor_drawn = 1;
}

static void fill_rect(int x, int y, int w, int h, rgb_t k) {
  if (!visible) return;
  for (int yy = y; yy < y + h; yy++) {
    volatile uint8_t *p = FB + (yy * LCD_W + x) * 3;
    for (int xx = 0; xx < w; xx++, p += 3) { p[0] = k.b; p[1] = k.g; p[2] = k.r; }
  }
}

void console_clear(void) {
  cursor_drawn = 0;
  memset(text, ' ', sizeof text); memset(attr, (uint8_t)(fg | bg << 4), sizeof attr);
  fill_rect(0, Y0, LCD_W, LCD_H - Y0, col(bg));
  cx = cy = 0;
  cursor_show();
}

void console_set_visible(int on) { if (!on) cursor_drawn = 0; visible = on; }

void console_redraw(void) {
  if (!visible) return;
  cursor_drawn = 0;
  fill_rect(0, Y0, LCD_W, LCD_H - Y0, col(DEFAULT_BG));
  for (int r = 0; r < ROWS; r++) for (int c = 0; c < COLS; c++) cell_draw(c, r);
  cursor_show();
}

static void scroll_up(void) {
  // move the text rows up one line in both the cell buffer and the framebuffer, then blank the last line
  memmove(text[0], text[1], sizeof text - COLS); memmove(attr[0], attr[1], sizeof attr - COLS);
  memset(text[ROWS - 1], ' ', COLS); memset(attr[ROWS - 1], (uint8_t)(fg | bg << 4), COLS);
  if (!visible) return;
  uint8_t *fb = (uint8_t *)FB;
  size_t line_bytes = (size_t)LCD_W * FONT_H * 3;
  memmove(fb + (size_t)Y0 * LCD_W * 3, fb + ((size_t)Y0 + FONT_H) * LCD_W * 3, line_bytes * (ROWS - 1));
  fill_rect(0, Y0 + (ROWS - 1) * FONT_H, LCD_W, FONT_H, col(bg));
}

static void newline(void) { cx = 0; if (++cy >= ROWS) { cy = ROWS - 1; scroll_up(); } }

static void put_char(uint8_t ch) {
  if (cx >= COLS) newline();
  text[cy][cx] = ch; attr[cy][cx] = (uint8_t)((fg + (bold && fg < 8 ? 8 : 0)) | bg << 4);
  cell_draw(cx, cy);
  cx++;
}

static void csi_final(uint8_t f) {
  int p0 = nparams > 0 ? params[0] : 0, p1 = nparams > 1 ? params[1] : 0;
  switch (f) {
    case 'H': case 'f': cy = (p0 ? p0 : 1) - 1; cx = (p1 ? p1 : 1) - 1; break;
    case 'A': cy -= p0 ? p0 : 1; break;
    case 'B': cy += p0 ? p0 : 1; break;
    case 'C': cx += p0 ? p0 : 1; break;
    case 'D': cx -= p0 ? p0 : 1; break;
    case 'J': if (p0 == 2 || p0 == 3) console_clear(); else if (p0 == 0) { for (int c = cx; c < COLS; c++) { text[cy][c] = ' '; cell_draw(c, cy); } for (int r = cy + 1; r < ROWS; r++) for (int c = 0; c < COLS; c++) { text[r][c] = ' '; cell_draw(c, r); } } break;
    case 'K': for (int c = (p0 == 1 ? 0 : cx); c < (p0 == 1 ? cx + 1 : COLS); c++) { text[cy][c] = ' '; attr[cy][c] = (uint8_t)(fg | bg << 4); cell_draw(c, cy); } break;
    case 's': saved_cx = cx; saved_cy = cy; break;
    case 'u': cx = saved_cx; cy = saved_cy; break;
    case 'm':
      if (nparams == 0) { fg = DEFAULT_FG; bg = DEFAULT_BG; bold = 0; }
      for (int i = 0; i < nparams; i++) {
        int p = params[i];
        if (p == 0) { fg = DEFAULT_FG; bg = DEFAULT_BG; bold = 0; }
        else if (p == 1) bold = 1; else if (p == 22) bold = 0;
        else if (p >= 30 && p <= 37) fg = p - 30; else if (p >= 90 && p <= 97) fg = p - 90 + 8; else if (p == 39) fg = DEFAULT_FG;
        else if (p >= 40 && p <= 47) bg = p - 40; else if (p >= 100 && p <= 107) bg = p - 100 + 8; else if (p == 49) bg = DEFAULT_BG;
        else if (p == 7) { int t = fg; fg = bg; bg = t; }
      }
      break;
    default: break;
  }
  if (cx < 0) cx = 0;
  if (cx >= COLS) cx = COLS - 1;
  if (cy < 0) cy = 0;
  if (cy >= ROWS) cy = ROWS - 1;
}

void console_set_apc_handler(void (*cb)(const char *)) { apc_cb = cb; }

void console_putc(uint8_t ch) {
  cursor_hide();
  switch (st) {
    case S_NORMAL:
      if (ch == 0x1B) { st = S_ESC; break; }
      if (ch == '\r') cx = 0;
      else if (ch == '\n') newline();
      else if (ch == '\b') { if (cx > 0) cx--; }
      else if (ch == '\t') { cx = (cx / 8 + 1) * 8; if (cx >= COLS) newline(); }
      else if (ch == '\f') console_clear();
      else if (ch >= 32 && ch < 127) put_char(ch);
      break;
    case S_ESC:
      if (ch == '[') { st = S_CSI; nparams = 0; memset(params, 0, sizeof params); }
      else if (ch == '_') { st = S_APC; apclen = 0; }
      else if (ch == 'c') { fg = DEFAULT_FG; bg = DEFAULT_BG; bold = 0; console_clear(); st = S_NORMAL; }
      else st = S_NORMAL;
      break;
    case S_CSI:
      if (ch >= '0' && ch <= '9') { if (nparams == 0) nparams = 1; params[nparams - 1] = params[nparams - 1] * 10 + (ch - '0'); }
      else if (ch == ';') { if (nparams < 8) nparams++; if (nparams == 1) nparams = 2; }
      else if (ch == '?') { /* private mode prefix: tolerate */ }
      else if (ch >= 0x40 && ch <= 0x7E) { csi_final(ch); st = S_NORMAL; }
      break;
    case S_APC:
      if (ch == 0x1B) st = S_APC_ESC;
      else if (apclen < sizeof apc - 1) apc[apclen++] = (char)ch;
      break;
    case S_APC_ESC:
      st = S_NORMAL;
      if (ch == '\\') { apc[apclen] = 0; if (apc_cb) apc_cb(apc); }
      break;
  }
  cursor_show();
}

void console_puts(const char *s) { while (*s) console_putc((uint8_t)*s++); }

void console_reset_parser(void) { st = S_NORMAL; apclen = 0; }

void console_init(void) {
  fg = DEFAULT_FG; bg = DEFAULT_BG; bold = 0; st = S_NORMAL;
  console_clear();
}
