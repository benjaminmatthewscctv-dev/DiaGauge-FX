// Board explorer for the DiaGauge FX: probes every bus the recovered pinout exposes and reports through a callback.
#include "board.h"
#include "storage.h"
#include "vitals.h"
#include <stdio.h>
#include <string.h>

typedef void (*report_fn)(const char *);
void swi2c_scan_all(report_fn cb); void swi2c_reset_hunt(report_fn cb);
static report_fn out;
static char buf[160];
#define R(...) do { snprintf(buf, sizeof buf, __VA_ARGS__); out(buf); } while (0)

// ---------- I2C1 scan (PB8 SCL / PB9 SDA, AF4)
static I2C_HandleTypeDef hi2c1;
static void probe_i2c(void) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_I2C1_CLK_ENABLE();
  { GPIO_InitTypeDef e = {0}; e.Pin = GPIO_PIN_8; e.Mode = GPIO_MODE_OUTPUT_PP; HAL_GPIO_Init(GPIOC, &e); HAL_GPIO_WritePin(GPIOC, GPIO_PIN_8, GPIO_PIN_SET); HAL_Delay(300); }   // PC8 high: touch power/reset candidate
  g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_AF_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF4_I2C1;
  HAL_GPIO_Init(GPIOB, &g);
  hi2c1.Instance = I2C1;
  hi2c1.Init.Timing = 0x40912732;              // ~100 kHz with a 50 MHz kernel clock
  hi2c1.Init.OwnAddress1 = 0; hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE; hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK) { R("I2C1: init failed\r\n"); return; }
  int found = 0; char list[96] = "";
  for (uint8_t a = 0x03; a < 0x78; a++) {
    if (HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(a << 1), 2, 5) == HAL_OK) {
      char t[12]; snprintf(t, sizeof t, " 0x%02X", a); strncat(list, t, sizeof list - strlen(list) - 1); found++;
    }
  }
  if (!found) R("I2C1 (PB8/PB9): no devices answered\r\n");
  else {
    R("I2C1 (PB8/PB9): %d device(s):%s\r\n", found, list);
    const char *hint = strstr(list, "0x38") ? "0x38 = FT5x06/FT6x36 capacitive touch" :
                       strstr(list, "0x5D") || strstr(list, "0x14") ? "0x5D/0x14 = Goodix GT9xx touch" :
                       strstr(list, "0x55") ? "0x55 = Sitronix touch (the stock controller)" :
                       strstr(list, "0x41") ? "0x41 = ST/GSL touch" :
                       strstr(list, "0x50") ? "0x50 = 24Cxx EEPROM" :
                       strstr(list, "0x68") ? "0x68 = DS3231/MPU-6050" : "unknown parts, see address list";
    R("   hint: %s\r\n", hint);
  }
}

// Quick I2C1 scan for the touch bring-up experiments: fills list with the answering addresses, returns the count
int i2c1_scan(char *list, size_t n) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_I2C1_CLK_ENABLE();
  g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_AF_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF4_I2C1;
  HAL_GPIO_Init(GPIOB, &g);
  hi2c1.Instance = I2C1; hi2c1.Init.Timing = 0x40912732; hi2c1.Init.OwnAddress1 = 0; hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE; hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE; hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  HAL_I2C_DeInit(&hi2c1);
  if (HAL_I2C_Init(&hi2c1) != HAL_OK) { snprintf(list, n, "init failed"); return -1; }
  int found = 0; list[0] = 0;
  for (uint8_t a = 0x03; a < 0x78; a++)
    if (HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(a << 1), 2, 5) == HAL_OK) { char t[8]; snprintf(t, sizeof t, " 0x%02X", a); strncat(list, t, n - strlen(list) - 1); found++; }
  return found;
}

// ---------- QSPI / microSD / ADC / RTC: owned by storage.c and vitals.c, the explorer just reports them
static void probe_qspi(void) {
  uint8_t id[3] = {0};
  if (!qspi_ok() && qspi_init()) { R("QSPI flash (U4): not detected\r\n"); return; }
  qspi_id(id);
  uint32_t magic = 0; qspi_read(SETTINGS_ADDR, (uint8_t *)&magic, 4);
  R("QSPI flash (U4): JEDEC %02X %02X %02X = %s, settings block at 0x%08lX %s\r\n", id[0], id[1], id[2],
    id[0] == 0x20 ? "Micron 512 Mbit (64 MB)" : "unknown part", (unsigned long)SETTINGS_ADDR, magic == SETTINGS_MAGIC ? "saved" : magic == 0xFFFFFFFFu ? "blank" : "foreign data");
}
static void probe_sd(void) {
  if (!sd_mounted()) sd_mount();
  uint32_t tot = 0, fre = 0; char label[24] = "";
  if (sd_mounted() && sd_fs_info(&tot, &fre, label, sizeof label) == 0)
    R("microSD (SDMMC2): %s, label '%s', %lu MB free of %lu MB, detect pin PG11=%d\r\n", sd_status_text(), label, (unsigned long)fre, (unsigned long)tot, sd_detect_pin());
  else R("microSD (SDMMC2): %s, detect pin PG11=%d\r\n", sd_status_text(), sd_detect_pin());
}
static void probe_adc(void) {
  vitals_t v; vitals_read(&v);
  R("ADC: VDDA %lu mV, core temperature ~%ld C, PC5 = %lu counts = %lu mV at the pin\r\n",
    (unsigned long)v.vdda_mv, (long)v.temp_c, (unsigned long)v.pc5_raw, (unsigned long)v.pc5_mv);
}
static void probe_rtc(void) {
  int lse_on = (RCC->BDCR & RCC_BDCR_LSEON) != 0, lse_rdy = (RCC->BDCR & RCC_BDCR_LSERDY) != 0, rtc_en = (RCC->BDCR & RCC_BDCR_RTCEN) != 0;
  uint32_t src = (RCC->BDCR & RCC_BDCR_RTCSEL) >> RCC_BDCR_RTCSEL_Pos;
  R("RTC: LSE %s/%s, RTC %s, source %s\r\n", lse_on ? "on" : "off", lse_rdy ? "ready" : "not ready", rtc_en ? "enabled" : "disabled",
    src == 1 ? "LSE" : src == 2 ? "LSI" : src == 3 ? "HSE/32" : "none");
  datetime_t t; char b[40];
  if (rtc_get(&t) == 0) { rtc_format(&t, b, sizeof b, 1, 1); R("   RTC reads %s (%s)\r\n", b, rtc_valid() ? "set" : "not set yet: ESC _ k YYYYMMDDhhmmss ESC \\"); }
}

