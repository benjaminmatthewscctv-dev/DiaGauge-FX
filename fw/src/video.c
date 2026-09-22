// Video for the DiaGauge FX: the STM32F769 JPEG codec decodes baseline JPEG frames into MCU blocks, ST's jpeg_utils
// turns them into raster B,G,R, frames of exactly 800x480 land straight in the back framebuffer, smaller ones are
// composited centred with DMA2D. Each frame flips the LTDC to the other buffer at the next vertical blank.
#include "video.h"
#include "gfx.h"
#include "fatfs/ff.h"
#include "jpeg/jpeg_utils.h"
#include <string.h>
#include <stdio.h>

void display_set_fb(uint32_t addr);

#define FB0           SDRAM_BASE
#define FB1           (SDRAM_BASE + 0x200000u)
#define MCU_BUF       ((uint8_t *)(SDRAM_BASE + 20u * 1024u * 1024u))
#define MCU_BUF_SIZE  (3072u * 400u)              // a multiple of every MCU size (192/256/384 bytes), > 800x480 4:4:4
#define RASTER        ((uint8_t *)(SDRAM_BASE + 22u * 1024u * 1024u))
#define AVI_BUF       ((uint8_t *)(SDRAM_BASE + 16u * 1024u * 1024u))
#define AVI_BUF_SIZE  (2u * 1024u * 1024u)

static JPEG_HandleTypeDef hjpeg;
static int jpeg_up = 0;
static uint32_t front = FB0;
static JPEG_ConfTypeDef info;
static JPEG_YCbCrToRGB_Convert_Function convert;
static uint32_t mcu_index, mcu_total;
static uint8_t *raster_dst;
static volatile int info_ok, too_big, had_error;
static const uint8_t *in_base; static uint32_t in_total;
static uint32_t frames = 0, fps10 = 0, fps_t0 = 0, fps_n = 0;
static char status[120] = "idle";

static int use_dma2d = 0;   // the F769 DMA2D refused the YCbCr mode (falls back anyway); y1 re-enables the attempt
static uint32_t mcu_bytes = 0;
void video_set_dma2d(int on) { use_dma2d = on; }
void video_set_fast(int on);

// Strip pipeline (keeps the SDRAM free for the LTDC): the codec delivers one MCU row at a time into internal RAM,
// jpeg_utils converts it into a 16-line strip in internal RAM, DMA2D bursts the strip into the framebuffer.
#define ROW_BYTES 19200u                                   // one MCU row of an 800-wide 4:2:0 (50 x 384) or 4:4:4 (100 x 192) image
static uint8_t mcu_rows[2][ROW_BYTES] __attribute__((aligned(16)));   // DMA fills one while the CPU converts the other
#define mcu_row (mcu_rows[0])
static uint8_t strip[LCD_W * 16 * 3] __attribute__((aligned(4)));
static int strip_mode = 0, strip_lines = 16, strip_y = 0;

// ---- DMA mode: the codec's in/out FIFOs are served by DMA2 streams 3/4 (channel 9); the HAL runs from the JPEG/DMA IRQs
static DMA_HandleTypeDef hdma_in, hdma_out;
static int dma_mode = 1;                                    // yD0 falls back to polled decoding
static volatile uint8_t row_full[2]; static volatile uint32_t row_len[2];
static volatile int dma_cur = 0, dma_paused = 0, decode_done = 0;
static volatile int decoding_dma = 0;                      // the running decode's method (dma_mode can change between frames)
void video_set_dma(int on) { dma_mode = on; }
void DMA2_Stream3_IRQHandler(void) { HAL_DMA_IRQHandler(&hdma_in); }
void DMA2_Stream4_IRQHandler(void) { HAL_DMA_IRQHandler(&hdma_out); }
void JPEG_IRQHandler(void) { HAL_JPEG_IRQHandler(&hjpeg); }

