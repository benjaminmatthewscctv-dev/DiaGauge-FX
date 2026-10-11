// DiaGauge FX cyberdeck firmware, milestone 9: the full suite.
//   display + DMA2D graphics, VT100 terminal, page UI on the front buttons, microSD (FatFs/exFAT), QSPI settings,
//   RTC clock, ADC vitals, CAN listener, native USB (CDC console or mass-storage), host drawing/file API.
// Host commands travel inside ESC _ <cmd> ESC \ over J1 (USART1), USART3 or native USB so they never reach the screen.
#include "board.h"
#include "gfx.h"
#include "storage.h"
#include "vitals.h"
#include "canbus.h"
#include "obd.h"
#include "uds.h"
#include "kwp.h"
#include "input.h"
#include "ui.h"
#include "usb_device.h"
#include "usbd_cdc_if.h"
#include "fatfs/ff.h"
#include "video.h"
#include "iap.h"
#include "version.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define FW_NAME "m9 full suite, v" FW_VERSION
#include "theme.h"

static UART_HandleTypeDef huart1, huart3;
static char clk_note[64] = "HSE 25 MHz";
int sdram_init(void);
uint32_t sdram_test(uint32_t *ms_write, uint32_t *ms_read);
int display_init(void); int backlight_init(void); void backlight_set(unsigned percent); void power_enable(int on);
void fb_fill(uint8_t r, uint8_t g, uint8_t b); void fb_bars(void); void fb_gradient(void);
void fb_checker(void); void fb_lines(void); void fb_ramps(void);
int display_set_polarity(unsigned idx); int display_set_pixclk(unsigned mhz);
void console_init(void); void console_reset_parser(void); void console_clear(void); void console_putc(uint8_t ch); void console_puts(const char *s);
void console_set_apc_handler(void (*cb)(const char *));
void explore_run(void (*cb)(const char *)); void buzz_pin(unsigned i, unsigned ms);
void swi2c_scan_all(void (*cb)(const char *)); void swi2c_reset_hunt(void (*cb)(const char *));
int touch_init(char *msg, size_t n); int touch_read(uint16_t *x, uint16_t *y); int touch_irq_take(void); int touch_present(void);
void touch_cursor_update(uint16_t x, uint16_t y); void touch_probe(void (*cb)(const char *));
int spi_touch_read(int bus, unsigned cs, uint16_t *x, uint16_t *y, uint16_t *z);

void SysTick_Handler(void) { HAL_IncTick(); }

// ---- USART1 receive ring (interrupt fed) so bursts at 921600 never overrun the renderer
#define RX_RING (1u << 14)   // 16 KB: plenty for 921600 baud bursts, keeps static data inside the DTCM
static volatile uint8_t rxring[RX_RING];
static volatile uint32_t rx_head = 0, rx_tail = 0, rx_dropped = 0;
static uint32_t cur_baud = 115200;
void USART1_IRQHandler(void) {
  uint32_t isr = USART1->ISR;
  if (isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE)) USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NCF | USART_ICR_PECF;
  if (isr & USART_ISR_RXNE) {
    uint8_t b = (uint8_t)USART1->RDR;
    uint32_t next = (rx_head + 1) & (RX_RING - 1);
    if (next != rx_tail) { rxring[rx_head] = b; rx_head = next; } else rx_dropped++;
  }
}
static int xfer_src = 0;  // where the binary transfer in progress (J/w/I/U) is coming from, same numbering
static int cmd_src = 0;   // 1 = J1 UART, 2 = native USB: where the last byte came from (binary replies go back the same way)
static int getkey(uint8_t *ch) {
  if (rx_tail != rx_head) { *ch = rxring[rx_tail]; rx_tail = (rx_tail + 1) & (RX_RING - 1); cmd_src = 1; return 1; }
  if (usb_cdc_read(ch)) { cmd_src = 2; return 1; }   // native-USB input feeds the same console/APC parser as J1
  return 0;
}
static uint32_t rx_avail(void) { return (rx_head - rx_tail) & (RX_RING - 1); }
uint32_t link_baud(void) { return cur_baud; }
uint32_t link_dropped(void) { return rx_dropped; }

// Caches: instruction cache on; data cache on with the SDRAM window (framebuffers, JPEG and transfer buffers) mapped
// write-through so the LTDC always sees CPU writes. The only other bus masters are DMA2D (gfx.c invalidates after each
// job) and the LTDC (read-only). SDMMC, QSPI, JPEG and USB are all driven by the CPU here, so internal SRAM stays coherent.
static int cache_wb = 0;            // 0 = SDRAM write-through, 1 = write-back (writes leave the core as 32-byte bursts)
static uint32_t ltdc_underruns = 0; // LTDC FIFO underruns seen (horizontal jitter on the panel)
static void cache_sdram_mode(int wb) {
  MPU_Region_InitTypeDef r = {0};
  if (SCB->CCR & SCB_CCR_DC_Msk) SCB_CleanInvalidateDCache();   // only with the cache on: issued while it is off, this hangs this chip (since 2026-09-18 late)
  HAL_MPU_Disable();
  r.Enable = MPU_REGION_ENABLE; r.Number = MPU_REGION_NUMBER0; r.BaseAddress = SDRAM_BASE; r.Size = MPU_REGION_SIZE_32MB;
  r.AccessPermission = MPU_REGION_FULL_ACCESS; r.IsCacheable = MPU_ACCESS_CACHEABLE; r.IsShareable = MPU_ACCESS_NOT_SHAREABLE;
  r.IsBufferable = wb ? MPU_ACCESS_BUFFERABLE : MPU_ACCESS_NOT_BUFFERABLE;      // TEX1 C1 B1 = write-back write-allocate
  r.TypeExtField = wb ? MPU_TEX_LEVEL1 : MPU_TEX_LEVEL0; r.SubRegionDisable = 0; r.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  HAL_MPU_ConfigRegion(&r);
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
  __DSB(); __ISB();
  cache_wb = wb;
}
static void mark(char c);
static void cache_init(void) {
  mark('1');
  // (the clean-and-invalidate that used to sit here hangs the core since 2026-09-18 late evening; caches are off at reset anyway)
  mark('2');
  HAL_MPU_Disable();
  mark('3');
  MPU_Region_InitTypeDef r = {0};
  r.Enable = MPU_REGION_ENABLE; r.Number = MPU_REGION_NUMBER0; r.BaseAddress = SDRAM_BASE; r.Size = MPU_REGION_SIZE_32MB;
  r.AccessPermission = MPU_REGION_FULL_ACCESS; r.IsCacheable = MPU_ACCESS_CACHEABLE; r.IsShareable = MPU_ACCESS_NOT_SHAREABLE;
  r.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE; r.TypeExtField = MPU_TEX_LEVEL0; r.SubRegionDisable = 0; r.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  HAL_MPU_ConfigRegion(&r);
  mark('4');
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
  mark('5');
  __DSB(); __ISB();
  cache_wb = 0;
  SCB_EnableICache();
  mark('6');
  SCB_EnableDCache();
  mark('7');
}
static void ltdc_poll_underrun(void) {
  if (LTDC->ISR & LTDC_ISR_FUIF) { LTDC->ICR = LTDC_ICR_CFUIF; ltdc_underruns++; }
}

static void clock_init(void) {
  RCC_OscInitTypeDef o = {0};
  RCC_ClkInitTypeDef c = {0};
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
  o.OscillatorType = RCC_OSCILLATORTYPE_HSE; o.HSEState = RCC_HSE_ON;
  o.PLL.PLLState = RCC_PLL_ON; o.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  o.PLL.PLLM = 25; o.PLL.PLLN = 400; o.PLL.PLLP = RCC_PLLP_DIV2; o.PLL.PLLQ = 8;
  if (HAL_RCC_OscConfig(&o) != HAL_OK) {
    memset(&o, 0, sizeof o);
    o.OscillatorType = RCC_OSCILLATORTYPE_HSI; o.HSIState = RCC_HSI_ON; o.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    o.PLL.PLLState = RCC_PLL_ON; o.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    o.PLL.PLLM = 16; o.PLL.PLLN = 400; o.PLL.PLLP = RCC_PLLP_DIV2; o.PLL.PLLQ = 8;
    HAL_RCC_OscConfig(&o);
    strcpy(clk_note, "HSI fallback (HSE failed)");
  }
  HAL_PWREx_EnableOverDrive();
  c.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  c.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK; c.AHBCLKDivider = RCC_SYSCLK_DIV1;
  c.APB1CLKDivider = RCC_HCLK_DIV4; c.APB2CLKDivider = RCC_HCLK_DIV2;
  HAL_RCC_ClockConfig(&c, FLASH_LATENCY_6);
}

static void uart1_apply(uint32_t baud) {
  huart1.Instance = USART1;
  huart1.Init.BaudRate = baud; huart1.Init.WordLength = UART_WORDLENGTH_8B; huart1.Init.StopBits = UART_STOPBITS_1;
  huart1.Init.Parity = UART_PARITY_NONE; huart1.Init.Mode = UART_MODE_TX_RX; huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  HAL_UART_Init(&huart1);
  __HAL_UART_ENABLE_IT(&huart1, UART_IT_RXNE);
  // Above the JPEG codec (4) and its DMA (3): at 4 Mbaud a byte arrives every 2.5 us, and a frame sent over J1 must not lose one
  // while the previous frame decodes. The handler only moves one byte into the ring.
  HAL_NVIC_SetPriority(USART1_IRQn, 2, 0); HAL_NVIC_EnableIRQ(USART1_IRQn);
  cur_baud = baud;
}

static void uart_init(void) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_USART1_CLK_ENABLE(); __HAL_RCC_USART3_CLK_ENABLE();
  g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  g.Alternate = GPIO_AF7_USART1; g.Pin = GPIO_PIN_9 | GPIO_PIN_10;  HAL_GPIO_Init(GPIOA, &g);
  g.Alternate = GPIO_AF7_USART3; g.Pin = GPIO_PIN_10 | GPIO_PIN_11; HAL_GPIO_Init(GPIOC, &g);
  huart3.Instance = USART3;
  huart3.Init.BaudRate = 115200; huart3.Init.WordLength = UART_WORDLENGTH_8B; huart3.Init.StopBits = UART_STOPBITS_1;
  huart3.Init.Parity = UART_PARITY_NONE; huart3.Init.Mode = UART_MODE_TX_RX; huart3.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart3.Init.OverSampling = UART_OVERSAMPLING_16;
  HAL_UART_Init(&huart3);
  uart1_apply(115200);
}

static void mark(char c) { while (!(USART1->ISR & USART_ISR_TXE)) {} USART1->TDR = (uint8_t)c; }
static void say(const char *s) {
  HAL_UART_Transmit(&huart1, (const uint8_t *)s, strlen(s), 100);
  HAL_UART_Transmit(&huart3, (const uint8_t *)s, strlen(s), 100);
  usb_cdc_write((const uint8_t *)s, strlen(s));
}
static void report(const char *t) { console_puts(t); say(t); }
static void reply_src(const char *s) {
  if (cmd_src == 2) usb_cdc_write((const uint8_t *)s, strlen(s));
  else HAL_UART_Transmit(&huart1, (const uint8_t *)s, (uint16_t)strlen(s), 100);
}
void app_run_explorer(void) { explore_run(report); }

