// Page-based UI for the DiaGauge FX cyberdeck.
#include "ui.h"
#include "gfx.h"
#include "storage.h"
#include "vitals.h"
#include "canbus.h"
#include "usb_device.h"
#include "video.h"
#include "version.h"
#include <stdio.h>
#include <string.h>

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
  snprintf(b, sizeof b, "SD %s  %s  CAN %s  BL %u%%", sd_mounted() ? "ok" : "--", usb_status_short(), can_up() ? (can_rx_rate() ? "rx" : "on") : "--", settings.backlight);
  gfx_text_right(LCD_W - 8, 0, 1, C_DIM, C_PANEL, b);
}

// key/value line inside a panel; value padded so a shorter new value wipes the old one
static void kv(int x, int y, const char *k, const char *v, uint32_t vc) {
  char pad[40]; snprintf(pad, sizeof pad, "%-21.21s", v);
  int x2 = gfx_text(x, y, 1, C_DIM, C_PANEL, k);
  gfx_text(x2, y, 1, vc, C_PANEL, pad);
}
static void panel(int x, int y, int w, int h, const char *title) {
  gfx_fill(x, y, w, h, C_PANEL); gfx_rect(x, y, w, h, C_LINE);
  gfx_fill(x + 1, y + 1, w - 2, 26, RGB(36, 44, 52));
  gfx_text(x + 10, y + 2, 1, C_INFO, RGB(36, 44, 52), title);
}