// ---- HAL JPEG callbacks
void HAL_JPEG_MspInit(JPEG_HandleTypeDef *h) {
  __HAL_RCC_JPEG_CLK_ENABLE(); __HAL_RCC_DMA2_CLK_ENABLE();
  hdma_in.Instance = DMA2_Stream3; hdma_in.Init.Channel = DMA_CHANNEL_9; hdma_in.Init.Direction = DMA_MEMORY_TO_PERIPH;
  hdma_in.Init.PeriphInc = DMA_PINC_DISABLE; hdma_in.Init.MemInc = DMA_MINC_ENABLE; hdma_in.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
  hdma_in.Init.MemDataAlignment = DMA_MDATAALIGN_WORD; hdma_in.Init.Mode = DMA_NORMAL; hdma_in.Init.Priority = DMA_PRIORITY_HIGH;
  hdma_in.Init.FIFOMode = DMA_FIFOMODE_ENABLE; hdma_in.Init.FIFOThreshold = DMA_FIFO_THRESHOLD_FULL; hdma_in.Init.MemBurst = DMA_MBURST_INC4; hdma_in.Init.PeriphBurst = DMA_PBURST_INC4;
  HAL_DMA_DeInit(&hdma_in); HAL_DMA_Init(&hdma_in); __HAL_LINKDMA(h, hdmain, hdma_in);
  hdma_out.Instance = DMA2_Stream4; hdma_out.Init.Channel = DMA_CHANNEL_9; hdma_out.Init.Direction = DMA_PERIPH_TO_MEMORY;
  hdma_out.Init.PeriphInc = DMA_PINC_DISABLE; hdma_out.Init.MemInc = DMA_MINC_ENABLE; hdma_out.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
  hdma_out.Init.MemDataAlignment = DMA_MDATAALIGN_WORD; hdma_out.Init.Mode = DMA_NORMAL; hdma_out.Init.Priority = DMA_PRIORITY_VERY_HIGH;
  hdma_out.Init.FIFOMode = DMA_FIFOMODE_ENABLE; hdma_out.Init.FIFOThreshold = DMA_FIFO_THRESHOLD_FULL; hdma_out.Init.MemBurst = DMA_MBURST_INC4; hdma_out.Init.PeriphBurst = DMA_PBURST_INC4;
  HAL_DMA_DeInit(&hdma_out); HAL_DMA_Init(&hdma_out); __HAL_LINKDMA(h, hdmaout, hdma_out);
  HAL_NVIC_SetPriority(DMA2_Stream3_IRQn, 3, 0); HAL_NVIC_EnableIRQ(DMA2_Stream3_IRQn);
  HAL_NVIC_SetPriority(DMA2_Stream4_IRQn, 3, 0); HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
  HAL_NVIC_SetPriority(JPEG_IRQn, 4, 0); HAL_NVIC_EnableIRQ(JPEG_IRQn);
}
void HAL_JPEG_DecodeCpltCallback(JPEG_HandleTypeDef *h) { (void)h; decode_done = 1; }
void HAL_JPEG_InfoReadyCallback(JPEG_HandleTypeDef *h, JPEG_ConfTypeDef *i) {
  info = *i; info_ok = 1;
  if (i->ImageWidth > LCD_W || i->ImageHeight > LCD_H || i->ImageWidth == 0 || i->ImageHeight == 0) { too_big = 1; HAL_JPEG_Abort(h); return; }
  if (JPEG_GetDecodeColorConvertFunc(&info, &convert, &mcu_total) != HAL_OK) { had_error = 1; HAL_JPEG_Abort(h); return; }
  raster_dst = (i->ImageWidth == LCD_W && i->ImageHeight == LCD_H) ? (uint8_t *)(front == FB0 ? FB1 : FB0) : RASTER;
  mcu_index = 0; strip_y = 0;
  // strip mode needs full-width rows: 800 px wide and 4:2:0 (16-line MCUs) or 4:4:4 (8-line MCUs); 4:2:2 converts straight into SDRAM
  strip_mode = (i->ImageWidth == LCD_W) && (i->ChromaSubsampling == JPEG_420_SUBSAMPLING || i->ChromaSubsampling == JPEG_444_SUBSAMPLING) && !use_dma2d;
  strip_lines = i->ChromaSubsampling == JPEG_444_SUBSAMPLING ? 8 : 16;
}
void HAL_JPEG_GetDataCallback(JPEG_HandleTypeDef *h, uint32_t consumed) {
  uint32_t done = (uint32_t)(h->pJpegInBuffPtr - in_base) + consumed;   // whole file was handed over at once
  if (done < in_total) HAL_JPEG_ConfigInputBuffer(h, (uint8_t *)in_base + done, in_total - done);
  else HAL_JPEG_ConfigInputBuffer(h, (uint8_t *)in_base, 0);          // all given: otherwise the HAL restarts the input DMA over the whole frame
}

