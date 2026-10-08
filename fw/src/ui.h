// Page-based UI for the DiaGauge FX cyberdeck: status bar + dashboard, terminal, image viewer, clock, CAN monitor,
// remote canvas and about pages, driven by the front buttons or host commands.
#pragma once
#include "board.h"
#include "input.h"
#include <stddef.h>

enum { PAGE_DASH = 0, PAGE_TERM, PAGE_IMAGES, PAGE_CLOCK, PAGE_CAN, PAGE_CANVAS, PAGE_VIDEO, PAGE_ABOUT, PAGE_COUNT };
#define STATUS_H 24

// dashboard tiles (settings.tiles[] holds one per slot; 2x2 or 3x2 grid)
enum { TILE_SYSTEM = 0, TILE_STORAGE, TILE_LINKS, TILE_INPUTS, TILE_CLOCK, TILE_TEMP, TILE_VOLTS,
       TILE_HOST1, TILE_HOST2, TILE_HOST3, TILE_HOST4, TILE_NOTE, TILE_UPTIME,
       TILE_RPM, TILE_SPEED, TILE_COOLANT, TILE_FUEL, TILE_CARVOLTS, TILE_LOAD,   // live OBD-II car gauges (obd.h)
       TILE_COUNT };
const char *ui_tile_name(int t);
int  ui_tile_find(const char *name);                  // name or number; -1 if unknown
int  ui_set_theme(int idx);                           // applies, stores in settings, redraws; -1 if out of range
int  ui_set_layout(int tiles);                        // 4 or 6
int  ui_set_tile(int slot, int type);                 // slot 0-5
int  ui_host_value(int n, float value, float max, const char *label, const char *unit);   // n 0-3 -> host1..host4 dials
void ui_note(const char *text);                       // '|' starts a new line
void ui_host_clear(int n);                            // back to the "waiting for host" state
const char *ui_note_text(void);

void ui_init(void);
void ui_set_page(int p);
int  ui_page(void);
const char *ui_page_name(int p);
void ui_next_page(void);
void ui_prev_page(void);
void ui_tick(void);                                  // call from the main loop
void ui_can_refresh(void);                           // repaint the CAN page (after a Mode 03 DTC scan)
void ui_button(const btn_event_t *e);
void ui_activity(void);                              // any user/host input: undim, restart the idle timer
void ui_toast(const char *msg);                      // transient message in the status bar
int  ui_show_image(const char *path, char *err, size_t n);   // switches to the image page and shows the file
void ui_images_step(int dir);
void ui_apply_backlight(void);
int  ui_is_dimmed(void);

// provided by main.c
uint32_t link_baud(void);
uint32_t link_dropped(void);
void app_run_explorer(void);
