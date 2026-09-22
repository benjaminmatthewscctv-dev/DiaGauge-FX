// Software (bit-banged) I2C scanner over candidate pin pairs, for finding a touch controller that is not on I2C1.
#include "board.h"
#include <stdio.h>
#include <string.h>

typedef void (*report_fn)(const char *);

static GPIO_TypeDef *scl_port, *sda_port; static uint16_t scl_pin, sda_pin;
static volatile int dly_n = 400;                                                   // 400 -> ~2 us at 200 MHz -> ~100 kHz
static inline void dly(void) { for (volatile int i = 0; i < dly_n; i++); }
static inline void scl(int v) { HAL_GPIO_WritePin(scl_port, scl_pin, v ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static inline void sda(int v) { HAL_GPIO_WritePin(sda_port, sda_pin, v ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static inline int sda_rd(void) { return HAL_GPIO_ReadPin(sda_port, sda_pin) == GPIO_PIN_SET; }
static inline int scl_rd(void) { return HAL_GPIO_ReadPin(scl_port, scl_pin) == GPIO_PIN_SET; }

static void pins_od(GPIO_TypeDef *p, uint16_t pin) {
  GPIO_InitTypeDef g = {0}; g.Pin = pin; g.Mode = GPIO_MODE_OUTPUT_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_MEDIUM;
  HAL_GPIO_Init(p, &g); HAL_GPIO_WritePin(p, pin, GPIO_PIN_SET);
}
static int start(void) { sda(1); scl(1); dly(); if (!sda_rd() || !scl_rd()) return -1; sda(0); dly(); scl(0); dly(); return 0; }
static void stop(void) { sda(0); dly(); scl(1); dly(); sda(1); dly(); }
static int write_byte(uint8_t b) {           // returns 1 on ACK
  for (int i = 7; i >= 0; i--) { sda((b >> i) & 1); dly(); scl(1); dly(); scl(0); dly(); }
  sda(1); dly(); scl(1); dly(); int ack = !sda_rd(); scl(0); dly(); return ack;
}
static uint8_t read_byte(int ack) {
  uint8_t v = 0; sda(1);
  for (int i = 0; i < 8; i++) { scl(1); dly(); v = (uint8_t)((v << 1) | sda_rd()); scl(0); dly(); }
  sda(!ack); dly(); scl(1); dly(); scl(0); dly(); sda(1); return v;
}

// scan one pair; returns number found, fills list
static int scan_pair(GPIO_TypeDef *sp, uint16_t spin, GPIO_TypeDef *dp, uint16_t dpin, char *list, size_t n) {
  scl_port = sp; scl_pin = spin; sda_port = dp; sda_pin = dpin;
  pins_od(sp, spin); pins_od(dp, dpin); dly();
  if (!sda_rd() || !scl_rd()) { snprintf(list, n, " (bus held low: SCL=%d SDA=%d)", scl_rd(), sda_rd()); return -1; }
  int found = 0; list[0] = 0;
  for (uint8_t a = 0x08; a < 0x78; a++) {
    if (start() != 0) break;
    int ack = write_byte((uint8_t)(a << 1)); stop();
    if (ack) { char t[8]; snprintf(t, sizeof t, " 0x%02X", a); strncat(list, t, n - strlen(list) - 1); found++; }
    for (volatile int i = 0; i < 2000; i++);
  }
  return found;
}

int swi2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *out, int n) {   // on the last scanned pair
  if (start() != 0) return -1;
  if (!write_byte((uint8_t)(addr << 1))) { stop(); return -2; }
  if (!write_byte(reg)) { stop(); return -3; }
  start(); if (!write_byte((uint8_t)((addr << 1) | 1))) { stop(); return -4; }
  for (int i = 0; i < n; i++) out[i] = read_byte(i < n - 1);
  stop(); return 0;
}

typedef struct { GPIO_TypeDef *p1; uint16_t n1; const char *s1; GPIO_TypeDef *p2; uint16_t n2; const char *s2; } pair_t;
static const pair_t pairs[] = {
  {GPIOB, GPIO_PIN_8,  "PB8",  GPIOB, GPIO_PIN_9,  "PB9"},
  {GPIOD, GPIO_PIN_12, "PD12", GPIOD, GPIO_PIN_13, "PD13"},
  {GPIOC, GPIO_PIN_12, "PC12", GPIOC, GPIO_PIN_13, "PC13"},
  {GPIOD, GPIO_PIN_2,  "PD2",  GPIOD, GPIO_PIN_3,  "PD3"},
  {GPIOC, GPIO_PIN_6,  "PC6",  GPIOC, GPIO_PIN_7,  "PC7"},
  {GPIOA, GPIO_PIN_8,  "PA8",  GPIOA, GPIO_PIN_15, "PA15"},
};
static const pair_t *last_hit = 0; static int last_swap = 0;

void swi2c_scan_all(report_fn out) {
  char b[160], list[96];
  out("software I2C scan over candidate pin pairs (both orders)...\r\n");
  for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
    for (int swap = 0; swap < 2; swap++) {
      const pair_t *q = &pairs[i];
      GPIO_TypeDef *sp = swap ? q->p2 : q->p1; uint16_t spin = swap ? q->n2 : q->n1; const char *sn = swap ? q->s2 : q->s1;
      GPIO_TypeDef *dp = swap ? q->p1 : q->p2; uint16_t dpin = swap ? q->n1 : q->n2; const char *dn = swap ? q->s1 : q->s2;
      int f = scan_pair(sp, spin, dp, dpin, list, sizeof list);
      if (f > 0) { snprintf(b, sizeof b, "  SCL=%s SDA=%s: %d device(s):%s\r\n", sn, dn, f, list); out(b); last_hit = q; last_swap = swap; }
      else if (f < 0) { snprintf(b, sizeof b, "  SCL=%s SDA=%s:%s\r\n", sn, dn, list); out(b); }
      // restore both pins to push-pull high (the panel-safe level they were held at)
      GPIO_InitTypeDef g = {0}; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
      g.Pin = spin; HAL_GPIO_Init(sp, &g); HAL_GPIO_WritePin(sp, spin, GPIO_PIN_SET);
      g.Pin = dpin; HAL_GPIO_Init(dp, &g); HAL_GPIO_WritePin(dp, dpin, GPIO_PIN_SET);
    }
  }
  if (!last_hit) out("  nothing answered on any pair\r\n");
  else {
    // leave the winning pair configured and try to identify the chip
    const pair_t *q = last_hit; int swap = last_swap;
    scl_port = swap ? q->p2 : q->p1; scl_pin = swap ? q->n2 : q->n1; sda_port = swap ? q->p1 : q->p2; sda_pin = swap ? q->n1 : q->n2;
    pins_od(scl_port, scl_pin); pins_od(sda_port, sda_pin);
    uint8_t r[8];
    if (swi2c_read_reg(0x38, 0xA3, r, 1) == 0) { snprintf(b, sizeof b, "  0x38 reg A3 (FT chip id) = 0x%02X (0x54/0x55 = FT5x06, 0x64 = FT6x36)\r\n", r[0]); out(b); }
    if (swi2c_read_reg(0x5D, 0x81, r, 4) == 0 || swi2c_read_reg(0x14, 0x81, r, 4) == 0) { snprintf(b, sizeof b, "  Goodix product id: %c%c%c%c\r\n", r[0], r[1], r[2], r[3]); out(b); }
  }
}

// Slow scan of the touch pins only (PB8 SCL / PB9 SDA): speed_div 1 = ~100 kHz, 20 = ~5 kHz, 100 = ~1 kHz.
// Prints the idle levels, scans all addresses, and on a hit reads the Sitronix identity registers.
void swi2c_scan_touch(report_fn out, int speed_div) {
  char b[200], list[96];
  __HAL_RCC_GPIOB_CLK_ENABLE();
  dly_n = 400 * (speed_div < 1 ? 1 : speed_div);
  int f = scan_pair(GPIOB, GPIO_PIN_8, GPIOB, GPIO_PIN_9, list, sizeof list);
  snprintf(b, sizeof b, "slow scan PB8/PB9 at ~%d kHz: idle SCL=%d SDA=%d, %s%s\r\n", 100 / (speed_div < 1 ? 1 : speed_div), scl_rd(), sda_rd(),
           f > 0 ? "FOUND" : f < 0 ? "bus held low" : "nothing", f != 0 ? list : "");
  out(b);
  if (f > 0) {
    uint8_t r[8] = {0};
    if (swi2c_read_reg(0x55, 0x00, r, 7) == 0) { snprintf(b, sizeof b, "  0x55 regs 00-06: %02X %02X %02X %02X %02X %02X %02X (fw %02X, res %u x %u)\r\n", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[0], ((r[4] & 0x70) << 4) | r[5], ((r[4] & 0x07) << 8) | r[6]); out(b); }
    if (swi2c_read_reg(0x55, 0x12, r, 4) == 0) { snprintf(b, sizeof b, "  0x55 reg 12-15: %02X %02X %02X %02X\r\n", r[0], r[1], r[2], r[3]); out(b); }
  }
  dly_n = 400;
  GPIO_InitTypeDef g = {0}; g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_AF_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF4_I2C1; HAL_GPIO_Init(GPIOB, &g);
}

typedef struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } rp_t;
static const rp_t rp[] = { OUT_CANDIDATES };
void swi2c_reset_hunt(report_fn out) {
  char b2[160], list[96];
  __HAL_RCC_GPIOB_CLK_ENABLE();
  out("reset hunt: pulse each output low 10 ms, wait 300 ms, bit-bang scan PB8(SCL)/PB9(SDA)...\r\n");
  for (unsigned i = 0; i < sizeof rp / sizeof rp[0]; i++) {
    if (!strcmp(rp[i].name, "PA4") || !strcmp(rp[i].name, "PD5")) continue;
    GPIO_InitTypeDef g = {0}; g.Pin = rp[i].pin; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW; HAL_GPIO_Init(rp[i].port, &g);
    HAL_GPIO_WritePin(rp[i].port, rp[i].pin, GPIO_PIN_RESET); HAL_Delay(10); HAL_GPIO_WritePin(rp[i].port, rp[i].pin, GPIO_PIN_SET); HAL_Delay(300);
    int f = scan_pair(GPIOB, GPIO_PIN_8, GPIOB, GPIO_PIN_9, list, sizeof list);
    snprintf(b2, sizeof b2, "  after %s pulse: %s%s\r\n", rp[i].name, f > 0 ? "FOUND" : f < 0 ? "bus stuck" : "nothing", f != 0 ? list : ""); out(b2);
    if (f > 0) { uint8_t r[4]; if (swi2c_read_reg(0x38, 0xA3, r, 1) == 0) { snprintf(b2, sizeof b2, "    0x38 chip id 0x%02X\r\n", r[0]); out(b2); } break; }
  }
  GPIO_InitTypeDef g = {0}; g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_AF_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF4_I2C1; HAL_GPIO_Init(GPIOB, &g);
}