// Fast 4:2:0 converter for one MCU row of an 800-wide image: each chroma sample serves a 2x2 pixel block, the colour
// terms are computed once per sample, results are saturated with USAT and written as whole words (4 pixels = 3 words).
// Codec MCU layout: Y tiles 0..3 (top-left, top-right, bottom-left, bottom-right, 64 bytes each), then Cb (64), then Cr (64).
static inline uint32_t pk4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a | (b << 8) | (c << 16) | (d << 24); }
static void fast420_row(const uint8_t *row, uint8_t *dst, uint32_t mcus) {
  for (uint32_t m = 0; m < mcus; m++, row += 384) {
    const uint8_t *cb = row + 256, *cr = row + 320;
    for (int y = 0; y < 16; y += 2) {
      const uint8_t *yl = row + ((y >> 3) * 128) + ((y & 7) * 8);          // left tile, this line; right tile is +64
      const uint8_t *cbr = cb + (y >> 1) * 8, *crr = cr + (y >> 1) * 8;
      uint32_t *w0 = (uint32_t *)(dst + ((uint32_t)y * LCD_W + m * 16) * 3);
      uint32_t *w1 = (uint32_t *)((uint8_t *)w0 + LCD_W * 3);
      for (int x = 0; x < 16; x += 4) {
        const uint8_t *ya = yl + (x < 8 ? x : 64 + x - 8), *yb = ya + 8;
        int c = x >> 1;
        int cb0 = cbr[c] - 128, cr0 = crr[c] - 128, cb1 = cbr[c + 1] - 128, cr1 = crr[c + 1] - 128;
        int r0 = (91881 * cr0) >> 16, g0 = -((22554 * cb0 + 46802 * cr0) >> 16), b0 = (116130 * cb0) >> 16;
        int r1 = (91881 * cr1) >> 16, g1 = -((22554 * cb1 + 46802 * cr1) >> 16), b1 = (116130 * cb1) >> 16;
        #define PX(Y, rr, gg, bb, R, G, B) R = __USAT((int)(Y) + (rr), 8); G = __USAT((int)(Y) + (gg), 8); B = __USAT((int)(Y) + (bb), 8)
        uint32_t R, G, B, R2, G2, B2, R3, G3, B3, R4, G4, B4;
        PX(ya[0], r0, g0, b0, R, G, B); PX(ya[1], r0, g0, b0, R2, G2, B2); PX(ya[2], r1, g1, b1, R3, G3, B3); PX(ya[3], r1, g1, b1, R4, G4, B4);
        w0[0] = pk4(B, G, R, B2); w0[1] = pk4(G2, R2, B3, G3); w0[2] = pk4(R3, B4, G4, R4); w0 += 3;
        PX(yb[0], r0, g0, b0, R, G, B); PX(yb[1], r0, g0, b0, R2, G2, B2); PX(yb[2], r1, g1, b1, R3, G3, B3); PX(yb[3], r1, g1, b1, R4, G4, B4);
        w1[0] = pk4(B, G, R, B2); w1[1] = pk4(G2, R2, B3, G3); w1[2] = pk4(R3, B4, G4, R4); w1 += 3;
        #undef PX
      }
    }
  }
}
static int fast_path = 1;
void video_set_fast(int on) { fast_path = on; }

static uint32_t cyc_conv = 0, cyc_blit = 0;   // DWT cycle counts spent converting per frame

