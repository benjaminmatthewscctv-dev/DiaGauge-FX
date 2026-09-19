// Front-panel buttons for the DiaGauge FX: PD4 (main), PC0, PC1 (active-low, pull-up) and PC3 (active-high, pull-down).
// PC2 is reserved for the touch controller interrupt. Debounced by polling; short press reports on release, long press once at 700 ms.
#pragma once
#include "board.h"

enum { BTN_MAIN = 0, BTN_A, BTN_B, BTN_C, BTN_COUNT };
typedef enum { EV_NONE = 0, EV_PRESS, EV_LONG, EV_DOWN, EV_UP } btn_ev_t;
typedef struct { uint8_t btn; btn_ev_t ev; uint32_t held_ms; } btn_event_t;

void input_init(void);
int  input_poll(btn_event_t *e);         // call often; returns 1 when an event is available
int  input_down(int btn);                // current debounced state
int  input_raw(int btn);                 // raw pin level
const char *input_name(int btn);
