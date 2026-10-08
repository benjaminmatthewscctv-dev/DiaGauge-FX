// Page-based UI for the DiaGauge FX cyberdeck.
#include "ui.h"
#include "gfx.h"
#include "storage.h"
#include "vitals.h"
#include "canbus.h"
#include "obd.h"
#include "usb_device.h"
#include "video.h"
#include "version.h"
#include "theme.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

void console_set_visible(int on); void console_redraw(void); void console_clear(void);
void backlight_set(unsigned percent);
int  touch_present(void);

static int page = PAGE_DASH;
static uint32_t last_sec = 0, last_activity = 0, toast_until = 0, slideshow_t = 0;
static int dimmed = 0, page_dirty = 1;
static char toast[64];
static char names[48][64]; static int nimg = 0, img_idx = -1; static char img_path[96];

static const char *PAGE_NAMES[PAGE_COUNT] = { "DASHBOARD", "TERMINAL", "IMAGES", "CLOCK", "CAN BUS", "CANVAS", "VIDEO", "ABOUT" };
const char *ui_page_name(int p) { return (p >= 0 && p < PAGE_COUNT) ? PAGE_NAMES[p] : "?"; }
int ui_page(void) { return page; }
static int has_bar(int p) { return p != PAGE_IMAGES && p != PAGE_CANVAS && p != PAGE_VIDEO; }

// ---------------------------------------------------------------- status bar
static void draw_bar(void) {
  char b[80]; datetime_t t;
  gfx_fill(0, 0, LCD_W, STATUS_H, C_PANEL);
  gfx_hline(0, STATUS_H - 1, LCD_W, C_LINE);
  if (HAL_GetTick() < toast_until) gfx_text(8, 0, 1, C_WARN, C_PANEL, toast);
  else gfx_text(8, 0, 1, C_ACCENT, C_PANEL, PAGE_NAMES[page]);
  if (rtc_get(&t) == 0) { rtc_format(&t, b, sizeof b, 0, settings.clock_24h); gfx_text_center(0, 1, rtc_valid() ? C_TEXT : C_DIM, C_PANEL, b); }
  snprintf(b, sizeof b, "SD %s %s CAN %s BL %u%%", sd_mounted() ? "ok" : "--", usb_status_short(), can_up() ? (can_rx_rate() ? "rx" : "on") : "--", settings.backlight);   // single spaces: keeps clear of the centred clock
  gfx_text_right(LCD_W - 8, 0, 1, C_DIM, C_PANEL, b);
}