// Convert one delivered MCU row (from either decode mode) into the frame
static void process_row(uint8_t *p, uint32_t n) {
  uint32_t converted = 0;
  uint32_t c0 = DWT->CYCCNT;
  if (!(convert && raster_dst && !too_big)) return;
  {
    if (strip_mode && fast_path && info.ChromaSubsampling == JPEG_420_SUBSAMPLING) {
      uint32_t mcus = n / 384;
      fast420_row(p, strip, mcus);
      uint32_t c1 = DWT->CYCCNT; cyc_conv += c1 - c0;
      int lines = (int)(mcus / (LCD_W / 16)) * 16; if (lines > (int)(info.ImageHeight - strip_y)) lines = (int)(info.ImageHeight - strip_y);
      if (lines > 0) { gfx_set_target((uint32_t)raster_dst); gfx_set_nomaint(1); gfx_blit_bgr(0, strip_y, LCD_W, lines, strip, LCD_W); gfx_set_nomaint(0); gfx_set_target(FB0); }
      cyc_blit += DWT->CYCCNT - c1;
      strip_y += lines; mcu_index += mcus;
    } else if (strip_mode) {
      // jpeg_utils addresses the output as image_base + (line * width + x) * 3; offset the base so this row lands in the strip
      uint8_t *fake_base = strip - (uint32_t)strip_y * LCD_W * 3;
      uint32_t mcus = convert(p, fake_base, mcu_index, n, &converted);
      uint32_t mcus_per_row = info.ChromaSubsampling == JPEG_444_SUBSAMPLING ? LCD_W / 8 : LCD_W / 16;
      int lines = (int)(mcus / mcus_per_row) * strip_lines; if (lines > (int)(info.ImageHeight - strip_y)) lines = (int)(info.ImageHeight - strip_y);
      if (lines > 0) { gfx_set_target((uint32_t)raster_dst); gfx_blit_bgr(0, strip_y, LCD_W, lines, strip, LCD_W); gfx_set_target(FB0); }
      strip_y += lines; mcu_index += mcus;
    } else mcu_index += convert(p, raster_dst, mcu_index, n, &converted);
  }
}

// Output buffer full. Polling mode: convert right here. DMA mode (interrupt context): hand the codec the other buffer,
// or pause it when both are waiting for the main loop.
void HAL_JPEG_DataReadyCallback(JPEG_HandleTypeDef *h, uint8_t *p, uint32_t n) {
  if (use_dma2d && p == MCU_BUF) { mcu_bytes = n; HAL_JPEG_ConfigOutputBuffer(h, MCU_BUF, MCU_BUF_SIZE); return; }
  if (!decoding_dma) { process_row(p, n); HAL_JPEG_ConfigOutputBuffer(h, mcu_row, ROW_BYTES); return; }
  int k = (p == mcu_rows[0]) ? 0 : 1;
  row_len[k] = n; row_full[k] = 1;
  int next = k ^ 1;
  if (!row_full[next]) { dma_cur = next; HAL_JPEG_ConfigOutputBuffer(h, mcu_rows[next], ROW_BYTES); }
  else { dma_paused = 1; HAL_JPEG_Pause(h, JPEG_PAUSE_RESUME_OUTPUT); }
}

// Main-context part of the DMA decode: convert rows as they fill, resume the codec when a buffer frees up
static int dma_decode(const uint8_t *jpg, uint32_t len) {
  row_full[0] = row_full[1] = 0; dma_cur = 0; dma_paused = 0; decode_done = 0;
  int proc = 0;
  if (HAL_JPEG_Decode_DMA(&hjpeg, (uint8_t *)jpg, len & ~3u, mcu_rows[0], ROW_BYTES) != HAL_OK) return -1;
  uint32_t t0 = HAL_GetTick();
  for (;;) {
    if (row_full[proc]) {
      process_row(mcu_rows[proc], row_len[proc]);
      // Resume inside the critical section: an end-of-conversion interrupt between clearing the pause and restarting the
      // output DMA would finish the decode against a stale buffer and leave that DMA busy for good.
      __disable_irq();
      row_full[proc] = 0;
      int resume = dma_paused; if (resume) { dma_paused = 0; dma_cur = proc; HAL_JPEG_ConfigOutputBuffer(&hjpeg, mcu_rows[proc], ROW_BYTES); HAL_JPEG_Resume(&hjpeg, JPEG_PAUSE_RESUME_OUTPUT); }
      __enable_irq();
      proc ^= 1;
      continue;
    }
    if (decode_done && !row_full[0] && !row_full[1]) return 0;
    if (had_error || too_big) return -2;
    if (HAL_GetTick() - t0 > 500) return -3;                      // the caller resets the codec
  }
}