typedef struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } outpin_t;
static const outpin_t cands[] = { OUT_CANDIDATES };
#define NCANDS (sizeof cands / sizeof cands[0])
static int cand_index(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'd') return 10 + ch - 'a';
  return -1;
}
static void out_mode(unsigned i) {
  GPIO_InitTypeDef g = {0};
  g.Pin = cands[i].pin; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(cands[i].port, &g);
}

// ---- binary transfer modes fed from the serial/USB stream
static volatile uint32_t image_pending = 0;   // bytes still expected in raw image mode
static uint32_t pending_baud = 0;
static uint32_t upload_pending = 0, upload_done = 0;   // bytes still expected / written for U<file>
static uint32_t xfer_last_rx = 0;                      // last byte time for the binary modes (reset when a transfer starts)
// J<len>: one JPEG frame (video streaming / second-monitor mode) ; w<len> <crc>: a firmware image for self-update
#define FRAME_BUF ((uint8_t *)(SDRAM_BASE + 16u * 1024u * 1024u))
#define FRAME_MAX (2u * 1024u * 1024u)
static uint32_t frame_pending = 0, frame_len = 0, frame_fill = 0;
static uint32_t fw_pending = 0, fw_len = 0, fw_fill = 0, fw_crc = 0;
static uint32_t fw_drawn = 0, fw_msg_until = 0;   // last progress redraw; when to leave an update message on screen

// What an update looks like on the display itself. A phone or tablet user often has nothing else to watch, and the one moment that
// matters - programming, when losing power would leave the board needing the J1 bootloader - has to say so plainly. The canvas page
// never redraws on its own, so nothing paints over this while the bytes arrive.
#define FWBAR_X 150
#define FWBAR_Y 270
#define FWBAR_W 500
#define FWBAR_H 26
static void fw_screen(const char *title, const char *detail, uint32_t col, int pct) {
  if (ui_page() != PAGE_CANVAS) ui_set_page(PAGE_CANVAS);
  gfx_clear(RGB(0, 0, 0));
  gfx_text_center(150, 2, C_WHITE, GFX_TRANSPARENT, title);
  gfx_text_center(215, 1, col, GFX_TRANSPARENT, detail);
  if (pct >= 0) gfx_bar(FWBAR_X, FWBAR_Y, FWBAR_W, FWBAR_H, pct, C_ACCENT, C_PANEL);
}
static void fw_progress(uint32_t fill, uint32_t len) {
  gfx_bar(FWBAR_X, FWBAR_Y, FWBAR_W, FWBAR_H, len ? (int)((uint64_t)fill * 100u / len) : 0, C_ACCENT, C_PANEL);
}

static void reply_src(const char *s);   // answer on the link the command came from (defined after say)
static FIL upload_file; static int upload_open = 0;
#define UPBUF ((uint8_t *)(SDRAM_BASE + 12u * 1024u * 1024u))
#define UPBUF_SIZE 32768u
static uint32_t upbuf_fill = 0;
static char upload_name[96];

static char upload_err[64] = "";
static int upload_flush(void) {   // 0 = ok; on failure records why and returns -1
  UINT n = 0;
  if (!upload_open || !upbuf_fill) return 0;
  FRESULT r = f_write(&upload_file, UPBUF, upbuf_fill, &n);
  if (r != FR_OK || n != upbuf_fill) { snprintf(upload_err, sizeof upload_err, "f_write=%d wrote %lu/%lu, sd err 0x%lX at block %lu", r, (unsigned long)n, (unsigned long)upbuf_fill, (unsigned long)sd_last_error(), (unsigned long)sd_last_error_block()); upbuf_fill = 0; return -1; }
  upbuf_fill = 0;
  return 0;
}
static void upload_finish(const char *why) {
  char line[160];
  int bad = upload_flush() || upload_err[0];
  if (upload_open) { f_close(&upload_file); upload_open = 0; }
  if (bad) snprintf(line, sizeof line, "upload FAILED after %lu bytes -> %s (%s)\r\n", (unsigned long)upload_done, upload_name, upload_err);
  else snprintf(line, sizeof line, "upload %s: %lu bytes -> %s\r\n", why, (unsigned long)upload_done, upload_name);
  say(line);
  upload_pending = 0;
}

// ---- helpers for command parsing
static const char *skipsp(const char *s) { while (*s == ' ') s++; return s; }
static uint32_t hexcol(const char **s) { char *e; uint32_t v = strtoul(*s, &e, 16); *s = e; return v & 0xFFFFFF; }
static int nextint(const char **s) { char *e; long v = strtol(*s, &e, 10); *s = e; return (int)v; }
// Drawing coordinates from the host: clamped so a typo cannot overflow the clipping maths or loop for minutes
static int nextc(const char **s) { int v = nextint(s); return v < -4096 ? -4096 : v > 4096 ? 4096 : v; }
static int nextsc(const char **s) { int v = nextint(s); return v < 1 ? 1 : v > 16 ? 16 : v; }

static void help(void) {
  say("host commands (ESC _ <cmd> ESC \\):\r\n"
      "  ?            this list                  A  about/pinout summary\r\n"
      "  G<0-7> g gg  page n / next / prev       b<0-7> backlight 0-70%  d<sec> idle dim seconds\r\n"
      "  k<YYYYMMDDhhmmss> set clock   K clock   m vitals   S link stats   x save settings  Z defaults\r\n"
      "  L<dir> list   R<file> cat   F<file> download   U<file> <bytes> upload raw   E<dir> mkdir   V<file> view BMP   Y<file> screenshot\r\n"
      "  Q<hexaddr> <len> QSPI hex dump   q<file> QSPI -> SD backup (64 MB)   N<dir> image folder\r\n"
      "  C<kbps> CAN listen-only   Cn<kbps> normal   Cs stats   Cx <id> <hex..> send   C0 off\r\n"
      "  Cl live car data (Cl0 off; Cl 0C 0D.. picks PIDs)  Cv values  Cq supported PIDs  Ci VIN  Cg<name> log to card (Cg0)\r\n"
      "  Cp<pid> one PID   Cd / Cd7 / Cda stored / pending / permanent codes   Cc! clear codes   Ce1 29-bit addressing\r\n"
      "  Cu UDS to one module: s scan  e <req> select  n3 session  r<DID> read  c codes  k! clear  x raw  d DID scan  p profile  a all-module codes\r\n"
      "  Ck KWP2000 (2008 Chrysler, after Cue select): i identify  e<id> ECU-id  r<lid> read local data  s<sub> session\r\n"
      "  Ca detect the bus on the wired pins (listen-only): bitrate, frames/s, ids heard -> CAN-C 6/14 or CAN-IHS 3/11\r\n"
      "  Dc <rgb>  Dr x y w h <rgb>  Do x y w h <rgb>  Dl x1 y1 x2 y2 <rgb>  Dt x y scale <rgb> text  Db x y w h pct <rgb>\r\n"
      "  M usb mass-storage   Mc usb serial   Mb boot as drive on/off   I raw 800x480 BGR image   T1-5 patterns\r\n"
      "  J<len> JPEG frame (video / 2nd monitor, ack '.')   P<file> play MJPEG AVI   p stop   j leave video page\r\n"
      "  w<len> <crc32hex> firmware self-update (image follows; verified, programmed from RAM, then reset)\r\n"
      "  H identify: one machine-readable line with the firmware version, build and limits\r\n"
      "  O<text> notice in the status bar for 3 s, without leaving the page (dash, terminal, clock, CAN, about)\r\n"
      "  B<1|2|4|9|7|8> baud 115200/230400/460800/921600/2M/4M   e explorer   i/r soft-I2C hunts   t/u/X touch   z<idx> tone\r\n"
      "  s SDRAM test   h<idx>/l<idx> drive output pin   p/P PA4 high/low   v<hex> polarity   f<0-9> pixel clock\r\n"
      "  o? dashboard: og state  ot<theme> ol<4|6> os<slot> <tile> ov<1-4> <value> [max] [label] [unit] | ov<n> clear  on<note> oc<slot> <rrggbb>\r\n");
}

// ---- Bluetooth module on USART2 (PA2 TX / PA3 RX). The stock firmware drove a BLE module there with AT commands (AT+SCAN,
// AT+CONNECT=, AT+ROLECHANGE, AT+UART=230400 ...) to reach its OBD dongle. `a` probes it; nothing else touches the port.
static UART_HandleTypeDef huart2;
static uint32_t bt_baud = 0;
static void bt_open(uint32_t baud) {
  if (bt_baud == baud) return;
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_USART2_CLK_ENABLE();
  GPIO_InitTypeDef g = {0};
  g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF7_USART2;
  g.Pin = GPIO_PIN_2 | GPIO_PIN_3; HAL_GPIO_Init(GPIOA, &g);
  if (bt_baud) HAL_UART_DeInit(&huart2);
  huart2.Instance = USART2;
  huart2.Init.BaudRate = baud; huart2.Init.WordLength = UART_WORDLENGTH_8B; huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE; huart2.Init.Mode = UART_MODE_TX_RX; huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  HAL_UART_Init(&huart2);
  bt_baud = baud;
}
// Sends `tx` (plus CR LF when crlf) and collects whatever comes back until `ms` of silence; printable text, other bytes as '.'.
static int bt_xfer(const char *tx, int crlf, char *rx, int n, uint32_t ms) {
  uint8_t c;
  __HAL_UART_CLEAR_OREFLAG(&huart2);
  while (HAL_UART_Receive(&huart2, &c, 1, 0) == HAL_OK) {}
  if (tx && *tx) HAL_UART_Transmit(&huart2, (uint8_t *)tx, (uint16_t)strlen(tx), 200);
  if (crlf) HAL_UART_Transmit(&huart2, (uint8_t *)"\r\n", 2, 20);
  int k = 0; uint32_t last = HAL_GetTick();
  while (HAL_GetTick() - last < ms && k < n - 1) {
    __HAL_UART_CLEAR_OREFLAG(&huart2);
    if (HAL_UART_Receive(&huart2, &c, 1, 2) == HAL_OK) { rx[k++] = (c >= 32 && c < 127) ? (char)c : (c == '\r' || c == '\n') ? '|' : '.'; last = HAL_GetTick(); }
  }
  rx[k] = 0;
  return k;
}