// key/value line inside a tile of width w; the value is padded to the tile so a shorter new value wipes the old one
static void kvw(int x, int y, int w, const char *k, const char *v, uint32_t vc) {
  char pad[40]; int n = (w - 24) / 12 - (int)strlen(k); if (n < 1) n = 1; if (n > 39) n = 39;
  snprintf(pad, sizeof pad, "%-*.*s", n, n, v);
  int x2 = gfx_text(x, y, 1, C_DIM, C_PANEL, k);
  gfx_text(x2, y, 1, vc, C_PANEL, pad);
}
// tile frame: panel, header band in the theme's head colour with a 3 px stripe and title in the tile's own colour
static void panel(int x, int y, int w, int h, const char *title, uint32_t col) {
  gfx_fill(x, y, w, h, C_PANEL); gfx_rect(x, y, w, h, C_LINE);
  gfx_fill(x + 1, y + 1, w - 2, 28, C_HEAD); gfx_fill(x + 1, y + 1, w - 2, 3, col);
  gfx_text(x + 10, y + 4, 1, col, C_HEAD, title);
}
// float to text without printf's %f (not linked): dec = 0..2 decimals
static void fmtf(char *out, size_t n, float v, int dec) {
  int neg = v < 0; if (neg) v = -v;
  long scale = dec >= 2 ? 100 : dec == 1 ? 10 : 1; long t = (long)(v * (float)scale + 0.5f);
  if (dec) snprintf(out, n, "%s%ld.%0*ld", neg ? "-" : "", t / scale, dec, t % scale); else snprintf(out, n, "%s%ld", neg ? "-" : "", t);
}
static void uptime_text(char *v, size_t n, uint32_t s) {
  snprintf(v, n, "%lud %02lu:%02lu:%02lu", (unsigned long)(s / 86400), (unsigned long)(s / 3600 % 24), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
}

// ---------------------------------------------------------------- dashboard: a themed grid of tiles
static const char *TILE_NAMES[TILE_COUNT] = { "system", "storage", "links", "inputs", "clock", "temp", "volts", "host1", "host2", "host3", "host4", "note", "uptime",
                                              "rpm", "speed", "coolant", "fuel", "carvolts", "load" };
const char *ui_tile_name(int t) { return (t >= 0 && t < TILE_COUNT) ? TILE_NAMES[t] : "?"; }
int ui_tile_find(const char *n) {
  if (!n || !*n) return -1;
  if (*n >= '0' && *n <= '9') { int i = atoi(n); return (i >= 0 && i < TILE_COUNT) ? i : -1; }
  for (int i = 0; i < TILE_COUNT; i++) if (strncmp(n, TILE_NAMES[i], strlen(TILE_NAMES[i])) == 0) return i;
  return -1;
}
typedef struct { float value, max; char label[20], unit[6]; uint8_t set; } hostv_t;
static hostv_t hostv[4];
static char note_text[120];

static int ntiles(void) { return settings.layout == 6 ? 6 : 4; }
static void tile_rect(int i, int *x, int *y, int *w, int *h) {
  int cols = ntiles() == 6 ? 3 : 2;
  *w = cols == 3 ? 256 : 388; *h = 216;
  *x = 8 + (i % cols) * (*w + 8); *y = 32 + (i / cols) * 224;
}
static uint32_t tile_color(int i) { static const int idx[6] = { 9, 6, 7, 9, 6, 7 }; return theme_c[idx[i % 6]]; }   // info, accent, warn ...

// a 270-degree dial: track ring, value ring in `col`, big number and a label inside
static void dial(int x, int y, int w, int h, float v, float lo, float hi, const char *big, const char *label, uint32_t col) {
  // ring centred a little high so the label fits under its open bottom (the arc ends at 45 degrees: nothing below cy + 0.71 r)
  int cx = x + w / 2, cy = y + 32 + (h - 32) / 2 - 4;
  int r = ((w < h - 32) ? w : h - 32) / 2 - 10; if (r > 82) r = 82;
  float f = (hi > lo) ? (v - lo) / (hi - lo) : 0; if (f < 0) f = 0; if (f > 1) f = 1;
  gfx_arc(cx, cy, r, 14, 135, 405, C_LINE);
  int sweep = (int)(270.0f * f + 0.5f);
  if (sweep > 0) gfx_arc(cx, cy, r, 14, 135, 135 + sweep, col);
  int hw = r - 20;                                                                // inner chord at the number rows
  gfx_fill(cx - hw, cy - 26, 2 * hw, 52, C_PANEL);
  int sc = 2, bw = gfx_text_width(2, big);
  if (bw > 2 * hw) { sc = 1; bw = gfx_text_width(1, big); }                      // long values drop to the small size
  gfx_text(cx - bw / 2, cy - 24 + (sc == 1 ? 12 : 0), sc, C_WHITE, C_PANEL, big);
  int ly = cy + r - 20, lhw = w / 2 - 12;                                         // label row: below the ring ends, full tile width
  gfx_fill(cx - lhw, ly, 2 * lhw, 24, C_PANEL);
  char lab[24]; int maxc = (2 * lhw) / 12; if (maxc > 23) maxc = 23; snprintf(lab, sizeof lab, "%.*s", maxc, label);
  int lw = gfx_text_width(1, lab); gfx_text(cx - lw / 2, ly, 1, C_DIM, C_PANEL, lab);
}

static void tile_content(int i, int type, int x, int y, int w, int h) {
  char v[48]; vitals_t vt; datetime_t t;
  int cx = x + 12, cy = y + 34, dy = 26;
  switch (type) {
    case TILE_SYSTEM:
      vitals_read(&vt);
      kvw(cx, cy, w, "MCU     ", "STM32F769 200MHz", C_TEXT); cy += dy;
      uptime_text(v, sizeof v, vt.uptime_s); kvw(cx, cy, w, "uptime  ", v, C_TEXT); cy += dy;
      snprintf(v, sizeof v, "%lu.%03lu V", (unsigned long)(vt.vdda_mv / 1000), (unsigned long)(vt.vdda_mv % 1000)); kvw(cx, cy, w, "VDDA    ", v, vt.vdda_mv > 3100 ? C_ACCENT : C_WARN); cy += dy;
      snprintf(v, sizeof v, "%ld C", (long)vt.temp_c); kvw(cx, cy, w, "core    ", v, vt.temp_c < 70 ? C_TEXT : C_BAD); cy += dy;
      snprintf(v, sizeof v, "%lu mV", (unsigned long)vt.pc5_mv); kvw(cx, cy, w, "PC5     ", v, C_TEXT); cy += dy;
      snprintf(v, sizeof v, "%u%% %s", settings.backlight, dimmed ? "(dim)" : ""); kvw(cx, cy, w, "backlt  ", v, C_TEXT); cy += dy;
      kvw(cx, cy, w, "SDRAM   ", "32 MB @ C0000000", C_TEXT);
      break;
    case TILE_STORAGE: {
      kvw(cx, cy, w, "microSD ", sd_status_text(), sd_mounted() ? C_ACCENT : C_WARN); cy += dy;
      uint32_t tot = 0, fre = 0; char label[24] = "";
      if (sd_mounted() && sd_fs_info(&tot, &fre, label, sizeof label) == 0) {
        snprintf(v, sizeof v, "%lu/%lu MB", (unsigned long)fre, (unsigned long)tot); kvw(cx, cy, w, "free    ", v, C_TEXT); cy += dy;
        kvw(cx, cy, w, "label   ", label[0] ? label : "(none)", C_TEXT); cy += dy;
      } else { kvw(cx, cy, w, "free    ", "-", C_DIM); cy += dy; kvw(cx, cy, w, "label   ", "-", C_DIM); cy += dy; }
      snprintf(v, sizeof v, "PG11 %s", sd_detect_pin() ? "high" : "low"); kvw(cx, cy, w, "card sw ", v, C_DIM); cy += dy;
      uint8_t id[3] = {0}; if (qspi_ok()) qspi_id(id);
      snprintf(v, sizeof v, qspi_ok() ? "64MB %02X%02X%02X" : "missing", id[0], id[1], id[2]); kvw(cx, cy, w, "QSPI    ", v, qspi_ok() ? C_ACCENT : C_BAD); cy += dy;
      kvw(cx, cy, w, "imgdir  ", settings.imgdir, C_TEXT);
    } break;
    case TILE_LINKS:
      snprintf(v, sizeof v, "%lu, %lu drop", (unsigned long)link_baud(), (unsigned long)link_dropped()); kvw(cx, cy, w, "J1 uart ", v, C_TEXT); cy += dy;
      kvw(cx, cy, w, "USART3  ", "PC10/11 115200", C_TEXT); cy += dy;
      kvw(cx, cy, w, "USB-C   ", usb_status_text(), usb_configured() ? C_ACCENT : C_DIM); cy += dy;
      if (can_up()) snprintf(v, sizeof v, "%lu k %s", (unsigned long)can_bitrate(), can_is_silent() ? "listen" : "NORMAL"); else strcpy(v, "off");
      kvw(cx, cy, w, "CAN1    ", v, can_up() ? C_TEXT : C_DIM); cy += dy;
      snprintf(v, sizeof v, "%lu (%lu/s) %lu err", (unsigned long)can_rx_count(), (unsigned long)can_rx_rate(), (unsigned long)can_err_count()); kvw(cx, cy, w, "frames  ", v, can_err_count() ? C_WARN : C_DIM); cy += dy;
      kvw(cx, cy, w, "BT uart ", "PA2/PA3 9600", C_DIM);
      break;
    case TILE_INPUTS:
      snprintf(v, sizeof v, "M:%c A:%c B:%c C:%c", input_down(BTN_MAIN) ? '#' : '.', input_down(BTN_A) ? '#' : '.', input_down(BTN_B) ? '#' : '.', input_down(BTN_C) ? '#' : '.');
      kvw(cx, cy, w, "buttons ", v, C_TEXT); cy += dy;
      kvw(cx, cy, w, "touch   ", touch_present() ? "alive" : "silent", touch_present() ? C_ACCENT : C_DIM); cy += dy;
      kvw(cx, cy, w, "RTC     ", rtc_valid() ? "set (LSE)" : "not set", rtc_valid() ? C_ACCENT : C_WARN); cy += dy;
      snprintf(v, sizeof v, "%u s -> %u%%", settings.dim_secs, settings.dim_pct); kvw(cx, cy, w, "dim     ", v, C_DIM); cy += dy;
      kvw(cx, cy, w, "C btn   ", "next theme", C_DIM); cy += dy;
      kvw(cx, cy, w, "hold M  ", "save settings", C_DIM);
      break;
    case TILE_CLOCK: {
      int sc = w >= 380 ? 3 : 2;
      gfx_fill(x + 2, y + 30, w - 4, h - 32, C_PANEL);
      if (rtc_get(&t)) { gfx_text(cx, cy + 40, 1, C_BAD, C_PANEL, "RTC unavailable"); break; }
      rtc_format(&t, v, sizeof v, 0, settings.clock_24h);
      int tw = gfx_text_width(sc, v); gfx_text(x + (w - tw) / 2, y + 60, sc, rtc_valid() ? C_WHITE : C_DIM, C_PANEL, v);
      snprintf(v, sizeof v, "%04u-%02u-%02u", t.year, t.month, t.day);
      tw = gfx_text_width(1, v); gfx_text(x + (w - tw) / 2, y + 60 + 24 * sc + 14, 1, C_INFO, C_PANEL, v);
      if (!rtc_valid()) { tw = gfx_text_width(1, "clock not set"); gfx_text(x + (w - tw) / 2, y + h - 34, 1, C_WARN, C_PANEL, "clock not set"); }
    } break;
    case TILE_TEMP:
      vitals_read(&vt); snprintf(v, sizeof v, "%ld C", (long)vt.temp_c);
      dial(x, y, w, h, (float)vt.temp_c, 0, 100, v, "core temperature", vt.temp_c >= 85 ? C_BAD : vt.temp_c >= 70 ? C_WARN : C_ACCENT);
      break;
    case TILE_VOLTS:
      vitals_read(&vt); fmtf(v, sizeof v, (float)vt.vdda_mv / 1000.0f, 2); strcat(v, "V");
      dial(x, y, w, h, (float)vt.vdda_mv, 2500, 3600, v, "VDDA supply, volts", vt.vdda_mv < 3000 ? C_WARN : C_ACCENT);
      break;
    case TILE_HOST1: case TILE_HOST2: case TILE_HOST3: case TILE_HOST4: {
      hostv_t *hv = &hostv[type - TILE_HOST1];
      if (!hv->set) {
        gfx_fill(x + 2, y + 30, w - 4, h - 32, C_PANEL);
        // hints stay under 19 characters: a narrow tile holds 232 px of text and anything longer spills into the gap
        gfx_text(cx, cy + 30, 1, C_DIM, C_PANEL, "waiting for host:");
        snprintf(v, sizeof v, "ESC _ ov%d <value>", type - TILE_HOST1 + 1); gfx_text(cx, cy + 56, 1, C_DIM, C_PANEL, v);
        gfx_text(cx, cy + 82, 1, C_DIM, C_PANEL, "[max] [label]");
        break;
      }
      fmtf(v, sizeof v, hv->value, (hv->max <= 10) ? 2 : (hv->max <= 100) ? 1 : 0);
      char lab[28]; snprintf(lab, sizeof lab, "%s%s%s", hv->label[0] ? hv->label : "host value", hv->unit[0] ? " " : "", hv->unit);
      float f = hv->max > 0 ? hv->value / hv->max : 0;
      dial(x, y, w, h, hv->value, 0, hv->max, v, lab, f >= 0.95f ? C_BAD : f >= 0.8f ? C_WARN : tile_color(i));
    } break;
    case TILE_NOTE: {
      gfx_fill(x + 2, y + 30, w - 4, h - 32, C_PANEL);
      int cols = (w - 24) / 12, line = 0; const char *p = note_text;
      if (!*p) { gfx_text(cx, cy + 30, 1, C_DIM, C_PANEL, "ESC _ on<text>"); gfx_text(cx, cy + 56, 1, C_DIM, C_PANEL, "| = new line"); break; }
      while (*p && line < 6) {
        char seg[64]; int k = 0;
        while (*p && *p != '|' && k < cols && k < 63) seg[k++] = *p++;
        seg[k] = 0; if (*p == '|') p++;
        gfx_text(cx, cy + line * dy, 1, line == 0 ? C_WHITE : C_TEXT, C_PANEL, seg); line++;
      }
    } break;
    case TILE_RPM: case TILE_SPEED: case TILE_COOLANT: case TILE_FUEL: case TILE_CARVOLTS: case TILE_LOAD: {
      // live car gauges from the OBD-II link (obd.c): a 270-degree dial each, red-lined where it matters
      float val = 0, lo = 0, hi = 100; const char *lab = ""; uint32_t bit = 0; int dec = 0;
      switch (type) {
        case TILE_RPM:      val = obd_live.rpm;          hi = 8000; lab = "engine RPM";    bit = OBD_RPM; break;
        case TILE_SPEED:    val = obd_live.speed_kmh;    hi = 240;  lab = "speed km/h";    bit = OBD_SPEED; break;
        case TILE_COOLANT:  val = obd_live.coolant_c; lo = -40; hi = 150; lab = "coolant C"; bit = OBD_COOLANT; break;
        case TILE_FUEL:     val = obd_live.fuel_pct;     hi = 100;  lab = "fuel %";        bit = OBD_FUEL; break;
        case TILE_CARVOLTS: val = obd_live.volts; lo = 8; hi = 16;  lab = "battery V";     bit = OBD_VOLTS; dec = 1; break;
        default:            val = obd_live.load_pct;     hi = 100;  lab = "engine load %"; bit = OBD_LOAD; break;
      }
      if (!obd_live_on() || !(obd_live.ok & bit)) {
        gfx_fill(x + 2, y + 30, w - 4, h - 32, C_PANEL);
        gfx_text(cx, cy + 30, 1, C_DIM, C_PANEL, obd_live_on() ? "no data from car" : "car link off");
        gfx_text(cx, cy + 56, 1, C_DIM, C_PANEL, obd_live_on() ? "engine on? Cn500?" : "ESC _ Cn500 + Cl");
        break;
      }
      fmtf(v, sizeof v, val, dec);
      uint32_t col = tile_color(i);
      if (type == TILE_COOLANT && val >= 110) col = C_BAD;
      else if (type == TILE_RPM && val >= 6500) col = C_BAD;
      else if (type == TILE_CARVOLTS && (val < 12.0f || val > 15.0f)) col = C_WARN;
      else if (type == TILE_FUEL && val <= 10) col = C_WARN;
      dial(x, y, w, h, val, lo, hi, v, lab, col);
    } break;
    case TILE_UPTIME: {
      vitals_read(&vt); int sc = w >= 380 ? 3 : 2; uint32_t days = vt.uptime_s / 86400;
      gfx_fill(x + 2, y + 30, w - 4, h - 32, C_PANEL);
      snprintf(v, sizeof v, "%02lu:%02lu:%02lu", (unsigned long)(vt.uptime_s / 3600 % 24), (unsigned long)(vt.uptime_s / 60 % 60), (unsigned long)(vt.uptime_s % 60));
      int tw = gfx_text_width(sc, v); if (tw > w - 8) { sc = 1; tw = gfx_text_width(sc, v); }
      gfx_text(x + (w - tw) / 2, y + 60, sc, C_WHITE, C_PANEL, v);
      if (days) snprintf(v, sizeof v, "+ %lu day%s, since power-on", (unsigned long)days, days == 1 ? "" : "s"); else strcpy(v, "since power-on");
      tw = gfx_text_width(1, v); gfx_text(x + (w - tw) / 2, y + 60 + 24 * sc + 14, 1, C_DIM, C_PANEL, v);
    } break;
  }
}
static void tile_draw(int i, int full) {
  int x, y, w, h; tile_rect(i, &x, &y, &w, &h);
  int type = settings.tiles[i] < TILE_COUNT ? settings.tiles[i] : TILE_SYSTEM;
  if (full) { char title[24]; const char *n = TILE_NAMES[type]; int k = 0; for (; n[k] && k < 23; k++) title[k] = (n[k] >= 'a' && n[k] <= 'z') ? (char)(n[k] - 32) : n[k]; title[k] = 0; panel(x, y, w, h, title, tile_color(i)); }
  tile_content(i, type, x, y, w, h);
}
static void dash_frame(void) {
  gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG);
  for (int i = 0; i < ntiles(); i++) tile_draw(i, 1);
}
static void dash_update(void) { for (int i = 0; i < ntiles(); i++) tile_draw(i, 0); }

