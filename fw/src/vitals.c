// Board vitals for the DiaGauge FX: ADC1 readings and the battery-backed RTC (LSE, kept alive by the coin cell).
#include "vitals.h"
#include "fatfs/ff.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static ADC_HandleTypeDef hadc1;
static RTC_HandleTypeDef hrtc;
static int adc_up = 0, rtc_up = 0;
#define RTC_SET_MARK 0x32F2u

static uint32_t adc_read(uint32_t ch) {
  ADC_ChannelConfTypeDef c = {0}; c.Channel = ch; c.Rank = 1; c.SamplingTime = ADC_SAMPLETIME_480CYCLES;
  HAL_ADC_ConfigChannel(&hadc1, &c); HAL_ADC_Start(&hadc1);
  if (HAL_ADC_PollForConversion(&hadc1, 10) != HAL_OK) { HAL_ADC_Stop(&hadc1); return 0; }
  uint32_t v = HAL_ADC_GetValue(&hadc1); HAL_ADC_Stop(&hadc1); return v;
}

static char rtc_diag[96] = "not started";
const char *rtc_diag_text(void) { return rtc_diag; }

static int rtc_try_init(int lsi) {
  SET_BIT(RCC->APB1ENR, RCC_APB1ENR_RTCEN); (void)RCC->APB1ENR;   // F7-specific: the RTC register interface has its own APB clock gate
  __HAL_RCC_RTC_ENABLE();
  memset(&hrtc, 0, sizeof hrtc);
  hrtc.Instance = RTC; hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
  hrtc.Init.AsynchPrediv = lsi ? 127 : 127; hrtc.Init.SynchPrediv = lsi ? 249 : 255;   // 32 kHz LSI / 32.768 kHz LSE -> 1 Hz
  hrtc.Init.OutPut = RTC_OUTPUT_DISABLE; hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH; hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;
  HAL_StatusTypeDef st = HAL_RTC_Init(&hrtc);
  snprintf(rtc_diag + strlen(rtc_diag), sizeof rtc_diag - strlen(rtc_diag), " init=%d ISR=%04lX", st, (unsigned long)(RTC->ISR & 0xFFFF));
  return st == HAL_OK;
}
static int rtc_select(uint32_t src) {
  RCC_PeriphCLKInitTypeDef p = {0}; p.PeriphClockSelection = RCC_PERIPHCLK_RTC; p.RTCClockSelection = src;
  return HAL_RCCEx_PeriphCLKConfig(&p) == HAL_OK;
}
static void rtc_attach(void) {
  __HAL_RCC_PWR_CLK_ENABLE(); HAL_PWR_EnableBkUpAccess();
  uint32_t bdcr = RCC->BDCR;
  int warm = (bdcr & RCC_BDCR_RTCEN) && ((bdcr & RCC_BDCR_RTCSEL) >> RCC_BDCR_RTCSEL_Pos) == 1 && (bdcr & RCC_BDCR_LSERDY);
  snprintf(rtc_diag, sizeof rtc_diag, "BDCR=%04lX %s", (unsigned long)(bdcr & 0xFFFF), warm ? "warm-LSE" : "cold");
  if (warm && rtc_try_init(0)) { rtc_up = 1; return; }
  // cold, or the warm domain refuses init mode: reset the backup domain, start the crystal, select it
  __HAL_RCC_BACKUPRESET_FORCE(); __HAL_RCC_BACKUPRESET_RELEASE();
  RCC_OscInitTypeDef o = {0}; o.OscillatorType = RCC_OSCILLATORTYPE_LSE; o.LSEState = RCC_LSE_ON; o.PLL.PLLState = RCC_PLL_NONE;
  int lse = HAL_RCC_OscConfig(&o) == HAL_OK;
  snprintf(rtc_diag + strlen(rtc_diag), sizeof rtc_diag - strlen(rtc_diag), " reset LSE=%d", lse);
  if (lse && rtc_select(RCC_RTCCLKSOURCE_LSE) && rtc_try_init(0)) { rtc_up = 1; return; }
  // last resort: the internal 32 kHz RC oscillator (drifts, but the clock page works)
  memset(&o, 0, sizeof o); o.OscillatorType = RCC_OSCILLATORTYPE_LSI; o.LSIState = RCC_LSI_ON; o.PLL.PLLState = RCC_PLL_NONE;
  HAL_RCC_OscConfig(&o);
  __HAL_RCC_BACKUPRESET_FORCE(); __HAL_RCC_BACKUPRESET_RELEASE();
  strncat(rtc_diag, " LSI", sizeof rtc_diag - strlen(rtc_diag) - 1);
  rtc_up = rtc_select(RCC_RTCCLKSOURCE_LSI) && rtc_try_init(1);
}

void vitals_init(void) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_ADC1_CLK_ENABLE();
  g.Pin = GPIO_PIN_5; g.Mode = GPIO_MODE_ANALOG; g.Pull = GPIO_NOPULL; HAL_GPIO_Init(GPIOC, &g);
  hadc1.Instance = ADC1;
  hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV8; hadc1.Init.Resolution = ADC_RESOLUTION_12B; hadc1.Init.ScanConvMode = DISABLE;
  hadc1.Init.ContinuousConvMode = DISABLE; hadc1.Init.DiscontinuousConvMode = DISABLE; hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START; hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT; hadc1.Init.NbrOfConversion = 1;
  hadc1.Init.DMAContinuousRequests = DISABLE; hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
  adc_up = HAL_ADC_Init(&hadc1) == HAL_OK;
  rtc_attach();
}