// ---------------------------------------------------------------- dashboard
static void dash_frame(void) {
  gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG);
  panel(8, 32, 388, 212, "SYSTEM"); panel(404, 32, 388, 212, "STORAGE"); panel(8, 252, 388, 220, "LINKS"); panel(404, 252, 388, 220, "INPUTS");
}
static void dash_update(void) {
  char v[48]; vitals_t vt; vitals_read(&vt);
  int x = 20, y = 64, dy = 26;
  kv(x, y, "MCU       ", "STM32F769NI @ 200 MHz", C_TEXT); y += dy;
  snprintf(v, sizeof v, "%lud %02luh %02lum %02lus", (unsigned long)(vt.uptime_s / 86400), (unsigned long)(vt.uptime_s / 3600 % 24), (unsigned long)(vt.uptime_s / 60 % 60), (unsigned long)(vt.uptime_s % 60));
  kv(x, y, "uptime    ", v, C_TEXT); y += dy;
  snprintf(v, sizeof v, "%lu.%03lu V", (unsigned long)(vt.vdda_mv / 1000), (unsigned long)(vt.vdda_mv % 1000)); kv(x, y, "VDDA      ", v, vt.vdda_mv > 3100 ? C_ACCENT : C_WARN); y += dy;
  snprintf(v, sizeof v, "%ld C", (long)vt.temp_c); kv(x, y, "core temp ", v, vt.temp_c < 70 ? C_TEXT : C_BAD); y += dy;
  snprintf(v, sizeof v, "%lu mV (%lu raw)", (unsigned long)vt.pc5_mv, (unsigned long)vt.pc5_raw); kv(x, y, "PC5 sense ", v, C_TEXT); y += dy;
  snprintf(v, sizeof v, "%u%% %s", settings.backlight, dimmed ? "(dimmed)" : ""); kv(x, y, "backlight ", v, C_TEXT); y += dy;
  kv(x, y, "SDRAM     ", "32 MB ok @ 0xC0000000", C_TEXT);

  x = 416; y = 64;
  kv(x, y, "microSD   ", sd_status_text(), sd_mounted() ? C_ACCENT : C_WARN); y += dy;
  uint32_t tot = 0, fre = 0; char label[24] = "";
  if (sd_mounted() && sd_fs_info(&tot, &fre, label, sizeof label) == 0) {
    snprintf(v, sizeof v, "%lu/%lu MB free", (unsigned long)fre, (unsigned long)tot); kv(x, y, "space     ", v, C_TEXT); y += dy;
    kv(x, y, "label     ", label[0] ? label : "(none)", C_TEXT); y += dy;
  } else { kv(x, y, "space     ", "-", C_DIM); y += dy; kv(x, y, "label     ", "-", C_DIM); y += dy; }
  snprintf(v, sizeof v, "PG11 = %s", sd_detect_pin() ? "high" : "low"); kv(x, y, "card sw   ", v, C_DIM); y += dy;
  uint8_t id[3] = {0}; if (qspi_ok()) qspi_id(id);
  snprintf(v, sizeof v, qspi_ok() ? "Micron 64MB %02X %02X %02X" : "not detected", id[0], id[1], id[2]); kv(x, y, "QSPI NOR  ", v, qspi_ok() ? C_ACCENT : C_BAD); y += dy;
  snprintf(v, sizeof v, "imgdir %s", settings.imgdir); kv(x, y, "settings  ", v, C_TEXT);

  x = 20; y = 284;
  snprintf(v, sizeof v, "%lu 8N1, %lu dropped", (unsigned long)link_baud(), (unsigned long)link_dropped()); kv(x, y, "USART1 J1 ", v, C_TEXT); y += dy;
  kv(x, y, "USART3    ", "PC10/11 115200 mirror", C_TEXT); y += dy;
  kv(x, y, "USB-C     ", usb_status_text(), usb_configured() ? C_ACCENT : C_DIM); y += dy;
  if (can_up()) snprintf(v, sizeof v, "%lu kbps %s", (unsigned long)can_bitrate(), can_is_silent() ? "listen-only" : "NORMAL");
  else strcpy(v, "off");
  kv(x, y, "CAN1      ", v, can_up() ? C_TEXT : C_DIM); y += dy;
  snprintf(v, sizeof v, "%lu (%lu/s), %lu err", (unsigned long)can_rx_count(), (unsigned long)can_rx_rate(), (unsigned long)can_err_count()); kv(x, y, "CAN frames", v, can_err_count() ? C_WARN : C_DIM); y += dy;
  kv(x, y, "Bluetooth ", "PA2/PA3 9600 (unused)", C_DIM);

  x = 416; y = 284;
  snprintf(v, sizeof v, "MAIN:%c  A:%c  B:%c  C:%c", input_down(BTN_MAIN) ? '#' : '.', input_down(BTN_A) ? '#' : '.', input_down(BTN_B) ? '#' : '.', input_down(BTN_C) ? '#' : '.');
  kv(x, y, "buttons   ", v, C_TEXT); y += dy;
  kv(x, y, "touch     ", touch_present() ? "Sitronix 0x55 alive" : "controller silent", touch_present() ? C_ACCENT : C_DIM); y += dy;
  kv(x, y, "RTC       ", rtc_valid() ? "set (LSE, coin cell)" : "not set (ESC _ k...)", rtc_valid() ? C_ACCENT : C_WARN); y += dy;
  snprintf(v, sizeof v, "%u s -> %u%%", settings.dim_secs, settings.dim_pct); kv(x, y, "idle dim  ", v, C_DIM); y += dy;
  kv(x, y, "MAIN btn  ", "next page / hold: act", C_DIM); y += dy;
  kv(x, y, "host      ", "ESC _ ? ESC \\ = help", C_DIM);
}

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
  if (full) { gfx_fill(0, STATUS_H, LCD_W, LCD_H - STATUS_H, C_BG); gfx_text(8, 32, 1, C_INFO, C_BG, "  ID       LEN  DATA                          AGE"); gfx_hline(8, 58, LCD_W - 16, C_LINE); }
  if (!can_up()) snprintf(b, sizeof b, "CAN1 off  -  ESC _ C500 ESC \\ starts a 500 kbps listener (PA11 RX / PA12 TX)");
  else snprintf(b, sizeof b, "CAN1 %lu kbps %s  frames %lu  rate %lu/s  errors %lu     ", (unsigned long)can_bitrate(), can_is_silent() ? "LISTEN-ONLY" : "NORMAL", (unsigned long)can_rx_count(), (unsigned long)can_rx_rate(), (unsigned long)can_err_count());
  gfx_text(8, STATUS_H + 432 - 24, 1, C_TEXT, C_BG, b);
  for (int i = 0; i < 15; i++) {
    can_frame_t f; int y = 64 + i * 24;
    if (can_last(i, &f) == 0) { char ft[64]; can_frame_text(&f, ft, sizeof ft); snprintf(b, sizeof b, "%-44s %6lu ms  ", ft, (unsigned long)(HAL_GetTick() - f.tick)); gfx_text(8, y, 1, i == 0 ? C_WHITE : C_TEXT, C_BG, b); }
    else gfx_text(8, y, 1, C_DIM, C_BG, "                                                      ");
  }
}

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
    "  C<kbps> CAN listen  Cn<kbps> normal  Cs stats  Cx <id> <hex..>",
    "  Dc <rgb>  Dr x y w h <rgb>  Dt x y s <rgb> text  (canvas page)",
    "  M usb drive mode  Mc usb serial  I raw image  T1-5 patterns  e",
    "",
    "BUTTONS: MAIN short = next page, hold = page action",
    "         A / B = previous / next item, C = page action",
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
      case PAGE_DASH: settings.page = (uint8_t)page; ui_toast(settings_save() == 0 ? "settings saved to QSPI" : "settings save FAILED"); break;
      case PAGE_TERM: console_clear(); break;
      case PAGE_IMAGES: ui_images_step(1); break;
      case PAGE_CLOCK: settings.clock_24h = !settings.clock_24h; clock_update(1); draw_bar(); break;
      case PAGE_CAN: can_reset_stats(); can_update(1); break;
      case PAGE_CANVAS: gfx_clear(RGB(0, 0, 0)); break;
      case PAGE_VIDEO: video_leave(); page_enter(); break;
      case PAGE_ABOUT: ui_set_page(PAGE_TERM); app_run_explorer(); break;
    }
  }
}