int ui_set_theme(int idx) {
  if (idx < 0 || idx >= THEME_COUNT) return -1;
  settings.theme = (uint8_t)idx; theme_apply(idx); page_dirty = 1;
  return idx;
}
int ui_set_layout(int tiles) {
  if (tiles != 4 && tiles != 6) return -1;
  settings.layout = (uint8_t)tiles; if (page == PAGE_DASH) page_dirty = 1;
  return tiles;
}
int ui_set_tile(int slot, int type) {
  if (slot < 0 || slot > 5 || type < 0 || type >= TILE_COUNT) return -1;
  settings.tiles[slot] = (uint8_t)type; if (page == PAGE_DASH) page_dirty = 1;
  return type;
}
static void tiles_refresh(int type) { if (page != PAGE_DASH) return; for (int i = 0; i < ntiles(); i++) if (settings.tiles[i] == type) tile_draw(i, 1); }   // full: the tile may change shape (waiting text -> dial)
int ui_host_value(int n, float value, float max, const char *label, const char *unit) {
  if (n < 0 || n > 3) return -1;
  hostv_t *hv = &hostv[n]; hv->value = value; hv->max = max > 0 ? max : 100; hv->set = 1;
  if (label && *label) { strncpy(hv->label, label, sizeof hv->label - 1); hv->label[sizeof hv->label - 1] = 0; }
  if (unit) { strncpy(hv->unit, unit, sizeof hv->unit - 1); hv->unit[sizeof hv->unit - 1] = 0; }
  tiles_refresh(TILE_HOST1 + n);
  return n;
}
void ui_note(const char *text) {
  size_t k = 0;                                                     // control characters (a host's CR/LF) are dropped, '|' kept as the line break
  for (const char *p = text ? text : ""; *p && k < sizeof note_text - 1; p++) if ((uint8_t)*p >= 32) note_text[k++] = *p;
  note_text[k] = 0;
  tiles_refresh(TILE_NOTE);
}
void ui_host_clear(int n) { if (n < 0 || n > 3) return; memset(&hostv[n], 0, sizeof hostv[n]); tiles_refresh(TILE_HOST1 + n); }
const char *ui_note_text(void) { return note_text; }