// Maintenance commands delivered as ESC _ <cmd> ESC \  by the host.
static void apc_handler(const char *cmd) {
  char line[160];
  if (!cmd[0]) return;
  ui_activity();
  char c = cmd[0];
  const char *a = cmd + 1;
  if (c == 'J' || c == 'w' || c == 'I' || c == 'U') xfer_src = cmd_src;
  switch (c) {
  case '?': help(); break;
  case 'O': if (*a) ui_toast(a); break;   // quiet on purpose: phones forward every notification with this
  case 'a': {   // Bluetooth module: `a` = find it (AT at each common rate), `a<baud> <text>` = send one line, `a<baud>` = just listen
    char r[120];
    if (!*a) {
      static const uint32_t rates[] = { 9600, 230400, 115200, 57600, 38400, 19200, 460800 };
      for (unsigned i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        bt_open(rates[i]);
        int n = bt_xfer("AT", 1, r, sizeof r, 300);
        if (!n) n = bt_xfer("AT+INFO?", 1, r, sizeof r, 300);
        snprintf(line, sizeof line, "bt %6lu: %s\r\n", (unsigned long)rates[i], n ? r : "(no answer)"); say(line);
      }
    } else {
      const char *s = a; uint32_t baud = strtoul(s, (char **)&s, 10); if (!baud) baud = bt_baud ? bt_baud : 9600;
      s = skipsp(s);
      bt_open(baud);
      int n = bt_xfer(s, *s != 0, r, sizeof r, *s ? 800 : 3000);
      snprintf(line, sizeof line, "bt %lu > %s: %s\r\n", (unsigned long)baud, *s ? s : "(listen)", n ? r : "(no answer)"); say(line);
    }
  } break;
  case 'H':  // identity for tools and the phone app. key=value fields; `built` is last because the compiler's date contains spaces
    snprintf(line, sizeof line, "hello DiaGauge-FX fw=%s code=%d proto=1 max=%lu panel=%dx%d built=%s %s\r\n",
             FW_VERSION, FW_VERSION_CODE, (unsigned long)IAP_MAX_LEN, LCD_W, LCD_H, __DATE__, __TIME__);
    say(line); break;
  case 'A': ui_set_page(PAGE_ABOUT); say("about page shown\r\n"); break;
  case 'G': if (*a >= '0' && *a < '0' + PAGE_COUNT) { ui_set_page(*a - '0'); snprintf(line, sizeof line, "page -> %s\r\n", ui_page_name(ui_page())); say(line); } break;
  case 'g': if (*a == 'g') ui_prev_page(); else ui_next_page(); snprintf(line, sizeof line, "page -> %s\r\n", ui_page_name(ui_page())); say(line); break;
  case 'b': if (*a >= '0' && *a <= '9') { unsigned pct = (unsigned)(*a - '0') * 10; if (pct > 70) pct = 70; settings.backlight = (uint8_t)pct; ui_apply_backlight(); snprintf(line, sizeof line, "backlight -> %u%%\r\n", pct); say(line); } break;
  case 'd': { int s = atoi(a); if (s < 0) s = 0; settings.dim_secs = (uint16_t)s; snprintf(line, sizeof line, "idle dim after %d s (0 = never)\r\n", s); say(line); } break;
  case 'k': { datetime_t t; if (rtc_parse(a, &t) == 0 && rtc_set(&t) == 0) { rtc_format(&t, line, sizeof line, 1, 1); say("clock set: "); say(line); say("\r\n"); } else say("clock: use k YYYYMMDDhhmmss\r\n"); } break;
  case 'K': { datetime_t t; if (rtc_get(&t) == 0) { rtc_format(&t, line, sizeof line, 1, 1); say(line); say(rtc_valid() ? " (set)" : " (NOT set)"); } else say("RTC unavailable"); snprintf(line, sizeof line, "  [%s]\r\n", rtc_diag_text()); say(line); } break;
  case 'm': { vitals_t v; vitals_read(&v); snprintf(line, sizeof line, "vitals: VDDA %lu mV, core %ld C, PC5 %lu mV (%lu raw), uptime %lu s, SD %s, QSPI %s, USB %s\r\n",
      (unsigned long)v.vdda_mv, (long)v.temp_c, (unsigned long)v.pc5_mv, (unsigned long)v.pc5_raw, (unsigned long)v.uptime_s, sd_status_text(), qspi_ok() ? "ok" : "none", usb_status_text()); say(line); } break;
  case 'S': snprintf(line, sizeof line, "stats: baud %lu, rx dropped %lu, ring %lu, usb %s, page %s, ltdc underruns %lu, sdram cache %s\r\n", (unsigned long)cur_baud, (unsigned long)rx_dropped, (unsigned long)rx_avail(), usb_status_short(), ui_page_name(ui_page()), (unsigned long)ltdc_underruns, cache_wb ? "write-back" : "write-through"); say(line); break;
  case 'n': cache_sdram_mode(*a == '1'); ltdc_underruns = 0; snprintf(line, sizeof line, "SDRAM cache mode -> %s (underrun counter reset)\r\n", cache_wb ? "write-back" : "write-through"); say(line); break;
  case 'x': settings.page = (uint8_t)ui_page(); { int r = settings_save(); snprintf(line, sizeof line, "settings %s\r\n", r == 0 ? "saved to QSPI" : "save FAILED"); say(line); ui_toast(line); } break;
  case 'Z': settings_defaults(); ui_apply_backlight(); say("settings reset to defaults (not saved; x to save)\r\n"); break;
  case 'L': sd_ls(*a ? a : "/", report); break;
  case 'R': if (*a) sd_cat(a, say, 1u << 20); break;
  case 'F': {   // F<path>: binary download. Reply "file <bytes>\n" then the raw bytes (or "file 0\n" on error)
    FIL f; UINT n;
    if (!*a || !sd_mounted() || f_open(&f, a, FA_READ) != FR_OK) { say("file 0\n"); break; }
    snprintf(line, sizeof line, "file %lu\n", (unsigned long)f_size(&f)); say(line);
    int src = cmd_src;   // reply only on the link that asked, so the other one does not stall the transfer
    while (f_read(&f, UPBUF, UPBUF_SIZE, &n) == FR_OK && n) {
      if (src == 2) usb_cdc_write(UPBUF, n);
      else HAL_UART_Transmit(&huart1, UPBUF, (uint16_t)n, 5000);
    }
    f_close(&f);
  } break;
  case 'E': { FRESULT r = *a ? f_mkdir(a) : FR_INVALID_NAME; snprintf(line, sizeof line, "mkdir %s: %s\r\n", a, r == FR_OK ? "ok" : r == FR_EXIST ? "already exists" : "failed"); say(line); } break;
  case 'N': if (*a) { strncpy(settings.imgdir, a, sizeof settings.imgdir - 1); settings.imgdir[sizeof settings.imgdir - 1] = 0; snprintf(line, sizeof line, "image folder -> %s\r\n", settings.imgdir); say(line); } break;
  case 'U': {   // U<path> <bytes>: raw bytes follow the command
    const char *sp = strchr(a, ' ');
    if (!sp || !sd_mounted()) { say("upload: U<path> <bytes>, SD must be mounted\r\n"); break; }
    size_t nl = (size_t)(sp - a); if (nl >= sizeof upload_name) nl = sizeof upload_name - 1;
    memcpy(upload_name, a, nl); upload_name[nl] = 0;
    uint32_t len = strtoul(sp + 1, 0, 10);
    if (!len || f_open(&upload_file, upload_name, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { say("upload: cannot create file\r\n"); break; }
    upload_open = 1; upload_pending = len; upload_done = 0; upbuf_fill = 0; xfer_last_rx = HAL_GetTick(); upload_err[0] = 0;
    snprintf(line, sizeof line, "upload: send %lu raw bytes for %s\r\n", (unsigned long)len, upload_name); say(line);
  } break;
  case 'V': { char err[96]; ui_show_image(*a ? a : "/test.bmp", err, sizeof err); say(err); say("\r\n"); } break;
  case 'Y': { const char *p = *a ? a : "/screenshot.bmp"; int r = gfx_screenshot(p); snprintf(line, sizeof line, "screenshot %s: %s\r\n", p, r == 0 ? "saved" : "FAILED (SD mounted?)"); say(line); } break;
  case 'Q': {   // Q<hexaddr> <len>: hex dump from the QSPI flash
    const char *s = a; uint32_t addr = strtoul(s, (char **)&s, 16); s = skipsp(s); uint32_t len = strtoul(s, 0, 10); if (!len || len > 4096) len = 256;
    uint8_t buf[16];
    for (uint32_t off = 0; off < len; off += 16) {
      uint32_t n = len - off > 16 ? 16 : len - off;
      if (qspi_read(addr + off, buf, n)) { say("QSPI read failed\r\n"); break; }
      int p = snprintf(line, sizeof line, "%08lX: ", (unsigned long)(addr + off));
      for (uint32_t i = 0; i < n; i++) p += snprintf(line + p, sizeof line - p, "%02X ", buf[i]);
      p += snprintf(line + p, sizeof line - p, " ");
      for (uint32_t i = 0; i < n; i++) p += snprintf(line + p, sizeof line - p, "%c", buf[i] >= 32 && buf[i] < 127 ? buf[i] : '.');
      snprintf(line + p, sizeof line - p, "\r\n"); say(line);
    }
  } break;
  case 'q': qspi_backup_to_sd(*a ? a : "/qspi_backup.bin", 64u * 1024u * 1024u, report); break;
  case 'o': {   // dashboard options: ot theme, ol layout, os slot tile, ov host value, on note, oc custom colour
    const char *s = skipsp(a + 1);
    switch (*a) {
      case 't': { int i = theme_find(s);
        if (i < 0) { say("themes:"); for (int k = 0; k < THEME_COUNT; k++) { snprintf(line, sizeof line, " %d=%s%s", k, theme_name(k), k == settings.theme ? "*" : ""); say(line); } say("   (ot<name|n>; C button on the dashboard steps them)\r\n"); }
        else { ui_set_theme(i); snprintf(line, sizeof line, "theme -> %s\r\n", theme_name(i)); say(line); } } break;
      case 'l': { int n = atoi(s); if (ui_set_layout(n) < 0) say("layout: ol4 (2x2 tiles) or ol6 (3x2 tiles)\r\n"); else { snprintf(line, sizeof line, "layout -> %d tiles\r\n", n); say(line); } } break;
      case 's': { int slot = nextint(&s) - 1; s = skipsp(s); int t = ui_tile_find(s);
        if (slot < 0 || slot > 5 || t < 0) {
          say("tiles:"); for (int k = 0; k < TILE_COUNT; k++) { snprintf(line, sizeof line, " %s", ui_tile_name(k)); say(line); }
          say("\r\nslots:"); for (int k = 0; k < 6; k++) { snprintf(line, sizeof line, " %d=%s", k + 1, ui_tile_name(settings.tiles[k])); say(line); }
          say("\r\nusage: os<slot 1-6> <tile>\r\n");
        } else { ui_set_tile(slot, t); snprintf(line, sizeof line, "slot %d -> %s\r\n", slot + 1, ui_tile_name(t)); say(line); } } break;
      case 'g': {   // one machine-readable line with the whole dashboard state, for the phone app's designer
        snprintf(line, sizeof line, "dash theme=%s layout=%d tiles=", theme_name(settings.theme), settings.layout == 6 ? 6 : 4); say(line);
        for (int k = 0; k < 6; k++) { snprintf(line, sizeof line, "%s%s", k ? "," : "", ui_tile_name(settings.tiles[k])); say(line); }
        say(" colors="); for (int i = 0; i < TC_COUNT; i++) { snprintf(line, sizeof line, "%s%06lX", i ? "," : "", (unsigned long)theme_c[i]); say(line); }
        say(" custom="); for (int i = 0; i < TC_COUNT; i++) { snprintf(line, sizeof line, "%s%06lX", i ? "," : "", (unsigned long)settings.custom[i]); say(line); }
        say(" themes="); for (int k = 0; k < THEME_COUNT; k++) { snprintf(line, sizeof line, "%s%s", k ? "," : "", theme_name(k)); say(line); }
        say(" tiletypes="); for (int k = 0; k < TILE_COUNT; k++) { snprintf(line, sizeof line, "%s%s", k ? "," : "", ui_tile_name(k)); say(line); }
        say(" slots="); for (int i = 0; i < TC_COUNT; i++) { snprintf(line, sizeof line, "%s%s", i ? "," : "", theme_slot_name(i)); say(line); }
        snprintf(line, sizeof line, " backlight=%u note=%s\r\n", settings.backlight, ui_note_text()); say(line);
      } break;
      case 'v': { int n = nextint(&s) - 1; s = skipsp(s); char *e;
        if (n >= 0 && n <= 3 && (strncmp(s, "clear", 5) == 0 || (*s == '-' && (s[1] == 0 || s[1] == ' ')))) { ui_host_clear(n); snprintf(line, sizeof line, "host%d cleared\r\n", n + 1); say(line); break; }
        float v = strtof(s, &e);
        if (n < 0 || n > 3 || e == s) { say("usage: ov<1-4> <value> [max] [label words][|unit]  |  ov<n> clear   (host1..host4 dial tiles)\r\n"); break; }
        s = skipsp(e); float mx = 100;
        if (*s == '-' || *s == '.' || (*s >= '0' && *s <= '9')) { mx = strtof(s, &e); s = skipsp(e); }
        // the rest of the line is the label, spaces allowed; "label|unit" splits off a unit for the number
        char label[20] = "", unit[6] = ""; int k = 0;
        while (*s && *s != '|' && k < 19) { if ((uint8_t)*s >= 32) label[k++] = *s; s++; }   // control characters (a host's CR/LF) dropped
        label[k] = 0;
        while (k > 0 && label[k - 1] == ' ') label[--k] = 0;
        while (*s && *s != '|') s++;
        if (*s == '|') { s = skipsp(s + 1); k = 0; while (*s && *s != ' ' && k < 5) { if ((uint8_t)*s >= 32) unit[k++] = *s; s++; } unit[k] = 0; }
        ui_host_value(n, v, mx, label, unit); snprintf(line, sizeof line, "host%d <- %s\r\n", n + 1, skipsp(a + 2)); say(line); } break;
      case 'n': ui_note(s); say("note set\r\n"); break;
      case 'c': { char tok[10] = ""; int k = 0; while (*s && *s != ' ' && k < 9) tok[k++] = *s++; tok[k] = 0; s = skipsp(s); int slot = theme_slot_find(tok);
        if (slot < 0 || !*s) {
          say("custom palette (oc<slot> <rrggbb>, switches to the custom theme):\r\n");
          for (int i = 0; i < TC_COUNT; i++) { snprintf(line, sizeof line, "  %d %-7s %06lX\r\n", i, theme_slot_name(i), (unsigned long)settings.custom[i]); say(line); }
        } else { settings.custom[slot] = hexcol(&s); ui_set_theme(THEME_CUSTOM); snprintf(line, sizeof line, "custom %s -> %06lX (theme custom)\r\n", theme_slot_name(slot), (unsigned long)settings.custom[slot]); say(line); } } break;
      default: say("dashboard: og state | ot<theme> themes | ol<4|6> layout | os<slot> <tile> | ov<1-4> <value> [max] [label] [unit] | ov<n> clear | on<text> note | oc<slot> <rrggbb> custom colour | x saves\r\n"); break;
    }
  } break;
  case 'C': {
    if (*a == 's') { snprintf(line, sizeof line, "CAN: %s %lu kbps %s, %lu frames, %lu/s, %lu errors\r\n", can_up() ? "up" : "off", (unsigned long)can_bitrate(), can_is_silent() ? "listen-only" : "normal", (unsigned long)can_rx_count(), (unsigned long)can_rx_rate(), (unsigned long)can_err_count()); say(line);
      for (int i = 0; i < 16; i++) { can_frame_t f; if (can_last(i, &f)) break; char ft[64]; can_frame_text(&f, ft, sizeof ft); snprintf(line, sizeof line, "  %s\r\n", ft); say(line); } }
    else if (*a == 'x') {   // Cx <id> <hex bytes...>
      const char *s = skipsp(a + 1); uint32_t id = strtoul(s, (char **)&s, 16); uint8_t d[8]; int n = 0;
      while (n < 8) { s = skipsp(s); if (!*s) break; d[n++] = (uint8_t)strtoul(s, (char **)&s, 16); }
      int r = can_send(id, id > 0x7FF, d, (uint8_t)n);
      snprintf(line, sizeof line, "CAN send %lX [%d]: %s\r\n", (unsigned long)id, n, r == 0 ? "queued" : r == -2 ? "refused (listen-only; use Cn<kbps>)" : "failed"); say(line);
    } else if (*a == 'l') {   // Cl: live car data on (dashboard set) / Cl0 off / Cl 0C 0D 05 ..: poll exactly these PIDs
      if (a[1] == '0' && !a[2]) { obd_live_set(0); obd_log_stop(); say("OBD live off\r\n"); }
      else {
        uint8_t set[32]; int n = 0; const char *s = skipsp(a + 1);
        while (*s && n < 32) { char *e; unsigned v = (unsigned)strtoul(s, &e, 16); if (e == s) break; set[n++] = (uint8_t)v; s = skipsp(e); }
        int kept = obd_set_poll(n ? set : 0, n);
        obd_live_set(1);
        snprintf(line, sizeof line, "OBD live ON, polling %d PID(s)%s%s\r\n", kept, obd_discovered() ? "" : " (no answer to the supported-PID query yet)",
                 (can_up() && !can_is_silent()) ? "" : " - CAN must be up in normal mode: Cn500"); say(line);
      }
    } else if (*a == 'v') {   // Cv: one-line snapshot of the live values (dashboard keys first, then every other polled PID)
      char lv[400]; obd_live_text(lv, sizeof lv); say(lv); say("\r\n");
    } else if (*a == 'q') {   // Cq: what the car supports (Mode 01 bitmaps), one "PID key name|unit" line per decodable PID
      int n = obd_discover();
      if (n < 0) say("CAN not ready (Cn500)\r\n");
      else {
        snprintf(line, sizeof line, "supported %d PID(s)%s\r\n", n, n == 0 ? " - no reply to PID 00 (ignition on? bitrate?)" : ""); say(line);
        for (int i = 0; i < obd_table_count(); i++) {
          uint8_t pid; const char *k, *nm, *u; obd_table_get(i, &pid, &k, &nm, &u);
          if (n == 0 || obd_supported(pid)) { snprintf(line, sizeof line, "  %02X %s %s|%s\r\n", pid, k, nm, u); say(line); }
        }
      }
    } else if (*a == 'i') {   // Ci: VIN + calibration ID (Mode 09)
      char vin[24], cal[24]; int r = obd_identify(vin, sizeof vin, cal, sizeof cal);
      if (r < 0) say("CAN not ready (Cn500)\r\n");
      else { snprintf(line, sizeof line, "VIN=%s CAL=%s\r\n", vin[0] ? vin : "(no reply)", cal[0] ? cal : "-"); say(line); }
    } else if (*a == 'g') {   // Cg<name>: log the polled PIDs to /obd/log/<name>.csv on the card; Cg0 stops
      if (a[1] == '0' && !a[2]) { obd_log_stop(); say("log stopped\r\n"); }
      else { int r = obd_log_start(a + 1); snprintf(line, sizeof line, "%s\r\n", r == 0 ? obd_log_name() : r == -1 ? "no card mounted" : "cannot open the log file"); say(line); }
    } else if (*a == 'a') {   // Ca: listen-only bus detection on whatever OBD pins we are wired to
      obd_live_set(0);
      can_detect_t det; int r = can_autodetect(&det, 300);
      if (r != 0) say("no CAN traffic heard at 500/250/125/1000/100/50 kbps - check the wiring (OBD pins 6/14 or 3/11) and that the ignition is on\r\n");
      else {
        const char *bus = det.kbps == 500 ? "CAN-C powertrain (OBD pins 6/14)" : det.kbps == 125 ? "CAN-IHS interior (OBD pins 3/11)"
                        : det.kbps == 250 ? "250 kbps bus (J1939 / some body nets)" : "CAN bus";
        snprintf(line, sizeof line, "bus: %lu kbps, %lu frames/s, %lu errors -> %s\r\n", (unsigned long)det.kbps, (unsigned long)det.fps, (unsigned long)det.errs, bus); say(line);
        int p = snprintf(line, sizeof line, "ids:");
        for (int i = 0; i < det.nids && p < (int)sizeof line - 12; i++) p += snprintf(line + p, sizeof line - p, " %lX", (unsigned long)det.ids[i]);
        snprintf(line + p, sizeof line - p, "\r\n"); say(line);
        say("CAN left up listen-only at that rate; Cn<kbps> to talk to the car\r\n");
      }
    } else if (*a == 'u') {   // Cu...: UDS to one module (Phase 2, read-only). Cu? lists the sub-commands.
      const char *b = a + 1; char sub = *b ? *b : '?'; const char *arg = skipsp(b + 1);
      uds_ecu_t cur = uds_selected();
      switch (sub) {
        case 's': {   // Cus [from to]: probe the diagnostic id range with tester-present, list who answers
          uint32_t from = 0x700, to = 0x7FF;
          if (*arg) { char *e; from = strtoul(arg, &e, 16); if (e != arg) { const char *t = skipsp(e); if (*t) to = strtoul(t, 0, 16); } }
          uds_ecu_t found[24]; int n = uds_scan(from, to, found, 24);
          if (n < 0) { say("CAN not ready (Cn500)\r\n"); break; }
          snprintf(line, sizeof line, "%d module(s) answered tester-present in %03lX..%03lX\r\n", n, (unsigned long)from, (unsigned long)to); say(line);
          for (int i = 0; i < n; i++) {
            snprintf(line, sizeof line, "  req %03lX -> resp %03lX%s\r\n", (unsigned long)found[i].req, (unsigned long)found[i].resp,
                     found[i].req == 0x7E0 ? "  (PCM / engine)" : found[i].req == 0x7E1 ? "  (TCM / transmission)" : ""); say(line);
          }
        } break;
        case 'e': {   // Cue <req> [resp]: select the module to talk to
          char *e; uint32_t rq = strtoul(arg, &e, 16), rs = 0;
          if (e == arg) { say("Cue <req hex> [resp hex]   e.g. Cue 7E0\r\n"); break; }
          const char *t = skipsp(e); if (*t) rs = strtoul(t, 0, 16);
          uds_select(rq, rs); cur = uds_selected();
          snprintf(line, sizeof line, "module %03lX -> %03lX selected\r\n", (unsigned long)cur.req, (unsigned long)cur.resp); say(line);
        } break;
        case 't': { int r = uds_tester_present(); snprintf(line, sizeof line, "tester present: %s\r\n", r == 0 ? "ok" : r == -4 ? uds_nrc_text(uds_last_nrc()) : r == -3 ? "no reply" : "CAN not ready"); say(line); } break;
        case 'n': {   // Cun<sess>: diagnostic session (1 default, 3 extended), kept alive while active
          uint8_t s = (uint8_t)(*arg ? strtoul(arg, 0, 16) : 3); int r = uds_session(s);
          snprintf(line, sizeof line, "session %02X: %s\r\n", s, r == 0 ? "active (kept alive)" : r == -4 ? uds_nrc_text(uds_last_nrc()) : r == -3 ? "no reply" : "CAN not ready"); say(line);
        } break;
        case 'r': {   // Cur<DID>: ReadDataByIdentifier, decoded through the profile when it knows the DID
          uint16_t did = (uint16_t)strtoul(arg, 0, 16); uint8_t d[200]; int n = uds_read_did(did, d, sizeof d);
          if (n < 0) snprintf(line, sizeof line, "DID %04X: %s\r\n", did, n == -4 ? uds_nrc_text(uds_last_nrc()) : n == -3 ? "no reply" : "CAN not ready");
          else {
            char txt[120]; const char *k, *nm, *u; int f; float s, o; uds_decode(did, d, n, txt, sizeof txt);
            if (uds_did_info(did, &k, &nm, &u, &f, &s, &o)) snprintf(line, sizeof line, "DID %04X %s (%s): %s\r\n", did, nm, k, txt);
            else snprintf(line, sizeof line, "DID %04X [%d]: %s\r\n", did, n, txt);
          }
          say(line);
        } break;
        case 'c': {   // Cuc [mask]: the selected module's trouble codes (0x19 02)
          uint8_t mask = *arg ? (uint8_t)strtoul(arg, 0, 16) : 0xFF; uds_dtc_t dt[32]; int n = uds_read_dtcs(mask, dt, 32);
          if (n < 0) { snprintf(line, sizeof line, "module codes: %s\r\n", n == -4 ? uds_nrc_text(uds_last_nrc()) : n == -3 ? "no reply" : "CAN not ready"); say(line); break; }
          snprintf(line, sizeof line, "module %03lX: %d code(s) (status mask %02X)\r\n", (unsigned long)cur.req, n, mask); say(line);
          for (int i = 0; i < n; i++) {
            snprintf(line, sizeof line, "  %s-%02X status %02X%s%s%s\r\n", dt[i].code, dt[i].ftb, dt[i].status,
                     (dt[i].status & 0x08) ? " confirmed" : "", (dt[i].status & 0x04) ? " pending" : "", (dt[i].status & 0x80) ? " MIL" : ""); say(line);
          }
        } break;
        case 'k': {   // Cuk!: clear the selected module's codes (0x14); the ! keeps it deliberate
          if (b[1] != '!') { say("Cuk! clears the selected module's codes. Add the ! to confirm.\r\n"); break; }
          int r = uds_clear_dtcs(); snprintf(line, sizeof line, "clear: %s\r\n", r == 0 ? "acknowledged" : r == -4 ? uds_nrc_text(uds_last_nrc()) : r == -3 ? "no reply" : "CAN not ready"); say(line);
        } break;
        case 'x': {   // Cux <hex bytes>: raw request in, raw response out (the development console)
          uint8_t rq[7]; int n = 0; const char *s = arg;
          while (*s && n < 7) { char *e; unsigned v = (unsigned)strtoul(s, &e, 16); if (e == s) break; rq[n++] = (uint8_t)v; s = skipsp(e); }
          if (!n) { say("Cux <hex bytes> (up to 7)   e.g. Cux 22 F1 90\r\n"); break; }
          uint8_t rs[200]; int r = uds_xfer(rq, n, rs, sizeof rs, 1500);
          if (r == -4) snprintf(line, sizeof line, "raw: negative response %02X (%s)\r\n", uds_last_nrc(), uds_nrc_text(uds_last_nrc()));
          else if (r < 0) snprintf(line, sizeof line, "raw: %s\r\n", r == -3 ? "no reply" : "CAN not ready / bad request");
          else { int p = snprintf(line, sizeof line, "raw [%d]:", r); for (int i = 0; i < r && p < (int)sizeof line - 6; i++) p += snprintf(line + p, sizeof line - p, " %02X", rs[i]); snprintf(line + p, sizeof line - p, "\r\n"); }
          say(line);
        } break;
        case 'd': {   // Cud <from> [to]: which DIDs the module answers - the reverse-engineering scanner
          char *e; uint32_t from = strtoul(arg, &e, 16);
          if (e == arg) { say("Cud <from hex> [to hex]   e.g. Cud F180 F1FF\r\n"); break; }
          const char *t = skipsp(e); uint32_t to = *t ? strtoul(t, 0, 16) : from + 0xFF;
          if (to > 0xFFFF) to = 0xFFFF; if (to < from) to = from; if (to - from > 0x0FFF) to = from + 0x0FFF;
          uint16_t fnd[64]; int n = uds_scan_dids((uint16_t)from, (uint16_t)to, fnd, 64, 120);
          if (n < 0) { say("CAN not ready (Cn500)\r\n"); break; }
          snprintf(line, sizeof line, "%d DID(s) answered in %04lX..%04lX:", n, (unsigned long)from, (unsigned long)to); say(line);
          for (int i = 0; i < n; i++) { snprintf(line, sizeof line, " %04X", fnd[i]); say(line); }
          say("\r\n");
        } break;
        case 'p': {   // Cup[file]: load a DID profile from the card (names + decoders)
          const char *path = *arg ? arg : "/obd/dids_standard.csv"; int n = uds_profile_load(path);
          if (n < 0) snprintf(line, sizeof line, "profile: cannot open %s\r\n", path); else snprintf(line, sizeof line, "profile: %d DID(s) loaded from %s\r\n", n, path);
          say(line);
        } break;
        case 'a': {   // Cua: find every module, then read each one's codes - the full-system scan
          uds_ecu_t found[24]; int n = uds_scan(0x700, 0x7FF, found, 24);
          if (n < 0) { say("CAN not ready (Cn500)\r\n"); break; }
          snprintf(line, sizeof line, "%d module(s)\r\n", n); say(line);
          for (int i = 0; i < n; i++) {
            uds_select(found[i].req, found[i].resp); uds_dtc_t dt[32]; int cnt = uds_read_dtcs(0xFF, dt, 32);
            if (cnt < 0) snprintf(line, sizeof line, "  %03lX: %s\r\n", (unsigned long)found[i].req, cnt == -4 ? uds_nrc_text(uds_last_nrc()) : "no reply to 0x19");
            else snprintf(line, sizeof line, "  %03lX: %d code(s)\r\n", (unsigned long)found[i].req, cnt);
            say(line);
            for (int j = 0; j < cnt; j++) { snprintf(line, sizeof line, "      %s-%02X status %02X\r\n", dt[j].code, dt[j].ftb, dt[j].status); say(line); }
          }
          uds_select(cur.req, cur.resp);
        } break;
        default:
          say("Cu: s scan [from to]   e <req> [resp] select   t tester-present   n<sess> session   r<DID> read   c [mask] codes   k! clear   x <hex..> raw   d <from> [to] DID scan   p[file] profile   a all-module codes\r\n");
      }
    } else if (*a == 'k') {   // Ck...: KWP2000 to the selected module (2008-era Chrysler, which predates UDS). Read-only.
      const char *b = a + 1; char sub = *b ? *b : '?'; const char *arg = skipsp(b + 1);
      uint8_t rs[200];
      switch (sub) {
        case 'i': {   // Cki: identify the selected module - part number (1A 87) and VIN (1A 90)
          char part[40], vin[24]; kwp_identify(part, sizeof part, vin, sizeof vin);
          snprintf(line, sizeof line, "part=%s VIN=%s\r\n", part[0] ? part : "(no reply)", vin[0] ? vin : "-"); say(line);
        } break;
        case 'e': {   // Cke<id>: ReadEcuIdentification 1A <id> - ascii then hex (ids 80 full, 87 part#, 90 VIN, 96 sw)
          uint8_t id = (uint8_t)strtoul(arg, 0, 16); int r = kwp_read_ecu_id(id, rs, sizeof rs);
          if (r < 0) { snprintf(line, sizeof line, "1A %02X: %s\r\n", id, r == -4 ? uds_nrc_text(uds_last_nrc()) : r == -3 ? "no reply" : "CAN not ready"); say(line); }
          else { char txt[90]; kwp_ascii(rs + 2, r - 2, txt, sizeof txt); snprintf(line, sizeof line, "1A %02X [%d] \"%s\"\r\n", id, r, txt); say(line); kwp_hexdump(rs, r, say); }
        } break;
        case 'r': {   // Ckr<lid>: ReadDataByLocalIdentifier 21 <lid> - enhanced live data block, raw bytes (chunked so full blocks print)
          uint8_t lid = (uint8_t)strtoul(arg, 0, 16); int r = kwp_read_local(lid, rs, sizeof rs);
          if (r < 0) { snprintf(line, sizeof line, "21 %02X: %s\r\n", lid, r == -4 ? uds_nrc_text(uds_last_nrc()) : r == -3 ? "no reply" : "CAN not ready"); say(line); }
          else { snprintf(line, sizeof line, "21 %02X [%d]:\r\n", lid, r); say(line); kwp_hexdump(rs, r, say); }
        } break;
        case 's': {   // Cks<sub>: StartDiagnosticSession 10 <sub> (Chrysler 85 default-diag, 92 extended)
          uint8_t s = (uint8_t)strtoul(arg, 0, 16); int r = kwp_session(s);
          snprintf(line, sizeof line, "session %02X: %s\r\n", s, r == 0 ? "ok" : r == -4 ? uds_nrc_text(uds_last_nrc()) : r == -3 ? "no reply" : "CAN not ready"); say(line);
        } break;
        case 'g': {   // Ckg<name>: log the OBD poll set + the PCM 21 1E enhanced block to the card each row (Ckg0 stops) - for offline decode
          if (arg[0] == '0' && !arg[1]) { obd_log_stop(); say("kwp+obd log stopped\r\n"); }
          else { obd_log_kwp(1); obd_live_set(1); int r = obd_log_start(*arg ? arg : "kwp");
            snprintf(line, sizeof line, "kwp+obd log: %s%s\r\n", r == 0 ? obd_log_name() : r == -1 ? "no card" : "cannot open",
                     (can_up() && !can_is_silent()) ? "" : " (CAN must be normal: Cn500)"); say(line); }
        } break;
        default:
          say("Ck (KWP2000, 2008 Chrysler): i identify   e<id> ECU-id (80/87/90/96)   r<lid> read local data (21)   s<sub> session (85/92)   g<name> log 21 1E+OBD to card (g0 stops)\r\n");
      }
    } else if (*a == 'p') {   // Cp<hex pid>: one Mode 01 PID, raw data bytes
      uint8_t pid = (uint8_t)strtoul(a + 1, 0, 16), d[8]; int n = obd_pid(pid, d, sizeof d);
      if (n < 0) snprintf(line, sizeof line, "PID %02X: %s\r\n", pid, n == -2 ? "CAN not ready (Cn500)" : n == -3 ? "send failed" : "no reply");
      else { int p = snprintf(line, sizeof line, "PID %02X:", pid); for (int i = 0; i < n; i++) p += snprintf(line + p, sizeof line - p, " %02X", d[i]); snprintf(line + p, sizeof line - p, "\r\n"); }
      say(line);
    } else if (*a == 'c') {   // Cc!: clear the car's stored codes (Mode 04); the ! keeps it from ever being sent by accident
      if (a[1] != '!') say("Cc! clears the car's stored trouble codes and freeze frames. Add the ! to confirm.\r\n");
      else { int r = obd_clear_codes(); snprintf(line, sizeof line, "%s\r\n", r < 0 ? "CAN not ready (Cn500)" : obd_message()); say(line); if (ui_page() == PAGE_CAN) ui_can_refresh(); }
    } else if (*a == 'e') {   // Ce1 / Ce0: 29-bit (extended) OBD addressing for the cars that use it
      obd_set_ext(a[1] == '1'); snprintf(line, sizeof line, "OBD addressing: %s\r\n", obd_ext() ? "29-bit (0x18DB33F1)" : "11-bit (0x7DF)"); say(line);
    } else if (*a == 'd') {   // Cd stored / Cd7 pending / Cda permanent trouble codes (needs normal mode)
      int r = obd_scan_mode(a[1] == '7' ? 0x07 : (a[1] == 'a' || a[1] == 'A') ? 0x0A : 0x03);
      snprintf(line, sizeof line, "%s\r\n", obd_message()); say(line);
      for (int i = 0; i < obd_count(); i++) { const char *c, *d; obd_get(i, &c, &d); snprintf(line, sizeof line, "  %-6s %s\r\n", c, d); say(line); }
      if (ui_page() == PAGE_CAN) ui_can_refresh();
      (void)r;
    } else {
      int normal = *a == 'n'; if (normal) a++;
      uint32_t k = strtoul(a, 0, 10);
      if (k == 0) { can_stop(); settings.can_kbps = 0; say("CAN off\r\n"); }
      else { int r = can_init(k, normal); if (r == 0) { settings.can_kbps = (uint16_t)k; settings.can_normal = (uint8_t)normal; } snprintf(line, sizeof line, "CAN %lu kbps %s: %s\r\n", (unsigned long)k, normal ? "NORMAL (drives the bus)" : "listen-only", r == 0 ? "up" : r == -1 ? "unsupported bitrate (use 1000/500/250/125/100/50/20/10)" : "init failed"); say(line); }
    }
  } break;
  case 'D': {   // remote canvas drawing
    if (ui_page() != PAGE_CANVAS) ui_set_page(PAGE_CANVAS);
    const char *s = skipsp(a + 1);
    switch (*a) {
      case 'c': gfx_clear(hexcol(&s)); break;
      case 'r': { int x = nextc(&s), y = nextc(&s), w = nextc(&s), h = nextc(&s); s = skipsp(s); gfx_fill(x, y, w, h, hexcol(&s)); } break;
      case 'o': { int x = nextc(&s), y = nextc(&s), w = nextc(&s), h = nextc(&s); s = skipsp(s); gfx_rect(x, y, w, h, hexcol(&s)); } break;
      case 'l': { int x0 = nextc(&s), y0 = nextc(&s), x1 = nextc(&s), y1 = nextc(&s); s = skipsp(s); gfx_line(x0, y0, x1, y1, hexcol(&s)); } break;
      case 't': { int x = nextc(&s), y = nextc(&s), sc = nextsc(&s); s = skipsp(s); uint32_t col = hexcol(&s); s = skipsp(s); gfx_text(x, y, sc, col, GFX_TRANSPARENT, s); } break;
      case 'T': { int x = nextc(&s), y = nextc(&s), sc = nextsc(&s); s = skipsp(s); uint32_t col = hexcol(&s); s = skipsp(s); uint32_t bgc = hexcol(&s); s = skipsp(s); gfx_text(x, y, sc, col, bgc, s); } break;
      case 'b': { int x = nextc(&s), y = nextc(&s), w = nextc(&s), h = nextc(&s), pct = nextint(&s); s = skipsp(s); gfx_bar(x, y, w, h, pct, hexcol(&s), C_PANEL); } break;
      default: say("draw: Dc Dr Do Dl Dt DT Db\r\n"); break;
    }
  } break;
  case 'M':
    if (*a == 'b') { settings.usb_msc = a[1] != '0'; snprintf(line, sizeof line, "boot USB mode: %s (x to save)\r\n", settings.usb_msc ? "mass storage" : "serial"); say(line); }
    else if (*a == 'c') { say("USB -> serial console (re-enumerating)\r\n"); usb_set_mode(USB_MODE_CDC); }
    else { say("USB -> mass storage: the SD card appears as a drive on the host; send Mc (over J1) to return\r\n"); usb_set_mode(USB_MODE_MSC); ui_toast("USB: SD card exposed as a drive"); }
    break;
  case 'I': if (ui_page() != PAGE_CANVAS) ui_set_page(PAGE_CANVAS); image_pending = (uint32_t)LCD_W * LCD_H * 3; xfer_last_rx = HAL_GetTick(); say("image: send 1152000 raw B,G,R bytes\r\n"); break;
  case 'T': if (ui_page() != PAGE_CANVAS) ui_set_page(PAGE_CANVAS);
    switch (*a) { case '1': fb_checker(); break; case '2': fb_lines(); break; case '3': fb_ramps(); break; case '4': fb_gradient(); break; default: fb_bars(); break; }
    snprintf(line, sizeof line, "pattern %c drawn\r\n", *a); say(line); break;
  case 'c': if (*a == '0') { can_stop(); say("CAN off\r\n"); } else { if (ui_page() != PAGE_CANVAS) ui_set_page(PAGE_CANVAS); fb_bars(); say("bars\r\n"); } break;
  // B7/B8 = 2/4 Mbaud: exact from the 100 MHz APB2, and from the ESP32's 80 MHz on the link board
  case 'B': { uint32_t b = *a == '8' ? 4000000 : *a == '7' ? 2000000 : *a == '9' ? 921600 : *a == '4' ? 460800 : *a == '2' ? 230400 : 115200; snprintf(line, sizeof line, "baud -> %lu (switching now)\r\n", (unsigned long)b); say(line); pending_baud = b; } break;
  case 'e': ui_set_page(PAGE_TERM); explore_run(report); break;
  case 'i': ui_set_page(PAGE_TERM); swi2c_scan_all(report); break;
  case 'r': ui_set_page(PAGE_TERM); swi2c_reset_hunt(report); break;
  case 't': ui_set_page(PAGE_TERM); touch_probe(report); break;
  case 'u': { char m[96]; touch_init(m, sizeof m); snprintf(line, sizeof line, "%s\r\n", m); report(line); } break;
  case 'X': if (a[0] && a[1]) { int bus = a[0] == '6' ? 6 : 4; int cs = cand_index(a[1]);
      for (int k = 0; k < 40 && cs >= 0; k++) { uint16_t x, y, z; if (spi_touch_read(bus, (unsigned)cs, &x, &y, &z) == 0) { snprintf(line, sizeof line, "SPI%d cs=%s X=%u Y=%u Z1=%u\r\n", bus, cands[cs].name, x, y, z); say(line); } HAL_Delay(100); } } break;
  case 'z': { int j = cand_index(*a); if (j >= 0) { snprintf(line, sizeof line, "tone on %s\r\n", cands[j].name); say(line); buzz_pin((unsigned)j, 400); } } break;
  case 's': { uint32_t mw, mr; uint32_t bad = sdram_test(&mw, &mr); usb_cdc_request_reset(); snprintf(line, sizeof line, "SDRAM test: %lu bad, w %lu ms, r %lu ms\r\n", (unsigned long)bad, (unsigned long)mw, (unsigned long)mr); say(line); ui_set_page(ui_page()); } break;
  case 'h': case 'l': { int j = cand_index(*a); if (j >= 0 && j < (int)NCANDS) { out_mode((unsigned)j); HAL_GPIO_WritePin(cands[j].port, cands[j].pin, c == 'h' ? GPIO_PIN_SET : GPIO_PIN_RESET); snprintf(line, sizeof line, "%s held %s\r\n", cands[j].name, c == 'h' ? "HIGH" : "LOW"); say(line); } } break;
  case 'P': {   // P<file>: play an MJPEG AVI from the card
    char e[96]; if (ui_page() != PAGE_VIDEO) ui_set_page(PAGE_VIDEO);
    int r = video_play(*a ? a : "/videos/clip.avi", e, sizeof e); snprintf(line, sizeof line, "video: %s\r\n", e); say(line);
    if (r) ui_set_page(PAGE_VIDEO);
  } break;
  case 'p': video_stop(); snprintf(line, sizeof line, "video: %s\r\n", video_status()); say(line); if (ui_page() == PAGE_VIDEO) ui_set_page(PAGE_VIDEO); break;
  case 'j': ui_set_page(PAGE_DASH); say("video: left\r\n"); break;
  case 'J': {   // J<len>: a JPEG frame follows; acknowledged with '.' (or '!' + reason) on the same link
    uint32_t len = strtoul(a, 0, 10);
    if (!len || len > FRAME_MAX) { reply_src("!bad length\n"); break; }
    video_stop();                                   // the AVI player shares this buffer
    if (ui_page() != PAGE_VIDEO) ui_set_page(PAGE_VIDEO);
    frame_len = frame_pending = len; frame_fill = 0; xfer_last_rx = HAL_GetTick();
  } break;
  case 'w': {   // w<len> <crc32 hex>: firmware image follows; verified, then programmed from RAM and the board resets
    const char *s = a; uint32_t len = strtoul(s, (char **)&s, 10); s = skipsp(s); uint32_t crc = strtoul(s, 0, 16);
    if (!len || len > IAP_MAX_LEN) { say("fw: w<len> <crc32hex>\r\n"); break; }
    fw_len = fw_pending = len; fw_fill = 0; fw_crc = crc; xfer_last_rx = HAL_GetTick(); fw_drawn = 0; fw_msg_until = 0;
    video_stop();
    fw_screen("Updating the display", "receiving new firmware - keep the cable connected", C_TEXT, 0);
    snprintf(line, sizeof line, "fw: send %lu bytes\r\n", (unsigned long)len); say(line);
  } break;
  case 'v': { int idx = (*a >= '0' && *a <= '9') ? *a - '0' : (*a >= 'a' && *a <= 'f') ? 10 + *a - 'a' : -1; if (idx >= 0) { display_set_polarity((unsigned)idx); snprintf(line, sizeof line, "polarity %d\r\n", idx); say(line); } } break;
  case 'f': if (*a >= '0' && *a <= '9') { int mhz = display_set_pixclk(12 + 4 * (unsigned)(*a - '0')); snprintf(line, sizeof line, "pixel clock -> %d MHz\r\n", mhz); say(line); } break;
  case 'W': if (*a == 'p') {   // Wp: panel power timeline. Lines as inputs with pull-ups; sample SCL/SDA/INT with the panel off, then after power-on
      HAL_NVIC_DisableIRQ(EXTI2_IRQn); __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE();
      GPIO_InitTypeDef g = {0}; g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_INPUT; g.Pull = GPIO_PULLUP; HAL_GPIO_Init(GPIOB, &g);
      g.Pin = GPIO_PIN_2; HAL_GPIO_Init(GPIOC, &g);
      #define LV() HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8), HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9), HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_2)
      out_mode(8); HAL_GPIO_WritePin(GPIOD, GPIO_PIN_2, GPIO_PIN_RESET); HAL_Delay(1500);
      snprintf(line, sizeof line, "panel OFF 1.5 s: SCL=%d SDA=%d INT=%d\r\n", LV()); say(line);
      HAL_GPIO_WritePin(GPIOD, GPIO_PIN_2, GPIO_PIN_SET);
      static const uint32_t at[] = { 1, 5, 20, 50, 100, 200, 400, 800, 1500, 3000 }; uint32_t t0 = HAL_GetTick();
      for (unsigned k = 0; k < sizeof at / sizeof at[0]; k++) { while (HAL_GetTick() - t0 < at[k]) {} snprintf(line, sizeof line, "  +%4lu ms: SCL=%d SDA=%d INT=%d\r\n", (unsigned long)at[k], LV()); say(line); }
      #undef LV
      { void swi2c_scan_touch(void (*)(const char *), int); swi2c_scan_touch(report, 20); }
      break;
    } else if (*a == 's') {   // Ws<div>: slow bit-banged scan of PB8/PB9 (div 1 = 100 kHz, 20 = 5 kHz, 100 = 1 kHz)
      void swi2c_scan_touch(void (*)(const char *), int); int d = atoi(a + 1); if (d < 1) d = 20;
      HAL_NVIC_DisableIRQ(EXTI2_IRQn); swi2c_scan_touch(report, d);
      snprintf(line, sizeof line, "INT(PC2)=%d\r\n", HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_2)); say(line);
      break;
    } else if (*a == 'b') {   // Wb: I2C bus recovery. Levels with our pull-ups, 16 clocks + STOP to free a stuck slave, levels again, then a scan
      char m[200]; int i2c1_scan(char *, size_t);
      HAL_NVIC_DisableIRQ(EXTI2_IRQn);
      __HAL_RCC_GPIOB_CLK_ENABLE();
      GPIO_InitTypeDef g = {0}; g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_INPUT; g.Pull = GPIO_PULLUP; HAL_GPIO_Init(GPIOB, &g);
      HAL_Delay(2);
      int scl0 = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8), sda0 = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9);
      g.Pin = GPIO_PIN_8; g.Mode = GPIO_MODE_OUTPUT_OD; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_LOW; HAL_GPIO_Init(GPIOB, &g);
      HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
      for (int k = 0; k < 16; k++) { HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_RESET); HAL_Delay(1); HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET); HAL_Delay(1); }
      g.Pin = GPIO_PIN_9; HAL_GPIO_Init(GPIOB, &g);                                   // STOP: SDA low -> high while SCL high
      HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET); HAL_Delay(1); HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET); HAL_Delay(1);
      g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_INPUT; HAL_GPIO_Init(GPIOB, &g); HAL_Delay(2);
      int scl1 = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8), sda1 = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9);
      int found = i2c1_scan(m, sizeof m);
      snprintf(line, sizeof line, "bus: before SCL=%d SDA=%d, after 16 clocks + STOP SCL=%d SDA=%d, scan: %d device(s)%s\r\n", scl0, sda0, scl1, sda1, found, found > 0 ? m : "");
      report(line);
      touch_init(m, sizeof m); snprintf(line, sizeof line, "%s\r\n", m); say(line);
      break;
    } else if (*a == 'x') {   // Wx: release the touch bus so an external probe (Nano on J4 pins 2/3/6) can own it; Wx1 = take it back
      if (a[1] == '1') { char m[96]; touch_init(m, sizeof m); snprintf(line, sizeof line, "touch bus re-taken: %s\r\n", m); say(line); break; }
      HAL_NVIC_DisableIRQ(EXTI2_IRQn);
      GPIO_InitTypeDef g = {0}; g.Pin = GPIO_PIN_8 | GPIO_PIN_9; g.Mode = GPIO_MODE_INPUT; g.Pull = GPIO_NOPULL; HAL_GPIO_Init(GPIOB, &g);
      g.Pin = GPIO_PIN_2; HAL_GPIO_Init(GPIOC, &g);
      say("touch bus released: PB8/PB9/PC2 are high-impedance inputs, panel power (PD2) stays on. Probe J4 pins 2 (SCL) 3 (SDA) 6 (GND) externally.\r\n");
      break;
    } else if (*a == 'r') {   // Wr: reset window. Panel power-cycled, then the bus is watched for 40 s while the user grounds J4 pin 4 (RESET) by hand
      int touch_identify(char *, size_t); char m[200];
      out_mode(8); HAL_GPIO_WritePin(GPIOD, GPIO_PIN_2, GPIO_PIN_RESET); HAL_Delay(500); HAL_GPIO_WritePin(GPIOD, GPIO_PIN_2, GPIO_PIN_SET); HAL_Delay(300);
      touch_init(m, sizeof m); snprintf(line, sizeof line, "reset window open for 40 s: ground J4 pin 4 for about a second, then release. before: %s\r\n", m); say(line);
      uint32_t t0 = HAL_GetTick(); int found = 0;
      while (HAL_GetTick() - t0 < 40000) {
        { int r = touch_identify(m, sizeof m);
          if (r > 0) { snprintf(line, sizeof line, "  at %lu ms: %s\r\n", (unsigned long)(HAL_GetTick() - t0), m); say(line); if (r == 1) { found = 1; break; } } }
        if (((HAL_GetTick() - t0) % 5000) < 260) { snprintf(line, sizeof line, "  %lu s: INT(PC2)=%d, still no answer\r\n", (unsigned long)((HAL_GetTick() - t0) / 1000), HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_2)); say(line); }
        HAL_Delay(250);
      }
      if (!found) say("reset window closed: no answer at 0x55 at any point\r\n");
      break;
    } else if (*a == 't') {   // Wt<0|1>: touch power-on with INT (PC2) held low (0) or high (1) through the power-up, then an I2C scan
      int high = a[1] == '1'; char list[96]; int i2c1_scan(char *, size_t);
      __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_GPIOD_CLK_ENABLE();
      HAL_NVIC_DisableIRQ(EXTI2_IRQn);
      GPIO_InitTypeDef g = {0}; g.Pin = GPIO_PIN_2; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW; HAL_GPIO_Init(GPIOC, &g);
      HAL_GPIO_WritePin(GPIOC, GPIO_PIN_2, high ? GPIO_PIN_SET : GPIO_PIN_RESET);
      out_mode(8); HAL_GPIO_WritePin(GPIOD, GPIO_PIN_2, GPIO_PIN_RESET); HAL_Delay(500);      // panel power off
      HAL_GPIO_WritePin(GPIOD, GPIO_PIN_2, GPIO_PIN_SET); HAL_Delay(60);                       // power on, INT level sampled by the chip
      g.Mode = GPIO_MODE_INPUT; g.Pull = GPIO_PULLUP; HAL_GPIO_Init(GPIOC, &g);                // release INT
      HAL_Delay(300);
      int found = i2c1_scan(list, sizeof list);
      snprintf(line, sizeof line, "touch power-on with INT %s: %d device(s)%s\r\n", high ? "HIGH" : "LOW", found, found > 0 ? list : "");
      report(line);
      break;
    } else if (*a == 'c') {   // Wc<idx>[secs]: slow wiggle of an output candidate, 1 s high / 1 s low, ends high (meter on J4 pin 4/5)
      int j = cand_index(a[1]); int secs = a[2] ? atoi(a + 2) : 40; if (secs < 4) secs = 4; if (secs > 300) secs = 300;
      if (j < 0 || j >= (int)NCANDS) { say("Wc<idx>: idx 0-9,a-d from the candidate list\r\n"); break; }
      if (!strcmp(cands[j].name, "PA4") || !strcmp(cands[j].name, "PC6")) { say("refused: that pin resets or powers off the board\r\n"); break; }
      out_mode((unsigned)j);
      snprintf(line, sizeof line, "wiggling %s: 1 s high / 1 s low for %d s, ends high\r\n", cands[j].name, secs); say(line);
      for (int q = 0; q < secs; q++) { HAL_GPIO_WritePin(cands[j].port, cands[j].pin, (q & 1) ? GPIO_PIN_RESET : GPIO_PIN_SET); HAL_Delay(1000); }
      HAL_GPIO_WritePin(cands[j].port, cands[j].pin, GPIO_PIN_SET); say("done, pin left high\r\n");
      break;
    } else {   // W<pin>: square-wave a probe pin at 2 Hz for 16 s so a meter on J4 shows which line follows
    static const struct { GPIO_TypeDef *port; uint16_t pin; const char *nm; } probe[] = {
      {GPIOB, GPIO_PIN_6, "PB6"}, {GPIOB, GPIO_PIN_7, "PB7"}, {GPIOB, GPIO_PIN_8, "PB8"}, {GPIOB, GPIO_PIN_9, "PB9"},
      {GPIOH, GPIO_PIN_4, "PH4"}, {GPIOH, GPIO_PIN_5, "PH5"}, {GPIOB, GPIO_PIN_10, "PB10"}, {GPIOB, GPIO_PIN_11, "PB11"},
      {GPIOC, GPIO_PIN_2, "PC2"}, {GPIOC, GPIO_PIN_0, "PC0"}, {GPIOC, GPIO_PIN_1, "PC1"}, {GPIOC, GPIO_PIN_3, "PC3"}, {GPIOD, GPIO_PIN_4, "PD4"} };
    int pi = -1; for (unsigned k = 0; k < sizeof probe / sizeof probe[0]; k++) if (!strcmp(a, probe[k].nm)) { pi = (int)k; break; }
    if (pi >= 0) {
      __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_GPIOD_CLK_ENABLE(); __HAL_RCC_GPIOH_CLK_ENABLE();
      if (probe[pi].port == GPIOC && probe[pi].pin == GPIO_PIN_2) HAL_NVIC_DisableIRQ(EXTI2_IRQn);   // the touch INT line: no interrupts while we drive it
      GPIO_InitTypeDef g = {0}; g.Pin = probe[pi].pin; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW; HAL_GPIO_Init(probe[pi].port, &g);
      snprintf(line, sizeof line, "wiggling %s: 1 s high / 1 s low for 30 s - watch J4 on the meter\r\n", probe[pi].nm); say(line);
      for (int q = 0; q < 30; q++) { HAL_GPIO_WritePin(probe[pi].port, probe[pi].pin, q & 1 ? GPIO_PIN_RESET : GPIO_PIN_SET); HAL_Delay(1000); }
      g.Mode = GPIO_MODE_INPUT; g.Pull = GPIO_PULLUP; HAL_GPIO_Init(probe[pi].port, &g);   // back to a pulled-up input
      say("done, pin released (input, pull-up)\r\n");
    } else say("W<PB6|PB7|PB8|PB9|PH4|PH5|PB10|PB11|PC2|PC0|PC1|PC3|PD4> or Wc<idx>\r\n");
  } break;
  case 'y': if (*a == 'f') { video_set_fast(a[1] != '0'); snprintf(line, sizeof line, "video 4:2:0 converter: %s\r\n", a[1] != '0' ? "fast" : "jpeg_utils"); }
            else if (*a == 'D') { video_set_dma(a[1] != '0'); snprintf(line, sizeof line, "video decode: %s\r\n", a[1] != '0' ? "DMA" : "polled"); }
            else { video_set_dma2d(*a != '0'); snprintf(line, sizeof line, "video colour conversion: %s\r\n", *a != '0' ? "DMA2D attempt" : "CPU"); }
            say(line); break;
  default: snprintf(line, sizeof line, "apc '%s' ignored (? for help)\r\n", cmd); say(line); break;
  }
}