// F769 DMA2D: YCbCr input (CM = 1011) with chroma subsampling, fed straight from the JPEG codec's MCU output.
// Register level because this HAL version predates the feature. Returns 0 on success.
static int dma2d_ycbcr(const uint8_t *mcu, uint32_t w, uint32_t h, uint32_t css, uint8_t *dst) {
  uint32_t t0 = HAL_GetTick();
  while (DMA2D->CR & DMA2D_CR_START) { if (HAL_GetTick() - t0 > 100) return -1; }
  DMA2D->IFCR = 0x3F;
  DMA2D->FGMAR = (uint32_t)mcu; DMA2D->FGOR = 0;
  DMA2D->FGPFCCR = (0xBu) | (css << 18) | (0xFFu << 24);               // YCbCr, CSS, alpha 255, no alpha modification
  DMA2D->OPFCCR = 1u;                                                   // RGB888
  DMA2D->OMAR = (uint32_t)dst; DMA2D->OOR = 0;
  DMA2D->NLR = (w << 16) | h;
  DMA2D->CR = (1u << 16) | DMA2D_CR_START;                              // memory-to-memory with pixel format conversion
  t0 = HAL_GetTick();
  while (DMA2D->CR & DMA2D_CR_START) { if (HAL_GetTick() - t0 > 200) { DMA2D->CR = 0; return -2; } }
  SCB_CleanInvalidateDCache();
  return (DMA2D->ISR & (DMA2D_ISR_TEIF | DMA2D_ISR_CEIF)) ? -3 : 0;
}
void HAL_JPEG_ErrorCallback(JPEG_HandleTypeDef *h) { (void)h; had_error = 1; }

// HAL_JPEG_Abort clears the decode method before it masks the codec's interrupts; a flag raised in between makes the IRQ handler
// return without clearing it, forever (the main loop and USB starve - the display looks dead). So abort with that IRQ off.
static void codec_abort(void) {
  HAL_NVIC_DisableIRQ(JPEG_IRQn);
  HAL_JPEG_Abort(&hjpeg);
  HAL_NVIC_ClearPendingIRQ(JPEG_IRQn);
  HAL_NVIC_EnableIRQ(JPEG_IRQn);
}
// After any failed decode: the HAL only clears its ERROR state and ErrorCode in HAL_JPEG_Init, and a DMA stream can be left busy.
static void codec_reset(void) {
  codec_abort();
  HAL_DMA_Abort(&hdma_in); HAL_DMA_Abort(&hdma_out);
  HAL_JPEG_DeInit(&hjpeg);
  jpeg_up = HAL_JPEG_Init(&hjpeg) == HAL_OK;
}

void video_init(void) {
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk; DWT->LAR = 0xC5ACCE55; DWT->CYCCNT = 0; DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;   // cycle counter (M7 needs the LAR unlock)
  hjpeg.Instance = JPEG;
  jpeg_up = HAL_JPEG_Init(&hjpeg) == HAL_OK;
  JPEG_InitColorTables();
}

static void flip_to(uint32_t buf) { SCB_CleanDCache(); display_set_fb(buf); front = buf; }   // the whole frame must be in SDRAM before the LTDC switches