// ---------------------------------------------------------------- clock
static void clock_update(int full) {
  char b[40]; datetime_t t;
  if (full) gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG);
  if (rtc_get(&t)) { gfx_text_center(220, 2, C_BAD, C_BG, "RTC unavailable"); return; }
  rtc_format(&t, b, sizeof b, 0, settings.clock_24h);
  int sc = settings.clock_24h ? 5 : 4;
  gfx_text_center(150, sc, rtc_valid() ? C_WHITE : C_DIM, C_BG, b);
  static const char *DN[] = { "", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
  snprintf(b, sizeof b, "%s %04u-%02u-%02u", (t.wday >= 1 && t.wday <= 7) ? DN[t.wday] : "", t.year, t.month, t.day);
  gfx_text_center(300, 2, C_INFO, C_BG, b);
  if (!rtc_valid()) gfx_text_center(380, 1, C_WARN, C_BG, "clock not set - send  ESC _ k YYYYMMDDhhmmss ESC \\  from the host");
  else gfx_text_center(380, 1, C_DIM, C_BG, settings.clock_24h ? "long press: 12-hour" : "long press: 24-hour");
}

// ---------------------------------------------------------------- CAN monitor
static void can_update(int full) {
  char b[96];
  if (obd_count() > 0) {   // show the last Mode-03 scan instead of the raw monitor (Cd, or the page action on a live bus)
    if (full) gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG);
    gfx_text(8, 32, 1, C_ACCENT, C_BG, "Stored DTCs - OBD-II Mode 03");
    gfx_hline(8, 58, LCD_W - 16, C_LINE);
    int y = 64;
    for (int i = 0; i < obd_count() && i < 14; i++) {
      const char *c, *d; obd_get(i, &c, &d);
      snprintf(b, sizeof b, "%-6s %s", c, d); if (strlen(b) > 72) b[72] = 0;
      gfx_text(8, y, 1, C_TEXT, C_BG, b); y += 26;
    }
    snprintf(b, sizeof b, "%s   -   C / hold MAIN: rescan", obd_message());
    gfx_text(8, STATUS_H + 432 - 24, 1, C_INFO, C_BG, b);
    return;
  }
  if (full) { gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG); gfx_text(8, 32, 1, C_INFO, C_BG, "  ID       LEN  DATA                          AGE"); gfx_hline(8, 58, LCD_W - 16, C_LINE); }
  if (!can_up()) snprintf(b, sizeof b, "CAN1 off  -  ESC _ C500 ESC \\ starts a 500 kbps listener (PA11 RX / PA12 TX)");
  else snprintf(b, sizeof b, "CAN1 %lu kbps %s  frames %lu  rate %lu/s  err %lu  %s", (unsigned long)can_bitrate(), can_is_silent() ? "LISTEN-ONLY" : "NORMAL", (unsigned long)can_rx_count(), (unsigned long)can_rx_rate(), (unsigned long)can_err_count(), can_is_silent() ? "" : "- C: read DTCs");
  gfx_text(8, STATUS_H + 432 - 24, 1, C_TEXT, C_BG, b);
  for (int i = 0; i < 15; i++) {
    can_frame_t f; int y = 64 + i * 24;
    if (can_last(i, &f) == 0) { char ft[64]; can_frame_text(&f, ft, sizeof ft); snprintf(b, sizeof b, "%-44s %6lu ms  ", ft, (unsigned long)(HAL_GetTick() - f.tick)); gfx_text(8, y, 1, i == 0 ? C_WHITE : C_TEXT, C_BG, b); }
    else gfx_text(8, y, 1, C_DIM, C_BG, "                                                      ");
  }
}
void ui_can_refresh(void) { if (page == PAGE_CAN) can_update(1); }

