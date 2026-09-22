// Capacitive touch driver for the DiaGauge FX panel: Sitronix ST16xx-class controller on I2C1 (PB8/PB9),
// 7-bit address 0x55, touch report at register 0x12, interrupt on PC2 (falling edge) — all recovered from the stock firmware.
#include "board.h"
#include <stdio.h>
#include <string.h>

#define TOUCH_ADDR   (0x55u << 1)
#define TOUCH_REG_XY 0x12
static I2C_HandleTypeDef hi2c1t;
static volatile int touch_irq = 0;
static int touch_ok = 0;
static uint16_t last_x = 0xFFFF, last_y = 0xFFFF;

void EXTI2_IRQHandler(void) {
  if (__HAL_GPIO_EXTI_GET_IT(GPIO_PIN_2)) { __HAL_GPIO_EXTI_CLEAR_IT(GPIO_PIN_2); touch_irq = 1; }
}

int touch_init(char *msg, size_t n) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_I2C1_CLK_ENABLE();
  g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_AF_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF4_I2C1;
  HAL_GPIO_Init(GPIOB, &g);
  g.Pin = GPIO_PIN_2; g.Mode = GPIO_MODE_IT_FALLING; g.Pull = GPIO_PULLUP; g.Alternate = 0;
  HAL_GPIO_Init(GPIOC, &g);
  HAL_NVIC_SetPriority(EXTI2_IRQn, 6, 0); HAL_NVIC_EnableIRQ(EXTI2_IRQn);
  HAL_I2C_DeInit(&hi2c1t);
  hi2c1t.Instance = I2C1;
  hi2c1t.Init.Timing = 0x00C0EAFF;                 // the stock firmware's 100 kHz setting for this chip
  hi2c1t.Init.OwnAddress1 = 0; hi2c1t.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1t.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE; hi2c1t.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1t.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1t) != HAL_OK) { snprintf(msg, n, "touch: I2C1 init failed"); return -1; }
  HAL_I2CEx_ConfigAnalogFilter(&hi2c1t, I2C_ANALOGFILTER_ENABLE);
  HAL_I2CEx_ConfigDigitalFilter(&hi2c1t, 0);
  touch_ok = HAL_I2C_IsDeviceReady(&hi2c1t, TOUCH_ADDR, 3, 20) == HAL_OK;
  if (touch_ok) {
    uint8_t id[4] = {0};
    HAL_I2C_Mem_Read(&hi2c1t, TOUCH_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, id, 4, 50);
    snprintf(msg, n, "touch: controller answers at 0x55, regs 00..03 = %02X %02X %02X %02X", id[0], id[1], id[2], id[3]);
  } else snprintf(msg, n, "touch: no answer at 0x55 (chip unpowered or in reset)");
  return touch_ok ? 0 : -2;
}

// Quick presence check plus identification (firmware version at 0x00, status 0x01, resolution at 0x04..0x06) for the reset window
int touch_identify(char *out, size_t n) {
  if (hi2c1t.Instance != I2C1) return -1;
  if (HAL_I2C_IsDeviceReady(&hi2c1t, TOUCH_ADDR, 2, 10) != HAL_OK) return 0;
  // an ACK with SDA stuck low is a shorted data line, not a chip
  int scl = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8), sda = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9);
  if (!sda) { snprintf(out, n, "false ACK: SDA (J4 pin 3) is held low, SCL=%d - the wire is on the data line", scl); return 2; }
  uint8_t r[8] = {0}, r2[8] = {0};
  HAL_I2C_Mem_Read(&hi2c1t, TOUCH_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, r, 7, 50);
  HAL_Delay(300);                                                       // give the firmware time to boot, then read again
  HAL_I2C_Mem_Read(&hi2c1t, TOUCH_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, r2, 7, 50);
  unsigned max_x = ((r2[4] & 0x70) << 4) | r2[5], max_y = ((r2[4] & 0x07) << 8) | r2[6];
  snprintf(out, n, "ACK at 0x55 (SCL=%d SDA=%d): regs00-06 first %02X%02X%02X%02X%02X%02X%02X, after 300ms %02X%02X%02X%02X%02X%02X%02X -> fw %02X, res %u x %u",
           scl, sda, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r2[0], r2[1], r2[2], r2[3], r2[4], r2[5], r2[6], r2[0], max_x, max_y);
  touch_ok = (r2[0] | r2[4] | r2[5] | r2[6]) != 0;                       // only a real (non-zero) identity counts
  return touch_ok ? 1 : 3;
}

// Sitronix report at 0x12: byte0 bit7 = valid, bits6..4 = X high nibble, bits2..0 = Y high nibble; byte1 = X low; byte2 = Y low
int touch_read(uint16_t *x, uint16_t *y) {
  if (!touch_ok) return -1;
  uint8_t d[3];
  if (HAL_I2C_Mem_Read(&hi2c1t, TOUCH_ADDR, TOUCH_REG_XY, I2C_MEMADD_SIZE_8BIT, d, 3, 20) != HAL_OK) return -2;
  if (!(d[0] & 0x80)) return 0;
  *x = (uint16_t)(((d[0] & 0x70) << 4) | d[1]);
  *y = (uint16_t)(((d[0] & 0x07) << 8) | d[2]);
  return 1;
}

int touch_irq_take(void) { int v = touch_irq; touch_irq = 0; return v; }
int touch_present(void) { return touch_ok; }

// draw a small crosshair cursor in the framebuffer (24 bpp), erasing the previous one
static void px(int x, int y, uint8_t r, uint8_t g, uint8_t b) {
  if (x < 0 || y < 0 || x >= LCD_W || y >= LCD_H) return;
  volatile uint8_t *p = (volatile uint8_t *)SDRAM_BASE + ((size_t)y * LCD_W + x) * 3; p[0] = b; p[1] = g; p[2] = r;
}
void touch_cursor(uint16_t x, uint16_t y, int erase) {
  for (int d = -8; d <= 8; d++) {
    if (erase) { px(x + d, y, 16, 20, 24); px(x, y + d, 16, 20, 24); }
    else { px(x + d, y, 255, 220, 60); px(x, y + d, 255, 220, 60); }
  }
}
void touch_cursor_update(uint16_t x, uint16_t y) {
  if (last_x != 0xFFFF) touch_cursor(last_x, last_y, 1);
  touch_cursor(x, y, 0); last_x = x; last_y = y;
}
