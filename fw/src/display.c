// LTDC display driver for the DiaGauge FX 800x480 RGB888 panel, settings recovered from the stock firmware.
#include "board.h"

static LTDC_HandleTypeDef hltdc;
static TIM_HandleTypeDef htim_bl;
#define FB ((volatile uint8_t *)SDRAM_BASE)   // 800*480*3 = 1,152,000 bytes

static void ltdc_gpio(GPIO_TypeDef *port, uint32_t pins) {
  GPIO_InitTypeDef g = {0};
  g.Pin = pins; g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH; g.Alternate = GPIO_AF14_LTDC;
  HAL_GPIO_Init(port, &g);
}

void power_enable(int on) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOA_CLK_ENABLE();
  g.Pin = PWR_EN_PIN; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(PWR_EN_GPIO, &g);
  HAL_GPIO_WritePin(PWR_EN_GPIO, PWR_EN_PIN, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

int backlight_init(void) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_TIM14_CLK_ENABLE();
  g.Pin = BL_PIN; g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW; g.Alternate = GPIO_AF9_TIM14;
  HAL_GPIO_Init(BL_GPIO, &g);
  htim_bl.Instance = BL_TIM;
  htim_bl.Init.Prescaler = 99;              // TIM14 clock 100 MHz -> 1 MHz
  htim_bl.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim_bl.Init.Period = 999;                // 1 kHz PWM
  htim_bl.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim_bl.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
  if (HAL_TIM_PWM_Init(&htim_bl) != HAL_OK) return -1;
  TIM_OC_InitTypeDef oc = {0};
  oc.OCMode = TIM_OCMODE_PWM1; oc.Pulse = 0; oc.OCPolarity = TIM_OCPOLARITY_HIGH; oc.OCFastMode = TIM_OCFAST_DISABLE;
  HAL_TIM_PWM_ConfigChannel(&htim_bl, &oc, TIM_CHANNEL_1);
  return HAL_TIM_PWM_Start(&htim_bl, TIM_CHANNEL_1) == HAL_OK ? 0 : -1;
}

void backlight_set(unsigned percent) {
  if (percent > 100) percent = 100;
  __HAL_TIM_SET_COMPARE(&htim_bl, TIM_CHANNEL_1, percent * 10);
}

// Point layer 0 at another framebuffer; the change takes effect at the next vertical blank (tear-free page flip)
void display_set_fb(uint32_t addr) {
  LTDC_Layer1->CFBAR = addr;
  LTDC->SRCR = LTDC_SRCR_VBR;
}

// Re-apply sync/clock polarities live: idx bits = HS(1) VS(2) DE(4) PC(8); 1 = active-high / inverted clock.
int display_set_polarity(unsigned idx) {
  uint32_t v = ((idx & 1) ? LTDC_HSPOLARITY_AH : LTDC_HSPOLARITY_AL) | ((idx & 2) ? LTDC_VSPOLARITY_AH : LTDC_VSPOLARITY_AL)
             | ((idx & 4) ? LTDC_DEPOLARITY_AH : LTDC_DEPOLARITY_AL) | ((idx & 8) ? LTDC_PCPOLARITY_IIPC : LTDC_PCPOLARITY_IPC);
  __HAL_LTDC_DISABLE(&hltdc);
  LTDC->GCR = (LTDC->GCR & ~(LTDC_GCR_HSPOL | LTDC_GCR_VSPOL | LTDC_GCR_DEPOL | LTDC_GCR_PCPOL)) | v;
  __HAL_LTDC_ENABLE(&hltdc);
  return (int)idx;
}

// Change the pixel clock: PLLSAIN 192 with divider r*divr; returns resulting MHz (approx)
int display_set_pixclk(unsigned mhz) {
  // 1 MHz VCO input; pick PLLSAIN=4*mhz*? keep simple: N = mhz*8 (VCO 100..432 MHz), R = 4, DivR = 2 -> mhz
  unsigned n = mhz * 8; if (n < 100) n = 100; if (n > 432) n = 432;
  RCC_PeriphCLKInitTypeDef pc = {0};
  pc.PeriphClockSelection = RCC_PERIPHCLK_LTDC;
  pc.PLLSAI.PLLSAIN = n; pc.PLLSAI.PLLSAIR = 4; pc.PLLSAI.PLLSAIQ = 4; pc.PLLSAI.PLLSAIP = RCC_PLLSAIP_DIV2;
  pc.PLLSAIDivR = RCC_PLLSAIDIVR_2;
  __HAL_LTDC_DISABLE(&hltdc);
  HAL_RCCEx_PeriphCLKConfig(&pc);
  __HAL_LTDC_ENABLE(&hltdc);
  return (int)(n / 8);
}