int main(void) {
  SCB->VTOR = FLASH_BASE;
  __DSB(); __ISB();
  HAL_Init();
  clock_init();
  SystemCoreClockUpdate();
  HAL_InitTick(0);   // highest priority: HAL timeouts must keep counting inside the USB (MSC block I/O) and CAN interrupts
  uart_init();
  mark('A');         // boot progress letters straight to USART1 (J1): A uart, B caches, C tick, D sdram, E panel, F display, G usb, H ui
  cache_init();
  mark('B');
  __HAL_RCC_GPIOD_CLK_ENABLE(); __HAL_RCC_GPIOE_CLK_ENABLE();

  char line[160];
  HAL_Delay(300);
  snprintf(line, sizeof line, "\r\n== DiaGauge FX cyberdeck fw %s == clock %s, SYSCLK %lu Hz\r\n", FW_NAME, clk_note, (unsigned long)HAL_RCC_GetSysClockFreq());
  say(line);
  mark('C');
  int sd = sdram_init();
  mark('D');
  uint32_t mw = 0, mr = 0, bad = 0;
  if (sd == 0) bad = sdram_test(&mw, &mr);
  snprintf(line, sizeof line, "SDRAM %s: %lu bad words\r\n", sd == 0 ? "ok" : "FAILED", (unsigned long)bad); say(line);

  // panel power and the stock firmware's resting output levels (PA4 rail enable, LED, PC8 low)
  power_enable(1);
  HAL_Delay(100);
  for (unsigned i = 0; i < NCANDS; i++) {
    if (!strcmp(cands[i].name, "PA4") || cands[i].pin == LED_GREEN_PIN || !strcmp(cands[i].name, "PC8")) continue;
    out_mode(i); HAL_GPIO_WritePin(cands[i].port, cands[i].pin, GPIO_PIN_SET);
  }
  HAL_Delay(50);
  mark('E');
  console_init();
  int di = display_init();
  mark('F');
  int bl = backlight_init();
  backlight_set(30);
  GPIO_InitTypeDef g = {0};
  g.Pin = LED_GREEN_PIN; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LED_GREEN_GPIO, &g); HAL_GPIO_WritePin(LED_GREEN_GPIO, LED_GREEN_PIN, GPIO_PIN_RESET);   // active-low: LOW = green on (stock rests it low too)
  gfx_init();

  // storage + settings (hold MAIN at boot to ignore saved settings)
  input_init();
  int qs = qspi_init();
  int cfg = settings_load();
  int safe_boot = input_down(BTN_MAIN);
  if (safe_boot) { settings_defaults(); cfg = 2; }
  snprintf(line, sizeof line, "QSPI %s, settings %s\r\n", qs == 0 ? "ok" : "MISSING", cfg == 0 ? "loaded" : cfg == 2 ? "defaults (MAIN held)" : "defaults");
  say(line);
  int sdm = sd_mount();
  snprintf(line, sizeof line, "microSD: %s\r\n", sd_status_text()); say(line);
  vitals_init();
  video_init();
  { datetime_t t; if (rtc_get(&t) == 0) { rtc_format(&t, line, sizeof line, 1, 1); say("RTC "); say(line); say(rtc_valid() ? "\r\n" : " (not set)\r\n"); } }
  if (settings.can_kbps) { int r = can_init(settings.can_kbps, settings.can_normal); snprintf(line, sizeof line, "CAN1 %u kbps %s: %s\r\n", settings.can_kbps, settings.can_normal ? "normal" : "listen-only", r == 0 ? "up" : "failed"); say(line); }
  { char m[96]; touch_init(m, sizeof m); snprintf(line, sizeof line, "%s\r\n", m); say(line); }
  MX_USB_DEVICE_Init();   mark('G');   // needs the 48 MHz clock from display_init's PLLSAI
  snprintf(line, sizeof line, "display %d, backlight %d, USB %s, console on USART1 + USART3 + native USB\r\n", di, bl, usb_status_text()); say(line);
  console_set_apc_handler(apc_handler);

  console_puts("\x1b[1;92mDiaGauge FX\x1b[0m  cyberdeck  \x1b[90m|\x1b[0m  STM32F769 @ 200 MHz  \x1b[90m|\x1b[0m  800x480 RGB888  \x1b[90m|\x1b[0m  fw " FW_NAME "\r\n");
  snprintf(line, sizeof line, "\x1b[90mSDRAM 32 MB %s (%lu bad, w %lu ms, r %lu ms)   QSPI %s   microSD %s\x1b[0m\r\n",
           sd == 0 ? "ok" : "FAILED", (unsigned long)bad, (unsigned long)mw, (unsigned long)mr, qs == 0 ? "ok" : "none", sdm == 0 ? "mounted" : "none");
  console_puts(line);
  console_puts("\x1b[90mserial J1 115200 8N1 or USB CDC -> this screen. VT100 subset: CR LF BS TAB FF, ESC[H J K m A-D s u, ESC c\x1b[0m\r\n");
  console_puts("\x1b[90mhost commands: ESC _ <cmd> ESC \\   (? lists them)   MAIN button: next page, hold: page action\x1b[0m\r\n\r\n");
  ui_init();
  mark('H');
  ui_apply_backlight();
  if (settings.explore_at_boot) { ui_set_page(PAGE_TERM); explore_run(report); }
  console_puts("\x1b[36m>\x1b[0m ");

  volatile uint8_t *fb = (volatile uint8_t *)SDRAM_BASE;
  uint32_t img_off = 0, last_sdpoll = 0;
  btn_event_t ev;
  while (1) {
    ui_tick();
    obd_tick();
    uds_tick();
    video_tick();
    ltdc_poll_underrun();
    { static uint32_t last_clean = 0; if (cache_wb && HAL_GetTick() - last_clean >= 8) { last_clean = HAL_GetTick(); SCB_CleanDCache(); } }   // write-back: push UI drawing out to the LTDC
    while (input_poll(&ev)) ui_button(&ev);
    if (HAL_GetTick() - last_sdpoll > 500) { last_sdpoll = HAL_GetTick(); if (usb_mode() != USB_MODE_MSC && !upload_open) sd_poll(); }
    { static uint32_t last_t = 0; if (touch_present() && (touch_irq_take() || HAL_GetTick() - last_t > 20)) { last_t = HAL_GetTick(); uint16_t tx, ty; int r = touch_read(&tx, &ty); if (r == 1) { ui_activity(); touch_cursor_update(tx, ty); snprintf(line, sizeof line, "touch %u,%u\r\n", tx, ty); say(line); } } }
    if (usb_cdc_take_reset() && xfer_src == 2) {   // the USB host went away and came back: nothing it half-sent belongs to the new
                                                   // link (a transfer arriving on J1 - the WiFi link board - carries on)
      if (frame_pending || fw_pending || image_pending || upload_pending) say("link reset: dropped a half-received transfer\r\n");
      frame_pending = 0; image_pending = 0; img_off = 0;
      if (fw_pending) { fw_pending = 0; fw_screen("Update cancelled", "the USB link dropped part-way - nothing was changed", C_WARN, -1); fw_msg_until = HAL_GetTick() + 5000; }
      if (upload_pending) upload_finish("aborted: USB link dropped");
      console_reset_parser();
    }
    {   // Tell the WiFi link board on J1 whether a program on the USB host has the port open: ESC _ @usb1 ESC \ (or @usb0),
        // on every change and every 3 s. It turns its WiFi off while this is 1. J1 only - USB hosts never see it.
      static uint32_t last_beat = 0; static int last_host = -1;
      int host = usb_cdc_host_open();
      if (host != last_host || HAL_GetTick() - last_beat >= 3000) {
        last_host = host; last_beat = HAL_GetTick();
        HAL_UART_Transmit(&huart1, (const uint8_t *)(host ? "\x1b_@usb1\x1b\\" : "\x1b_@usb0\x1b\\"), 9, 20);
      }
    }
    if (pending_baud) {                     // let the ack drain, then switch
      HAL_Delay(20); uint32_t b = pending_baud; pending_baud = 0; uart1_apply(b);
      rx_head = rx_tail = 0;
    }
    if (image_pending) {
      uint8_t ch;
      if (getkey(&ch)) { fb[img_off++] = ch; xfer_last_rx = HAL_GetTick(); if (--image_pending == 0) { snprintf(line, sizeof line, "image complete: %lu bytes, dropped %lu\r\n", (unsigned long)img_off, (unsigned long)rx_dropped); say(line); img_off = 0; } }
      else if (HAL_GetTick() - xfer_last_rx > 5000) { snprintf(line, sizeof line, "image aborted after %lu bytes\r\n", (unsigned long)img_off); say(line); image_pending = 0; img_off = 0; }
      continue;
    }
    if (frame_pending) {   // JPEG frame bytes -> decode + flip -> one-byte ack
      uint8_t ch;
      uint32_t got = 0;
      if (rx_tail == rx_head) {                      // nothing on J1: drain the USB ring in bulk
        uint32_t nb = usb_cdc_read_block(FRAME_BUF + frame_fill, frame_pending); frame_fill += nb; frame_pending -= nb; got += nb;
      }
      while (frame_pending && getkey(&ch)) { FRAME_BUF[frame_fill++] = ch; frame_pending--; got++; }
      if (got) xfer_last_rx = HAL_GetTick();          // only fresh bytes restart the timeout (a cut stream must not hang here)
      if (frame_pending == 0) { char e[96]; if (video_show_jpeg(FRAME_BUF, frame_len, e, sizeof e) == 0) reply_src("."); else { reply_src("!"); reply_src(e); reply_src("\n"); } }
      else if (HAL_GetTick() - xfer_last_rx > 3000) { frame_pending = 0; reply_src("!frame timed out\n"); }
      continue;
    }
    if (fw_msg_until && (int32_t)(HAL_GetTick() - fw_msg_until) > 0) { fw_msg_until = 0; ui_set_page(PAGE_DASH); }
    if (fw_pending) {      // firmware image bytes -> verify -> program from RAM -> reset
      uint8_t ch;
      uint32_t got = 0;
      if (rx_tail == rx_head) {                      // nothing on J1: take the USB ring in bulk, as frames do (a byte at a time is slow)
        uint32_t nb = usb_cdc_read_block(IAP_BUF + fw_fill, fw_pending); fw_fill += nb; fw_pending -= nb; got += nb;
      }
      while (fw_pending && getkey(&ch)) { IAP_BUF[fw_fill++] = ch; fw_pending--; got++; }
      if (got) {
        xfer_last_rx = HAL_GetTick();
        if (HAL_GetTick() - fw_drawn >= 120) { fw_drawn = HAL_GetTick(); fw_progress(fw_fill, fw_len); }
      }
      if (fw_pending == 0) {
        fw_progress(fw_len, fw_len);
        char m[96]; int r = iap_check(IAP_BUF, fw_len, fw_crc, m, sizeof m);
        snprintf(line, sizeof line, "fw: %s%s\r\n", m, r == 0 ? " - programming, back in a few seconds" : " - REJECTED, nothing changed"); say(line);
        if (r == 0) {
          // From here the old firmware is erased. The screen keeps showing this while the flash is rewritten: the LTDC scans the
          // framebuffer on its own, and the programmer runs with interrupts off so nothing else touches it.
          fw_screen("Updating the display", "writing firmware - DO NOT UNPLUG - back in about 10 seconds", C_WARN, 100);
          HAL_Delay(300); iap_program(IAP_BUF, fw_len);
        }
        fw_screen("Update rejected", m, C_BAD, -1); fw_msg_until = HAL_GetTick() + 5000;
      }
      else if (HAL_GetTick() - xfer_last_rx > 5000) {
        fw_pending = 0; say("fw: transfer timed out, nothing changed\r\n");
        fw_screen("Update cancelled", "the transfer stopped part-way - nothing was changed", C_WARN, -1); fw_msg_until = HAL_GetTick() + 5000;
      }
      continue;
    }
    if (upload_pending) {
      uint8_t ch;
      if (getkey(&ch)) {
        UPBUF[upbuf_fill++] = ch; upload_done++; xfer_last_rx = HAL_GetTick();
        if (upbuf_fill == UPBUF_SIZE && upload_flush()) { upload_finish("aborted"); continue; }   // write failed: stop now, say why
        if (--upload_pending == 0) upload_finish("complete");
      } else if (HAL_GetTick() - xfer_last_rx > 5000) upload_finish("TIMED OUT");
      continue;
    }
    uint8_t ch;
    if (getkey(&ch)) { ui_activity(); console_putc(ch); }
  }
}