void vitals_read(vitals_t *v) {
  memset(v, 0, sizeof *v);
  v->uptime_s = HAL_GetTick() / 1000;
  if (!adc_up) return;
  uint32_t vref = adc_read(ADC_CHANNEL_VREFINT);
  v->vdda_mv = vref ? (1210u * 4095u) / vref : 0;
  uint32_t t = adc_read(ADC_CHANNEL_TEMPSENSOR);
  v->temp_c = (int32_t)(((int64_t)t * v->vdda_mv / 4095 - 760) * 10 / 25) + 25;   // 0.76 V at 25 C, 2.5 mV/C
  v->pc5_raw = adc_read(ADC_CHANNEL_15);
  v->pc5_mv = v->pc5_raw * v->vdda_mv / 4095;
}

int rtc_get(datetime_t *t) {
  if (!rtc_up) return -1;
  RTC_TimeTypeDef tm; RTC_DateTypeDef d;
  HAL_RTC_GetTime(&hrtc, &tm, RTC_FORMAT_BIN); HAL_RTC_GetDate(&hrtc, &d, RTC_FORMAT_BIN);
  t->year = 2000 + d.Year; t->month = d.Month; t->day = d.Date; t->wday = d.WeekDay;
  t->hour = tm.Hours; t->min = tm.Minutes; t->sec = tm.Seconds;
  return 0;
}
static uint8_t weekday(int y, int m, int d) {   // 1 = Monday .. 7 = Sunday (RTC convention)
  static const int tt[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) y--;
  int w = (y + y / 4 - y / 100 + y / 400 + tt[m - 1] + d) % 7;   // 0 = Sunday
  return (uint8_t)(w == 0 ? 7 : w);
}
int rtc_set(const datetime_t *t) {
  if (!rtc_up) return -1;
  if (t->year < 2000 || t->year > 2099 || t->month < 1 || t->month > 12 || t->day < 1 || t->day > 31 || t->hour > 23 || t->min > 59 || t->sec > 59) return -2;
  RTC_TimeTypeDef tm = {0}; RTC_DateTypeDef d = {0};
  tm.Hours = t->hour; tm.Minutes = t->min; tm.Seconds = t->sec; tm.DayLightSaving = RTC_DAYLIGHTSAVING_NONE; tm.StoreOperation = RTC_STOREOPERATION_RESET;
  d.Year = (uint8_t)(t->year - 2000); d.Month = t->month; d.Date = t->day; d.WeekDay = weekday(t->year, t->month, t->day);
  if (HAL_RTC_SetTime(&hrtc, &tm, RTC_FORMAT_BIN) != HAL_OK || HAL_RTC_SetDate(&hrtc, &d, RTC_FORMAT_BIN) != HAL_OK) return -3;
  HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR0, RTC_SET_MARK);
  return 0;
}
int rtc_valid(void) { return rtc_up && HAL_RTCEx_BKUPRead(&hrtc, RTC_BKP_DR0) == RTC_SET_MARK; }

int rtc_parse(const char *s, datetime_t *t) {
  int v[6] = {0}, n = 0; char buf[32]; size_t j = 0;
  for (; *s && j < sizeof buf - 1; s++) if (*s >= '0' && *s <= '9') buf[j++] = *s;   // keep digits only
  buf[j] = 0;
  if (j != 14) return -1;
  for (int i = 0; i < 6; i++) { int len = i == 0 ? 4 : 2; char tmp[5]; memcpy(tmp, buf + n, len); tmp[len] = 0; v[i] = atoi(tmp); n += len; }
  t->year = (uint16_t)v[0]; t->month = (uint8_t)v[1]; t->day = (uint8_t)v[2]; t->hour = (uint8_t)v[3]; t->min = (uint8_t)v[4]; t->sec = (uint8_t)v[5];
  return 0;
}
void rtc_format(const datetime_t *t, char *out, size_t n, int with_date, int h24) {
  unsigned h = t->hour; const char *ap = "";
  if (!h24) { ap = h >= 12 ? " PM" : " AM"; h = h % 12; if (h == 0) h = 12; }
  if (with_date) snprintf(out, n, "%04u-%02u-%02u %02u:%02u:%02u%s", t->year, t->month, t->day, h, t->min, t->sec, ap);
  else snprintf(out, n, "%02u:%02u:%02u%s", h, t->min, t->sec, ap);
}

// FatFs timestamp source
DWORD get_fattime(void) {
  datetime_t t;
  if (rtc_get(&t) || !rtc_valid()) return ((DWORD)(2026 - 1980) << 25) | (1 << 21) | (1 << 16);
  return ((DWORD)(t.year - 1980) << 25) | ((DWORD)t.month << 21) | ((DWORD)t.day << 16) | ((DWORD)t.hour << 11) | ((DWORD)t.min << 5) | (t.sec / 2);
}
