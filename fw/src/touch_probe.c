// Resistive-touch probe: looks for an XPT2046/ADS7846-class controller on SPI4 (PE2 SCK, PE5 MISO, PE6 MOSI) and
// SPI6 (PG13 SCK, PG12 MISO, PG14 MOSI). Chip select is unknown, so each candidate output is tried as CS in turn.
#include "board.h"
#include <stdio.h>
#include <string.h>

typedef void (*report_fn)(const char *);
static SPI_HandleTypeDef hspi4, hspi6;

static int spi_setup(SPI_HandleTypeDef *h, SPI_TypeDef *inst) {
  GPIO_InitTypeDef g = {0};
  if (inst == SPI4) { __HAL_RCC_GPIOE_CLK_ENABLE(); __HAL_RCC_SPI4_CLK_ENABLE(); g.Pin = GPIO_PIN_2 | GPIO_PIN_5 | GPIO_PIN_6; g.Alternate = GPIO_AF5_SPI4; }
  else              { __HAL_RCC_GPIOG_CLK_ENABLE(); __HAL_RCC_SPI6_CLK_ENABLE(); g.Pin = GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14; g.Alternate = GPIO_AF5_SPI6; }
  g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_MEDIUM;
  HAL_GPIO_Init(inst == SPI4 ? GPIOE : GPIOG, &g);
  h->Instance = inst;
  h->Init.Mode = SPI_MODE_MASTER; h->Init.Direction = SPI_DIRECTION_2LINES; h->Init.DataSize = SPI_DATASIZE_8BIT;
  h->Init.CLKPolarity = SPI_POLARITY_LOW; h->Init.CLKPhase = SPI_PHASE_1EDGE; h->Init.NSS = SPI_NSS_SOFT;
  h->Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_64;   // ~1.5 MHz, well inside XPT2046 limits
  h->Init.FirstBit = SPI_FIRSTBIT_MSB; h->Init.TIMode = SPI_TIMODE_DISABLE; h->Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  return HAL_SPI_Init(h) == HAL_OK ? 0 : -1;
}

// XPT2046 12-bit read: command byte, then two clocked bytes. Returns the 12-bit result.
static uint16_t xpt_read(SPI_HandleTypeDef *h, uint8_t cmd) {
  uint8_t tx[3] = { cmd, 0, 0 }, rx[3] = { 0 };
  HAL_SPI_TransmitReceive(h, tx, rx, 3, 10);
  return (uint16_t)(((rx[1] << 8) | rx[2]) >> 3) & 0x0FFF;
}

typedef struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } outpin_t;
static const outpin_t outs[] = { OUT_CANDIDATES };
#define NOUTS (sizeof outs / sizeof outs[0])

// For each bus and each candidate CS: read X, Y, Z1 with CS low. A real controller gives Z1 ~0 untouched and
// X/Y that move with a finger; a floating bus gives all-0 or all-4095 on every CS alike.
void touch_probe(report_fn out) {
  char b[128];
  SPI_HandleTypeDef *buses[2] = { &hspi4, &hspi6 }; SPI_TypeDef *insts[2] = { SPI4, SPI6 }; const char *names[2] = { "SPI4(PE2/5/6)", "SPI6(PG12/13/14)" };
  for (int k = 0; k < 2; k++) {
    if (spi_setup(buses[k], insts[k]) != 0) { snprintf(b, sizeof b, "%s: init failed\r\n", names[k]); out(b); continue; }
    // first without any CS: what does the bus read when nothing is selected
    uint16_t x0 = xpt_read(buses[k], 0xD0), y0 = xpt_read(buses[k], 0x90), z0 = xpt_read(buses[k], 0xB0);
    snprintf(b, sizeof b, "%s no-CS: X=%u Y=%u Z1=%u\r\n", names[k], x0, y0, z0); out(b);
    for (unsigned i = 0; i < NOUTS; i++) {
      if (!strcmp(outs[i].name, "PA4") || !strcmp(outs[i].name, "PD5") || !strcmp(outs[i].name, "PC8")) continue;
      HAL_GPIO_WritePin(outs[i].port, outs[i].pin, GPIO_PIN_RESET);  // select
      uint16_t x = xpt_read(buses[k], 0xD0), y = xpt_read(buses[k], 0x90), z = xpt_read(buses[k], 0xB0);
      HAL_GPIO_WritePin(outs[i].port, outs[i].pin, GPIO_PIN_SET);    // deselect (back to the panel-safe high)
      if (x != x0 || y != y0 || z != z0) { snprintf(b, sizeof b, "  CS=%s: X=%u Y=%u Z1=%u  <- differs from no-CS\r\n", outs[i].name, x, y, z); out(b); }
    }
  }
  out("touch probe done (press the screen and rerun with ESC _ t to see values move)\r\n");
}

// Continuous read on a chosen bus/CS for a live X/Y trace (bus 4 or 6, cs index into OUT_CANDIDATES)
int spi_touch_read(int bus, unsigned cs, uint16_t *x, uint16_t *y, uint16_t *z) {
  SPI_HandleTypeDef *h = bus == 6 ? &hspi6 : &hspi4;
  if (h->Instance == 0 && spi_setup(h, bus == 6 ? SPI6 : SPI4) != 0) return -1;
  if (cs >= NOUTS) return -1;
  HAL_GPIO_WritePin(outs[cs].port, outs[cs].pin, GPIO_PIN_RESET);
  *z = xpt_read(h, 0xB0); *x = xpt_read(h, 0xD0); *y = xpt_read(h, 0x90);
  HAL_GPIO_WritePin(outs[cs].port, outs[cs].pin, GPIO_PIN_SET);
  return 0;
}