// ---------------------------------------------------------------- images
static void images_scan(void) {
  nimg = sd_scan_bmp(settings.imgdir, names, 48);
  if (nimg == 0) nimg = sd_scan_bmp("/", names, 48), strcpy(img_path, "/"); else snprintf(img_path, sizeof img_path, "%s/", settings.imgdir);
  if (img_idx >= nimg) img_idx = nimg ? 0 : -1;
  if (img_idx < 0 && nimg) img_idx = 0;
}
static void images_show(void) {
  char err[96], path[160];
  if (nimg == 0 || img_idx < 0) {
    gfx_clear(C_BG);
    gfx_text_center(200, 2, C_DIM, C_BG, "no .bmp images");
    snprintf(err, sizeof err, "%s: put 24-bit BMP files in %s on the microSD", sd_mounted() ? "SD ok" : "SD not mounted", settings.imgdir);
    gfx_text_center(260, 1, C_DIM, C_BG, err);
    gfx_text_center(300, 1, C_DIM, C_BG, "or upload one:  ESC _ U/images/a.bmp <bytes> ESC \\   then the raw file");
    return;
  }
  snprintf(path, sizeof path, "%s%s", img_path, names[img_idx]);
  if (gfx_show_bmp(path, err, sizeof err)) { gfx_clear(C_BG); gfx_text_center(220, 1, C_BAD, C_BG, err); }
  snprintf(err, sizeof err, "%d/%d %s", img_idx + 1, nimg, names[img_idx]);
  gfx_text(4, LCD_H - 26, 1, C_DIM, GFX_TRANSPARENT, err);
  slideshow_t = HAL_GetTick();
}
void ui_images_step(int dir) { if (page != PAGE_IMAGES) ui_set_page(PAGE_IMAGES); if (nimg) { img_idx = (img_idx + dir + nimg) % nimg; images_show(); } }
int ui_show_image(const char *path, char *err, size_t n) {
  if (page != PAGE_IMAGES) { page = PAGE_IMAGES; console_set_visible(0); images_scan(); }
  int r = gfx_show_bmp(path, err, n);
  if (r) { gfx_clear(C_BG); gfx_text_center(220, 1, C_BAD, C_BG, err); }
  slideshow_t = HAL_GetTick(); page_dirty = 0;
  return r;
}