int video_show_jpeg(const uint8_t *jpg, uint32_t len, char *err, size_t n) {
  if (!jpeg_up) { snprintf(err, n, "JPEG codec not initialised"); return -1; }
  if (len < 4 || jpg[0] != 0xFF || jpg[1] != 0xD8) { snprintf(err, n, "not a JPEG"); return -2; }
  uint32_t back = front == FB0 ? FB1 : FB0;
  info_ok = too_big = had_error = 0; convert = 0; raster_dst = 0; in_base = jpg; in_total = len; mcu_bytes = 0;
  cyc_conv = cyc_blit = 0;
  uint32_t t0 = HAL_GetTick(), c_start = DWT->CYCCNT;
  HAL_StatusTypeDef st;
  if (!use_dma2d && dma_mode && len <= 262140u) SCB_CleanDCache_by_Addr((uint32_t *)((uint32_t)jpg & ~31u), (int32_t)(len + 64));   // DMA reads SDRAM, not the cache
  decoding_dma = !use_dma2d && dma_mode && len <= 262140u;
  if (use_dma2d) st = HAL_JPEG_Decode(&hjpeg, (uint8_t *)jpg, len & ~3u, MCU_BUF, MCU_BUF_SIZE, 500);
  else if (dma_mode && len <= 262140u) st = dma_decode(jpg, len) == 0 ? HAL_OK : HAL_ERROR;
  else st = HAL_JPEG_Decode(&hjpeg, (uint8_t *)jpg, len & ~3u, mcu_row, ROW_BYTES, 500);
  decoding_dma = 0;
  if (too_big) { snprintf(err, n, "frame %lux%lu is larger than the panel", (unsigned long)info.ImageWidth, (unsigned long)info.ImageHeight); codec_reset(); return -3; }
  if (st != HAL_OK || had_error || !info_ok) { snprintf(err, n, "decode failed (st %d, err 0x%lX)", st, (unsigned long)hjpeg.ErrorCode); codec_reset(); return -4; }
  const char *path = "cpu";
  if (use_dma2d && mcu_bytes) {
    uint32_t css = info.ChromaSubsampling == JPEG_420_SUBSAMPLING ? 2 : info.ChromaSubsampling == JPEG_422_SUBSAMPLING ? 1 : info.ChromaSubsampling == JPEG_444_SUBSAMPLING ? 0 : 99;
    int r = css == 99 ? -9 : dma2d_ycbcr(MCU_BUF, info.ImageWidth, info.ImageHeight, css, raster_dst);
    if (r == 0) path = "dma2d";
    else { uint32_t c = 0; if (convert) convert(MCU_BUF, raster_dst, 0, mcu_bytes, &c); path = "cpu-fallback"; }
  }
  if (raster_dst == RASTER) {   // smaller frame: black borders, centred
    gfx_set_target(back);
    gfx_clear(RGB(0, 0, 0));
    gfx_blit_bgr((LCD_W - (int)info.ImageWidth) / 2, (LCD_H - (int)info.ImageHeight) / 2, (int)info.ImageWidth, (int)info.ImageHeight, RASTER, (int)info.ImageWidth);
    gfx_set_target(FB0);
  }
  flip_to(back);
  frames++; fps_n++;
  uint32_t now = HAL_GetTick();
  if (now - fps_t0 >= 1000) { fps10 = fps_n * 10000 / (now - fps_t0); fps_n = 0; fps_t0 = now; }
  if (strip_mode) path = (fast_path && info.ChromaSubsampling == JPEG_420_SUBSAMPLING) ? (dma_mode ? "dma+fast420" : "fast420") : "strip";
  uint32_t c_total = DWT->CYCCNT - c_start;
  snprintf(status, sizeof status, "%lux%lu %s %s, %lu ms (conv %lu, blit %lu, rest %lu), %lu.%lu fps", (unsigned long)info.ImageWidth, (unsigned long)info.ImageHeight,
           info.ChromaSubsampling == JPEG_420_SUBSAMPLING ? "4:2:0" : info.ChromaSubsampling == JPEG_422_SUBSAMPLING ? "4:2:2" : "4:4:4", path,
           (unsigned long)(now - t0), (unsigned long)(cyc_conv / 200000), (unsigned long)(cyc_blit / 200000), (unsigned long)((c_total - cyc_conv - cyc_blit) / 200000),
           (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10));
  snprintf(err, n, "%s", status);
  return 0;
}

// ---- MJPEG AVI playback from the card
static FIL avi; static int playing = 0;
static uint32_t movi_start, movi_end, pos, next_t, frame_ms;
static char avi_name[64];