int display_init(void) {
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_GPIOG_CLK_ENABLE();
  __HAL_RCC_GPIOI_CLK_ENABLE(); __HAL_RCC_GPIOJ_CLK_ENABLE(); __HAL_RCC_GPIOK_CLK_ENABLE();
  ltdc_gpio(GPIOA, LTDC_PINS_A); ltdc_gpio(GPIOB, LTDC_PINS_B); ltdc_gpio(GPIOC, LTDC_PINS_C); ltdc_gpio(GPIOG, LTDC_PINS_G);
  ltdc_gpio(GPIOI, LTDC_PINS_I & ~GPIO_PIN_11); ltdc_gpio(GPIOJ, LTDC_PINS_J); ltdc_gpio(GPIOK, LTDC_PINS_K);
  {  // LTDC_G6 on PI11 is alternate function 9 on the F769, not 14 (the stock firmware set it that way too)
    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_11; g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH; g.Alternate = GPIO_AF9_LTDC;
    HAL_GPIO_Init(GPIOI, &g);
  }

  // Pixel clock: PLLSAI from the 1 MHz PLL input (HSE 25 / PLLM 25): 192 / 4 / 2 = 24 MHz  (820 x 487 x 60 Hz = 23.96 MHz)
  RCC_PeriphCLKInitTypeDef pc = {0};
  // PLLSAI (192 MHz VCO) feeds LTDC (192/4/2 = 24 MHz) and the 48 MHz clock for SDMMC2/USB (192/4)
  pc.PeriphClockSelection = RCC_PERIPHCLK_LTDC | RCC_PERIPHCLK_CLK48 | RCC_PERIPHCLK_SDMMC2;
  pc.PLLSAI.PLLSAIN = 192; pc.PLLSAI.PLLSAIR = 4; pc.PLLSAI.PLLSAIQ = 4; pc.PLLSAI.PLLSAIP = RCC_PLLSAIP_DIV4;
  pc.PLLSAIDivR = RCC_PLLSAIDIVR_2;
  pc.Clk48ClockSelection = RCC_CLK48SOURCE_PLLSAIP;
  pc.Sdmmc2ClockSelection = RCC_SDMMC2CLKSOURCE_CLK48;
  if (HAL_RCCEx_PeriphCLKConfig(&pc) != HAL_OK) return -1;
  __HAL_RCC_LTDC_CLK_ENABLE();

  hltdc.Instance = LTDC;
  hltdc.Init.HSPolarity = LTDC_HSPOLARITY_AL;
  hltdc.Init.VSPolarity = LTDC_VSPOLARITY_AL;
  hltdc.Init.DEPolarity = LTDC_DEPOLARITY_AL;
  hltdc.Init.PCPolarity = LTDC_PCPOLARITY_IPC;
  hltdc.Init.HorizontalSync     = LCD_HSYNC;
  hltdc.Init.VerticalSync       = LCD_VSYNC;
  hltdc.Init.AccumulatedHBP     = LCD_ACC_HBP;
  hltdc.Init.AccumulatedVBP     = LCD_ACC_VBP;
  hltdc.Init.AccumulatedActiveW = LCD_ACC_AW;
  hltdc.Init.AccumulatedActiveH = LCD_ACC_AH;
  hltdc.Init.TotalWidth         = LCD_TOTAL_W;
  hltdc.Init.TotalHeigh         = LCD_TOTAL_H;
  hltdc.Init.Backcolor.Red = 0; hltdc.Init.Backcolor.Green = 0; hltdc.Init.Backcolor.Blue = 0;
  if (HAL_LTDC_Init(&hltdc) != HAL_OK) return -2;

  LTDC_LayerCfgTypeDef L = {0};
  L.WindowX0 = 0; L.WindowX1 = LCD_W; L.WindowY0 = 0; L.WindowY1 = LCD_H;
  L.PixelFormat = LTDC_PIXEL_FORMAT_RGB888;
  L.FBStartAdress = SDRAM_BASE;
  L.Alpha = 255; L.Alpha0 = 0;
  L.BlendingFactor1 = LTDC_BLENDING_FACTOR1_PAxCA; L.BlendingFactor2 = LTDC_BLENDING_FACTOR2_PAxCA;
  L.ImageWidth = LCD_W; L.ImageHeight = LCD_H;
  L.Backcolor.Red = 0; L.Backcolor.Green = 0; L.Backcolor.Blue = 0;
  if (HAL_LTDC_ConfigLayer(&hltdc, &L, 0) != HAL_OK) return -3;
  return 0;
}