// ---------------------------------------------------------------- about
static void about_draw(void) {
  static const char *L[] = {   // 66 columns max
    "DiaGauge FX cyberdeck - salvaged gauge, board DIAGAUGE_FX_MP01 R2",
    "STM32F769NIH6 M7 200 MHz, 2 MB flash, 512 KB RAM, 32 MB SDRAM",
    "64 MB QSPI NOR, 800x480 RGB888 LTDC panel, microSD, USB-C, CAN",
    "",
    "HOST: ESC _ <cmd> ESC \\  on J1 serial (to 921600) or USB CDC",
    "  ? help   G<n> page  g/gg next/prev  b<0-7> backlight  d<s> dim",
    "  k<YYYYMMDDhhmmss> set clock  K clock  m vitals  S stats  x save",
    "  L<dir> list  R<file> cat  F<file> download  U<file> <n> upload",
    "  V<file> view BMP  Y<file> screenshot  Q<hex> <n> QSPI  q backup",
    "  C<kbps> CAN listen  Cn<kbps> normal  Cs stats  Cx send  Cd DTCs",
    "  Cl live  Cv values  Cq PIDs  Ci VIN  Cg log  Cd/7/a codes  Cc! clear",
    "  Cu UDS: s scan  e sel  n3 sess  r<DID>  c codes  k! clr  d DIDs  a all",
    "  Dc <rgb>  Dr x y w h <rgb>  Dt x y s <rgb> text  (canvas page)",
    "  M usb drive mode  Mc usb serial  I raw image  T1-5 patterns  e",
    "  ot<theme> ol<4|6> os<slot> <tile> ov<n> <val> on<note> oc<slot>",
    "BUTTONS: MAIN short = next page, hold = page action / save",
    "         A / B = previous / next item, C = page action / theme",
    "",
    "Built with Claude Code for BiMO. Firmware " FW_VERSION ", " __DATE__,
  };
  gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG);
  for (unsigned i = 0; i < sizeof L / sizeof L[0]; i++) gfx_text(8, 32 + (int)i * 26, 1, i == 0 ? C_ACCENT : (L[i][0] == ' ' ? C_TEXT : C_INFO), C_BG, L[i]);
}