// ---------- inputs
typedef struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } inpin_t;
static const inpin_t ins[] = {
  {GPIOC, GPIO_PIN_0, "PC0 btn"}, {GPIOC, GPIO_PIN_1, "PC1 btn"}, {GPIOC, GPIO_PIN_2, "PC2 btn"}, {GPIOC, GPIO_PIN_3, "PC3 btn"},
  {GPIOA, GPIO_PIN_0, "PA0"}, {GPIOA, GPIO_PIN_5, "PA5"}, {GPIOB, GPIO_PIN_13, "PB13"}, {GPIOC, GPIO_PIN_4, "PC4"},
  {GPIOD, GPIO_PIN_4, "PD4"}, {GPIOD, GPIO_PIN_11, "PD11"}, {GPIOG, GPIO_PIN_11, "PG11"},
};
#define NINS (sizeof ins / sizeof ins[0])
static uint8_t in_state[NINS];
static void inputs_init(void) {
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_GPIOD_CLK_ENABLE(); __HAL_RCC_GPIOG_CLK_ENABLE();
  for (unsigned i = 0; i < NINS; i++) {
    GPIO_InitTypeDef g = {0}; g.Pin = ins[i].pin; g.Mode = GPIO_MODE_INPUT;
    g.Pull = (ins[i].port == GPIOC && ins[i].pin == GPIO_PIN_3) ? GPIO_PULLDOWN : GPIO_PULLUP;   // stock polarity
    HAL_GPIO_Init(ins[i].port, &g);
  }
  HAL_Delay(2);
  char line[120] = "inputs:";
  for (unsigned i = 0; i < NINS; i++) { in_state[i] = HAL_GPIO_ReadPin(ins[i].port, ins[i].pin); char t[20]; snprintf(t, sizeof t, " %s=%c", ins[i].name, in_state[i] ? 'H' : 'L'); strncat(line, t, sizeof line - strlen(line) - 1); }
  R("%s\r\n", line);
}
int inputs_poll(char *msg, size_t n) {   // returns 1 and fills msg when a pin changed
  for (unsigned i = 0; i < NINS; i++) {
    uint8_t v = HAL_GPIO_ReadPin(ins[i].port, ins[i].pin);
    if (v != in_state[i]) { in_state[i] = v; snprintf(msg, n, "%s -> %s", ins[i].name, v ? "HIGH" : "LOW"); return 1; }
  }
  return 0;
}

// ---------- buzzer hunt: 2.5 kHz burst on a candidate output (ends high, the panel-safe level); z<idx> from the host
typedef struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } outpin_t;
static const outpin_t outs[] = { OUT_CANDIDATES };
#define NOUTS (sizeof outs / sizeof outs[0])
void buzz_pin(unsigned i, unsigned ms) {
  if (i >= NOUTS) return;
  GPIO_InitTypeDef g = {0}; g.Pin = outs[i].pin; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(outs[i].port, &g);
  uint32_t t0 = HAL_GetTick();
  while (HAL_GetTick() - t0 < ms) {
    outs[i].port->BSRR = outs[i].pin; for (volatile int k = 0; k < 4000; k++);           // ~200 us high
    outs[i].port->BSRR = (uint32_t)outs[i].pin << 16; for (volatile int k = 0; k < 4000; k++);
  }
  HAL_GPIO_WritePin(outs[i].port, outs[i].pin, GPIO_PIN_SET);
}

void explore_run(report_fn cb) {
  out = cb;
  R("\x1b[1;96m== board explorer ==\x1b[0m\r\n");
  probe_i2c();
  probe_qspi();
  probe_sd();
  probe_adc();
  probe_rtc();
  inputs_init();
  R("\x1b[1;96m== explorer done ==\x1b[0m\r\n");
}