static inline void px(unsigned x, unsigned y, uint8_t r, uint8_t g, uint8_t b) {
  volatile uint8_t *p = FB + (y * LCD_W + x) * 3;
  p[0] = b; p[1] = g; p[2] = r;   // LTDC RGB888 is stored B,G,R in memory
}

void fb_fill(uint8_t r, uint8_t g, uint8_t b) {
  for (unsigned y = 0; y < LCD_H; y++) for (unsigned x = 0; x < LCD_W; x++) px(x, y, r, g, b);
}

void fb_bars(void) {
  static const uint8_t c[8][3] = {{255,255,255},{255,255,0},{0,255,255},{0,255,0},{255,0,255},{255,0,0},{0,0,255},{0,0,0}};
  for (unsigned y = 0; y < LCD_H; y++) for (unsigned x = 0; x < LCD_W; x++) {
    unsigned i = x / 100; px(x, y, c[i][0], c[i][1], c[i][2]);
  }
  for (unsigned x = 0; x < LCD_W; x++) { px(x, 0, 255,255,255); px(x, LCD_H-1, 255,255,255); }
  for (unsigned y = 0; y < LCD_H; y++) { px(0, y, 255,255,255); px(LCD_W-1, y, 255,255,255); }
}

// ---- resolution / depth test patterns
void fb_checker(void) {              // 1-pixel checkerboard: every pixel individually addressed
  for (unsigned y = 0; y < LCD_H; y++) for (unsigned x = 0; x < LCD_W; x++) { uint8_t v = ((x ^ y) & 1) ? 255 : 0; px(x, y, v, v, v); }
}
void fb_lines(void) {                // left half: 1-px vertical lines, right half: 1-px horizontal lines, centre cross
  for (unsigned y = 0; y < LCD_H; y++) for (unsigned x = 0; x < LCD_W; x++) {
    uint8_t v = (x < LCD_W / 2) ? ((x & 1) ? 255 : 0) : ((y & 1) ? 255 : 0);
    px(x, y, v, v, v);
  }
  for (unsigned x = 0; x < LCD_W; x++) px(x, LCD_H / 2, 255, 0, 0);
  for (unsigned y = 0; y < LCD_H; y++) px(LCD_W / 2, y, 255, 0, 0);
}
void fb_ramps(void) {                // 256-step ramps: R, G, B, grey, then a 64-step grey for comparison
  for (unsigned y = 0; y < LCD_H; y++) {
    unsigned band = y / (LCD_H / 5);
    for (unsigned x = 0; x < LCD_W; x++) {
      uint8_t v = (uint8_t)(x * 256 / LCD_W);
      uint8_t v64 = (uint8_t)((x * 64 / LCD_W) * 4);
      switch (band) {
        case 0: px(x, y, v, 0, 0); break;
        case 1: px(x, y, 0, v, 0); break;
        case 2: px(x, y, 0, 0, v); break;
        case 3: px(x, y, v, v, v); break;
        default: px(x, y, v64, v64, v64); break;
      }
    }
  }
}

void fb_gradient(void) {
  for (unsigned y = 0; y < LCD_H; y++) for (unsigned x = 0; x < LCD_W; x++)
    px(x, y, (uint8_t)(x * 255 / (LCD_W-1)), (uint8_t)(y * 255 / (LCD_H-1)), (uint8_t)(255 - x * 255 / (LCD_W-1)));
}
