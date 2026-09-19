// Page-based UI for the DiaGauge FX cyberdeck: status bar + dashboard, terminal, image viewer, clock, CAN monitor,
// remote canvas and about pages, driven by the front buttons or host commands.
#pragma once
#include "board.h"
#include "input.h"
#include <stddef.h>

enum { PAGE_DASH = 0, PAGE_TERM, PAGE_IMAGES, PAGE_CLOCK, PAGE_CAN, PAGE_CANVAS, PAGE_VIDEO, PAGE_ABOUT, PAGE_COUNT };
#define STATUS_H 24

void ui_init(void);
void ui_set_page(int p);
int  ui_page(void);
const char *ui_page_name(int p);
void ui_next_page(void);
void ui_prev_page(void);
void ui_tick(void);                                  // call from the main loop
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