// ---------------------------------------------------------------- page switching
static void page_enter(void) {
  console_set_visible(page == PAGE_TERM);
  switch (page) {
    case PAGE_DASH: dash_frame(); dash_update(); break;
    case PAGE_TERM: gfx_fill(0, 0, LCD_W, LCD_H, C_BG); console_redraw(); break;
    case PAGE_IMAGES: images_scan(); images_show(); break;
    case PAGE_CLOCK: clock_update(1); break;
    case PAGE_CAN: can_update(1); break;
    case PAGE_CANVAS: gfx_clear(RGB(0, 0, 0)); gfx_text_center(220, 1, C_DIM, GFX_TRANSPARENT, "canvas: the host draws here (ESC _ D... ESC \\) or sends a raw image (ESC _ I ESC \\)"); break;
    case PAGE_VIDEO:
      if (!video_playing()) {
        gfx_clear(RGB(0, 0, 0));
        gfx_text_center(200, 2, C_DIM, GFX_TRANSPARENT, "VIDEO");
        gfx_text_center(260, 1, C_DIM, GFX_TRANSPARENT, "deck.py stream <video or screen>   or   deck.py play /videos/clip.avi");
        gfx_text_center(290, 1, C_DIM, GFX_TRANSPARENT, "hold MAIN to stop playback, short press for the next page");
      }
      break;
    case PAGE_ABOUT: about_draw(); break;
  }
  if (has_bar(page)) draw_bar();
  page_dirty = 0;
}
void ui_set_page(int p) {
  if (p < 0 || p >= PAGE_COUNT) return;
  if (page == PAGE_VIDEO && p != PAGE_VIDEO) video_leave();   // stop playback, show the UI buffer again
  page = p; page_enter();
}
void ui_next_page(void) { ui_set_page((page + 1) % PAGE_COUNT); }
void ui_prev_page(void) { ui_set_page((page + PAGE_COUNT - 1) % PAGE_COUNT); }

