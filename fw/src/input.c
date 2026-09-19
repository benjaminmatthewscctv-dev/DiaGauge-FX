// Debounced button input for the DiaGauge FX.
#include "input.h"

typedef struct { GPIO_TypeDef *port; uint16_t pin; uint8_t active_high; const char *name; } btn_t;
static const btn_t btns[BTN_COUNT] = {
  { GPIOD, GPIO_PIN_4, 0, "MAIN" }, { GPIOC, GPIO_PIN_0, 0, "A" }, { GPIOC, GPIO_PIN_1, 0, "B" }, { GPIOC, GPIO_PIN_3, 1, "C" },
};
static uint8_t stable[BTN_COUNT], cand[BTN_COUNT], long_sent[BTN_COUNT];
static uint32_t cand_t[BTN_COUNT], down_t[BTN_COUNT], last_poll = 0;
static btn_event_t queue[8]; static unsigned qh = 0, qt = 0;
#define DEBOUNCE_MS 25
#define LONG_MS 700

static void push(uint8_t b, btn_ev_t ev, uint32_t held) { unsigned n = (qh + 1) % 8; if (n != qt) { queue[qh].btn = b; queue[qh].ev = ev; queue[qh].held_ms = held; qh = n; } }

int input_raw(int b) { return HAL_GPIO_ReadPin(btns[b].port, btns[b].pin); }
static int pressed_now(int b) { int v = input_raw(b); return btns[b].active_high ? v : !v; }
int input_down(int b) { return stable[b]; }
const char *input_name(int b) { return btns[b].name; }

void input_init(void) {
  __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_GPIOD_CLK_ENABLE();
  for (int i = 0; i < BTN_COUNT; i++) {
    GPIO_InitTypeDef g = {0}; g.Pin = btns[i].pin; g.Mode = GPIO_MODE_INPUT; g.Pull = btns[i].active_high ? GPIO_PULLDOWN : GPIO_PULLUP;
    HAL_GPIO_Init(btns[i].port, &g);
  }
  HAL_Delay(2);
  for (int i = 0; i < BTN_COUNT; i++) { stable[i] = cand[i] = (uint8_t)pressed_now(i); long_sent[i] = 0; }
}

int input_poll(btn_event_t *e) {
  uint32_t now = HAL_GetTick();
  if (now != last_poll) {
    last_poll = now;
    for (int i = 0; i < BTN_COUNT; i++) {
      uint8_t v = (uint8_t)pressed_now(i);
      if (v != cand[i]) { cand[i] = v; cand_t[i] = now; }
      else if (v != stable[i] && now - cand_t[i] >= DEBOUNCE_MS) {
        stable[i] = v;
        if (v) { down_t[i] = now; long_sent[i] = 0; push((uint8_t)i, EV_DOWN, 0); }
        else { uint32_t held = now - down_t[i]; push((uint8_t)i, EV_UP, held); if (!long_sent[i]) push((uint8_t)i, EV_PRESS, held); }
      }
      if (stable[i] && !long_sent[i] && now - down_t[i] >= LONG_MS) { long_sent[i] = 1; push((uint8_t)i, EV_LONG, now - down_t[i]); }
    }
  }
  if (qt == qh) return 0;
  *e = queue[qt]; qt = (qt + 1) % 8;
  return 1;
}