static int rd_chunk(uint32_t at, char id[4], uint32_t *size) {
  UINT n; uint8_t h[8];
  if (f_lseek(&avi, at) != FR_OK || f_read(&avi, h, 8, &n) != FR_OK || n != 8) return -1;
  memcpy(id, h, 4); *size = h[4] | (h[5] << 8) | (h[6] << 16) | ((uint32_t)h[7] << 24);
  return 0;
}

int video_play(const char *path, char *err, size_t n) {
  video_stop();
  if (f_open(&avi, path, FA_READ) != FR_OK) { snprintf(err, n, "cannot open %s", path); return -1; }
  uint8_t h[12]; UINT rn;
  if (f_read(&avi, h, 12, &rn) != FR_OK || rn != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "AVI ", 4)) { f_close(&avi); snprintf(err, n, "not an AVI"); return -2; }
  uint32_t riff_end = 8 + (h[4] | (h[5] << 8) | (h[6] << 16) | ((uint32_t)h[7] << 24));
  uint32_t p = 12; char id[4]; uint32_t size; frame_ms = 40; movi_start = 0;
  while (p + 8 <= riff_end) {
    if (rd_chunk(p, id, &size)) break;
    if (!memcmp(id, "LIST", 4)) {
      uint8_t type[4]; if (f_read(&avi, type, 4, &rn) != FR_OK) break;
      if (!memcmp(type, "movi", 4)) { movi_start = p + 12; movi_end = p + 8 + size; break; }
      if (!memcmp(type, "hdrl", 4)) { p += 12; continue; }   // descend into the header list
      p += 8 + size + (size & 1); continue;
    }
    if (!memcmp(id, "avih", 4)) { uint8_t a[4]; if (f_read(&avi, a, 4, &rn) == FR_OK) { uint32_t us = a[0] | (a[1] << 8) | (a[2] << 16) | ((uint32_t)a[3] << 24); frame_ms = us / 1000; if (frame_ms < 1) frame_ms = 1; } }
    p += 8 + size + (size & 1);
  }
  if (!movi_start) { f_close(&avi); snprintf(err, n, "no movi list (not an MJPEG AVI?)"); return -3; }
  strncpy(avi_name, path, sizeof avi_name - 1); avi_name[sizeof avi_name - 1] = 0;
  pos = movi_start; playing = 1; next_t = HAL_GetTick(); frames = 0; fps_n = 0; fps_t0 = HAL_GetTick();
  snprintf(err, n, "playing %s, %lu ms per frame", path, (unsigned long)frame_ms);
  return 0;
}
void video_stop(void) { if (playing) { playing = 0; f_close(&avi); snprintf(status, sizeof status, "stopped after %lu frames", (unsigned long)frames); } }
int video_playing(void) { return playing; }

void video_tick(void) {
  if (!playing || (int32_t)(HAL_GetTick() - next_t) < 0) return;
  char id[4]; uint32_t size; UINT rn; char e[80];
  for (int guard = 0; guard < 64; guard++) {
    if (pos + 8 >= movi_end) pos = movi_start;                        // loop
    if (rd_chunk(pos, id, &size)) { video_stop(); return; }
    pos += 8;
    if (!memcmp(id, "LIST", 4)) { pos += 4; continue; }              // 'rec ' groups: step inside
    if ((id[2] == 'd' && (id[3] == 'c' || id[3] == 'b')) && size >= 4 && size <= AVI_BUF_SIZE) {
      if (f_read(&avi, AVI_BUF, size, &rn) != FR_OK || rn != size) { video_stop(); return; }
      pos += size + (size & 1);
      video_show_jpeg(AVI_BUF, size, e, sizeof e);
      next_t += frame_ms;
      if ((int32_t)(HAL_GetTick() - next_t) > 500) next_t = HAL_GetTick();   // reading is slower than real time: do not try to catch up
      return;
    }
    pos += size + (size & 1);                                        // audio, junk, anything else
  }
}

void video_leave(void) { video_stop(); flip_to(FB0); }
uint32_t video_frames(void) { return frames; }
uint32_t video_fps10(void) { return fps10; }
const char *video_status(void) { return status; }
