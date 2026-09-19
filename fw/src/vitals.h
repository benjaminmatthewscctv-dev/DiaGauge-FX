// Board vitals for the DiaGauge FX: ADC1 (VDDA via VREFINT, core temperature, PC5 supply sense) and the RTC on the LSE crystal.
#pragma once
#include "board.h"
#include <stddef.h>

typedef struct {
  uint32_t vdda_mv;     // analogue supply from VREFINT
  int32_t  temp_c;      // core temperature sensor, rough
  uint32_t pc5_raw;     // 12-bit counts on PC5
  uint32_t pc5_mv;      // millivolts at the pin
  uint32_t uptime_s;
} vitals_t;

typedef struct { uint16_t year; uint8_t month, day, hour, min, sec, wday; } datetime_t;

void vitals_init(void);
void vitals_read(vitals_t *v);
int  rtc_get(datetime_t *t);
int  rtc_set(const datetime_t *t);     // marks the clock as set in a backup register
int  rtc_valid(void);                  // 1 once a time has been set by someone
const char *rtc_diag_text(void);       // how the RTC came up (clock source, init status)
int  rtc_parse(const char *s, datetime_t *t);   // "YYYYMMDDhhmmss" or "YYYY-MM-DD hh:mm:ss"
void rtc_format(const datetime_t *t, char *out, size_t n, int with_date, int h24);