void ui_apply_backlight(void) { backlight_set(dimmed ? settings.dim_pct : settings.backlight); }
int ui_is_dimmed(void) { return dimmed; }
void ui_activity(void) { last_activity = HAL_GetTick(); if (dimmed) { dimmed = 0; ui_apply_backlight(); } }
void ui_toast(const char *msg) { strncpy(toast, msg, sizeof toast - 1); toast[sizeof toast - 1] = 0; toast_until = HAL_GetTick() + 3000; if (has_bar(page)) draw_bar(); }

void ui_init(void) {
  last_activity = HAL_GetTick();
  theme_apply(settings.theme < THEME_COUNT ? settings.theme : THEME_DECK);
  ui_set_page(settings.page < PAGE_COUNT ? settings.page : PAGE_DASH);
}

void ui_tick(void) {
  uint32_t now = HAL_GetTick();
  if (page_dirty) page_enter();
  if (settings.dim_secs && !dimmed && now - last_activity > (uint32_t)settings.dim_secs * 1000) { dimmed = 1; ui_apply_backlight(); }
  if (page == PAGE_IMAGES && settings.slideshow_secs && nimg > 1 && now - slideshow_t > (uint32_t)settings.slideshow_secs * 1000) ui_images_step(1);
  if (now - last_sec >= 1000) {
    last_sec = now;
    if (has_bar(page)) draw_bar();
    if (page == PAGE_DASH) dash_update();
    else if (page == PAGE_CLOCK) clock_update(0);
    else if (page == PAGE_CAN) can_update(0);
  } else if (page == PAGE_CAN && (now & 0xFF) == 0) can_update(0);   // faster refresh while frames stream in
  else if (page == PAGE_DASH && obd_live_on() && (now & 0xFF) == 0) dash_update();   // car gauges move ~4x a second
}

void ui_button(const btn_event_t *e) {
  ui_activity();
  if (e->ev == EV_DOWN || e->ev == EV_UP) { if (page == PAGE_DASH) dash_update(); return; }
  if (e->btn == BTN_MAIN && e->ev == EV_PRESS) { ui_next_page(); return; }
  if (e->btn == BTN_A && e->ev == EV_PRESS) { if (page == PAGE_IMAGES) ui_images_step(-1); else ui_prev_page(); return; }
  if (e->btn == BTN_B && e->ev == EV_PRESS) { if (page == PAGE_IMAGES) ui_images_step(1); else ui_next_page(); return; }
  // long press on MAIN, or any press of C: the page action
  if ((e->btn == BTN_MAIN && e->ev == EV_LONG) || (e->btn == BTN_C && e->ev == EV_PRESS)) {
    switch (page) {
      case PAGE_DASH:
        if (e->btn == BTN_C) {   // C steps through the themes; hold MAIN to keep one
          char m[48]; ui_set_theme((settings.theme + 1) % THEME_COUNT);
          snprintf(m, sizeof m, "theme: %s  (hold MAIN to save)", theme_name(settings.theme)); ui_toast(m);
        } else { settings.page = (uint8_t)page; ui_toast(settings_save() == 0 ? "settings saved to QSPI" : "settings save FAILED"); }
        break;
      case PAGE_TERM: console_clear(); break;
      case PAGE_IMAGES: ui_images_step(1); break;
      case PAGE_CLOCK: settings.clock_24h = !settings.clock_24h; clock_update(1); draw_bar(); break;
      case PAGE_CAN:
        if (can_up() && !can_is_silent()) { obd_scan(); can_update(1); ui_toast(obd_message()); }   // live bus: read DTCs
        else { can_reset_stats(); obd_clear(); can_update(1); }                                       // otherwise clear/reset
        break;
      case PAGE_CANVAS: gfx_clear(RGB(0, 0, 0)); break;
      case PAGE_VIDEO: video_leave(); page_enter(); break;
      case PAGE_ABOUT: ui_set_page(PAGE_TERM); app_run_explorer(); break;
    }
  }
}
