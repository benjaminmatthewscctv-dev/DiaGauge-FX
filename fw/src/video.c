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
static char status[80] = "idle";

static int use_dma2d = 0;   // the F769 DMA2D refused the YCbCr mode (falls back anyway); y1 re-enables the attempt
static uint32_t mcu_bytes = 0;
void video_set_dma2d(int on) { use_dma2d = on; }

// Strip pipeline (keeps the SDRAM free for the LTDC): the codec delivers one MCU row at a time into internal RAM,
// jpeg_utils converts it into a 16-line strip in internal RAM, DMA2D bursts the strip into the framebuffer.
#define ROW_BYTES 19200u                                   // one MCU row of an 800-wide 4:2:0 (50 x 384) or 4:4:4 (100 x 192) image
static uint8_t mcu_row[ROW_BYTES] __attribute__((aligned(4)));
static uint8_t strip[LCD_W * 16 * 3] __attribute__((aligned(4)));
static int strip_mode = 0, strip_lines = 16, strip_y = 0;

// ---- HAL JPEG callbacks (polling mode)
void HAL_JPEG_MspInit(JPEG_HandleTypeDef *h) { (void)h; __HAL_RCC_JPEG_CLK_ENABLE(); }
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
}

void HAL_JPEG_DataReadyCallback(JPEG_HandleTypeDef *h, uint8_t *p, uint32_t n) {
  uint32_t converted = 0;
  if (use_dma2d && p == MCU_BUF) mcu_bytes = n;                     // (legacy whole-frame path)
  else if (convert && raster_dst && !too_big) {
    if (strip_mode) {
      // jpeg_utils addresses the output as image_base + (line * width + x) * 3; offset the base so this row lands in the strip
      uint8_t *fake_base = strip - (uint32_t)strip_y * LCD_W * 3;
      uint32_t mcus = convert(p, fake_base, mcu_index, n, &converted);
      uint32_t mcus_per_row = info.ChromaSubsampling == JPEG_444_SUBSAMPLING ? LCD_W / 8 : LCD_W / 16;
      int lines = (int)(mcus / mcus_per_row) * strip_lines; if (lines > (int)(info.ImageHeight - strip_y)) lines = (int)(info.ImageHeight - strip_y);
      if (lines > 0) { gfx_set_target((uint32_t)raster_dst); gfx_blit_bgr(0, strip_y, LCD_W, lines, strip, LCD_W); gfx_set_target(FB0); }
      strip_y += lines; mcu_index += mcus;
    } else mcu_index += convert(p, raster_dst, mcu_index, n, &converted);
  }
  HAL_JPEG_ConfigOutputBuffer(h, mcu_row, ROW_BYTES);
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

void video_init(void) {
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
  uint32_t t0 = HAL_GetTick();
  HAL_StatusTypeDef st = use_dma2d ? HAL_JPEG_Decode(&hjpeg, (uint8_t *)jpg, len & ~3u, MCU_BUF, MCU_BUF_SIZE, 500)
                                   : HAL_JPEG_Decode(&hjpeg, (uint8_t *)jpg, len & ~3u, mcu_row, ROW_BYTES, 500);
  if (too_big) { snprintf(err, n, "frame %lux%lu is larger than the panel", (unsigned long)info.ImageWidth, (unsigned long)info.ImageHeight); return -3; }
  if (st != HAL_OK || had_error || !info_ok) { snprintf(err, n, "decode failed (st %d, err 0x%lX)", st, (unsigned long)hjpeg.ErrorCode); HAL_JPEG_Abort(&hjpeg); return -4; }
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
  if (strip_mode) path = "strip";
  snprintf(status, sizeof status, "%lux%lu %s %s, %lu ms, %lu.%lu fps", (unsigned long)info.ImageWidth, (unsigned long)info.ImageHeight,
           info.ChromaSubsampling == JPEG_420_SUBSAMPLING ? "4:2:0" : info.ChromaSubsampling == JPEG_422_SUBSAMPLING ? "4:2:2" : "4:4:4", path,
           (unsigned long)(now - t0), (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10));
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
