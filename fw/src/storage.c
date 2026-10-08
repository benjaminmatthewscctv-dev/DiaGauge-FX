// Storage for the DiaGauge FX: microSD on SDMMC2 (1-bit bus, polled), Micron 512 Mbit QSPI NOR in 4-byte address mode,
// and a CRC-protected settings block in the last QSPI sector.
#include "storage.h"
#include "fatfs/ff.h"
#include <string.h>
#include <stdio.h>

// ============================================================ microSD
static SD_HandleTypeDef hsd;
static FATFS fs;
static int sd_up = 0, fs_up = 0;
static char sd_status[64] = "no card";
static uint32_t last_retry = 0;
static int last_cd = -1;

static void sd_gpio(void) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOD_CLK_ENABLE(); __HAL_RCC_GPIOG_CLK_ENABLE(); __HAL_RCC_SDMMC2_CLK_ENABLE();
  g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  g.Alternate = GPIO_AF11_SDMMC2; g.Pin = GPIO_PIN_6 | GPIO_PIN_7; HAL_GPIO_Init(GPIOD, &g);     // CK, CMD
  g.Alternate = GPIO_AF11_SDMMC2; g.Pin = GPIO_PIN_9 | GPIO_PIN_10; HAL_GPIO_Init(GPIOG, &g);    // D0, D1
  g.Alternate = GPIO_AF10_SDMMC2; g.Pin = GPIO_PIN_3 | GPIO_PIN_4; HAL_GPIO_Init(GPIOB, &g);     // D2, D3
  g.Mode = GPIO_MODE_INPUT; g.Pull = GPIO_PULLUP; g.Pin = GPIO_PIN_11; HAL_GPIO_Init(GPIOG, &g);   // card detect (polarity unverified)
}
int sd_detect_pin(void) { return HAL_GPIO_ReadPin(GPIOG, GPIO_PIN_11); }

int sd_init(void) {
  sd_gpio();
  if (sd_up) { HAL_SD_DeInit(&hsd); sd_up = 0; }
  hsd.Instance = SDMMC2;
  hsd.Init.ClockEdge = SDMMC_CLOCK_EDGE_RISING; hsd.Init.ClockBypass = SDMMC_CLOCK_BYPASS_DISABLE;
  hsd.Init.ClockPowerSave = SDMMC_CLOCK_POWER_SAVE_DISABLE; hsd.Init.BusWide = SDMMC_BUS_WIDE_1B;
  hsd.Init.HardwareFlowControl = SDMMC_HARDWARE_FLOW_CONTROL_DISABLE;
  hsd.Init.ClockDiv = 2;                       // 48 MHz / (2 + 2) = 12 MHz on a 1-bit bus after identification
  if (HAL_SD_Init(&hsd) != HAL_OK) { snprintf(sd_status, sizeof sd_status, "no card (err 0x%lX)", (unsigned long)hsd.ErrorCode); return -1; }
  sd_up = 1;
  snprintf(sd_status, sizeof sd_status, "%lu MB card", (unsigned long)sd_size_mb());
  return 0;
}
int sd_ok(void) { return sd_up; }
int sd_mounted(void) { return fs_up; }
uint32_t sd_block_count(void) { return sd_up ? hsd.SdCard.LogBlockNbr : 0; }
uint32_t sd_size_mb(void) { return sd_up ? (uint32_t)(((uint64_t)hsd.SdCard.LogBlockNbr * hsd.SdCard.LogBlockSize) >> 20) : 0; }
const char *sd_status_text(void) { return sd_status; }

static int sd_wait_ready(uint32_t ms) {
  uint32_t t0 = HAL_GetTick();
  while (HAL_SD_GetCardState(&hsd) != HAL_SD_CARD_TRANSFER) if (HAL_GetTick() - t0 > ms) return -1;
  return 0;
}
// One block per HAL call: the polled multi-block path on SDMMC2 (1-bit) returned short data on this board.
// The polled FIFO loop must not be starved: the USB interrupt (one per 64-byte packet during uploads) is held off
// for the few hundred microseconds of each block, the core simply NAKs the host meanwhile.
static uint32_t sd_err_code = 0, sd_err_blk = 0;
uint32_t sd_last_error(void) { return sd_err_code; }
uint32_t sd_last_error_block(void) { return sd_err_blk; }
static int quiet_usb(void) { if (__get_IPSR() != 0) return 0; HAL_NVIC_DisableIRQ(OTG_HS_IRQn); return 1; }
static void loud_usb(int did) { if (did) HAL_NVIC_EnableIRQ(OTG_HS_IRQn); }
int sd_read_blocks(uint8_t *buf, uint32_t blk, uint32_t n) {
  if (!sd_up) return -1;
  for (uint32_t i = 0; i < n; i++, buf += 512, blk++) {
    if (sd_wait_ready(500)) { sd_err_blk = blk; return -2; }
    int q = quiet_usb();
    HAL_StatusTypeDef st = HAL_SD_ReadBlocks(&hsd, buf, blk, 1, 1000);
    loud_usb(q);
    if (st != HAL_OK) { sd_err_code = hsd.ErrorCode; sd_err_blk = blk; return -3; }
  }
  return sd_wait_ready(500);
}
int sd_write_blocks(const uint8_t *buf, uint32_t blk, uint32_t n) {
  if (!sd_up) return -1;
  for (uint32_t i = 0; i < n; i++, buf += 512, blk++) {
    if (sd_wait_ready(1000)) { sd_err_blk = blk; return -2; }
    int q = quiet_usb();
    HAL_StatusTypeDef st = HAL_SD_WriteBlocks(&hsd, (uint8_t *)buf, blk, 1, 2000);
    loud_usb(q);
    if (st != HAL_OK) { sd_err_code = hsd.ErrorCode; sd_err_blk = blk; return -3; }
  }
  return sd_wait_ready(2000);
}

int sd_mount(void) {
  if (!sd_up && sd_init()) return -1;
  FRESULT r = f_mount(&fs, "", 1);
  if (r != FR_OK) { fs_up = 0; snprintf(sd_status, sizeof sd_status, "%lu MB, mount failed (%d)", (unsigned long)sd_size_mb(), r); return -2; }
  fs_up = 1;
  const char *t = fs.fs_type == FS_EXFAT ? "exFAT" : fs.fs_type == FS_FAT32 ? "FAT32" : fs.fs_type == FS_FAT16 ? "FAT16" : "FAT12";
  snprintf(sd_status, sizeof sd_status, "%lu MB %s", (unsigned long)sd_size_mb(), t);
  return 0;
}
void sd_unmount(void) { if (fs_up) { f_mount(0, "", 0); fs_up = 0; } if (sd_up) { HAL_SD_DeInit(&hsd); sd_up = 0; } snprintf(sd_status, sizeof sd_status, "unmounted"); }

void sd_poll(void) {
  int cd = sd_detect_pin();
  uint32_t now = HAL_GetTick();
  if (cd != last_cd) {                       // the detect switch moved: card inserted or pulled
    last_cd = cd;
    if (fs_up || sd_up) sd_unmount();
    last_retry = now - 2500;                 // retry soon
  }
  if (!fs_up && now - last_retry > 3000) { last_retry = now; sd_mount(); }
}

int sd_fs_info(uint32_t *total_mb, uint32_t *free_mb, char *label, size_t n) {
  if (!fs_up) return -1;
  DWORD fre; FATFS *pfs;
  if (f_getfree("", &fre, &pfs) != FR_OK) return -2;
  uint64_t tot = (uint64_t)(pfs->n_fatent - 2) * pfs->csize * 512, fr = (uint64_t)fre * pfs->csize * 512;
  *total_mb = (uint32_t)(tot >> 20); *free_mb = (uint32_t)(fr >> 20);
  if (label && n) { if (f_getlabel("", label, 0) != FR_OK) label[0] = 0; }
  return 0;
}

int sd_ls(const char *path, line_cb cb) {
  if (!fs_up) { cb("SD: not mounted\r\n"); return -1; }
  DIR d; FILINFO fi; char line[160];
  if (!path || !path[0]) path = "/";
  FRESULT r = f_opendir(&d, path);
  if (r != FR_OK) { snprintf(line, sizeof line, "SD: cannot open %s (%d)\r\n", path, r); cb(line); return -2; }
  int count = 0;
  while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
    if (fi.fattrib & AM_DIR) snprintf(line, sizeof line, "  <DIR>        %s/\r\n", fi.fname);
    else snprintf(line, sizeof line, "  %10lu   %s\r\n", (unsigned long)fi.fsize, fi.fname);
    cb(line); count++;
  }
  f_closedir(&d);
  snprintf(line, sizeof line, "  %d entries in %s\r\n", count, path); cb(line);
  return count;
}

int sd_cat(const char *path, line_cb cb, uint32_t max) {
  if (!fs_up) { cb("SD: not mounted\r\n"); return -1; }
  FIL f; char buf[129]; UINT n; uint32_t sent = 0;
  if (f_open(&f, path, FA_READ) != FR_OK) { cb("SD: cannot open file\r\n"); return -2; }
  while (sent < max && f_read(&f, buf, 128, &n) == FR_OK && n) { buf[n] = 0; cb(buf); sent += n; }
  f_close(&f);
  return (int)sent;
}

int sd_write_file(const char *path, const void *data, uint32_t len, int append) {
  if (!fs_up) return -1;
  FIL f; UINT n;
  if (f_open(&f, path, FA_WRITE | (append ? FA_OPEN_APPEND : FA_CREATE_ALWAYS)) != FR_OK) return -2;
  FRESULT r = f_write(&f, data, len, &n);
  f_close(&f);
  return (r == FR_OK && n == len) ? 0 : -3;
}

int sd_scan_bmp(const char *dir, char names[][64], int max) {
  if (!fs_up) return 0;
  DIR d; FILINFO fi; int count = 0;
  if (f_opendir(&d, dir) != FR_OK) return 0;
  while (count < max && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
    if (fi.fattrib & AM_DIR) continue;
    size_t l = strlen(fi.fname);
    if (l > 4 && (!strcasecmp(fi.fname + l - 4, ".bmp"))) { strncpy(names[count], fi.fname, 63); names[count][63] = 0; count++; }
  }
  f_closedir(&d);
  return count;
}

// ============================================================ QSPI NOR
static QSPI_HandleTypeDef hqspi;
static int qspi_up = 0;
int qspi_ok(void) { return qspi_up; }

static void qcmd(QSPI_CommandTypeDef *c, uint8_t ins, int addr_bytes, uint32_t addr, uint32_t ndata) {
  memset(c, 0, sizeof *c);
  c->InstructionMode = QSPI_INSTRUCTION_1_LINE; c->Instruction = ins;
  c->AddressMode = addr_bytes ? QSPI_ADDRESS_1_LINE : QSPI_ADDRESS_NONE; c->AddressSize = QSPI_ADDRESS_32_BITS; c->Address = addr;
  c->AlternateByteMode = QSPI_ALTERNATE_BYTES_NONE; c->DataMode = ndata ? QSPI_DATA_1_LINE : QSPI_DATA_NONE; c->NbData = ndata;
  c->DdrMode = QSPI_DDR_MODE_DISABLE; c->DdrHoldHalfCycle = QSPI_DDR_HHC_ANALOG_DELAY; c->SIOOMode = QSPI_SIOO_INST_EVERY_CMD;
}
static int q_wait_wip(uint32_t ms) {
  QSPI_CommandTypeDef c; QSPI_AutoPollingTypeDef ap = {0};
  qcmd(&c, 0x05, 0, 0, 1);                    // read status register
  ap.Match = 0; ap.Mask = 0x01; ap.MatchMode = QSPI_MATCH_MODE_AND; ap.StatusBytesSize = 1; ap.Interval = 0x10; ap.AutomaticStop = QSPI_AUTOMATIC_STOP_ENABLE;
  return HAL_QSPI_AutoPolling(&hqspi, &c, &ap, ms) == HAL_OK ? 0 : -1;
}
static int q_wren(void) {
  QSPI_CommandTypeDef c; qcmd(&c, 0x06, 0, 0, 0);
  if (HAL_QSPI_Command(&hqspi, &c, 100) != HAL_OK) return -1;
  QSPI_AutoPollingTypeDef ap = {0}; qcmd(&c, 0x05, 0, 0, 1);
  ap.Match = 0x02; ap.Mask = 0x02; ap.MatchMode = QSPI_MATCH_MODE_AND; ap.StatusBytesSize = 1; ap.Interval = 0x10; ap.AutomaticStop = QSPI_AUTOMATIC_STOP_ENABLE;
  return HAL_QSPI_AutoPolling(&hqspi, &c, &ap, 100) == HAL_OK ? 0 : -2;
}

int qspi_init(void) {
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE(); __HAL_RCC_GPIOF_CLK_ENABLE(); __HAL_RCC_QSPI_CLK_ENABLE();
  g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  g.Alternate = GPIO_AF9_QUADSPI;  g.Pin = GPIO_PIN_2; HAL_GPIO_Init(GPIOB, &g);                 // CLK
  g.Alternate = GPIO_AF10_QUADSPI; g.Pin = GPIO_PIN_6; HAL_GPIO_Init(GPIOB, &g);                 // NCS
  g.Alternate = GPIO_AF10_QUADSPI; g.Pin = GPIO_PIN_8 | GPIO_PIN_9; HAL_GPIO_Init(GPIOF, &g);    // IO0, IO1
  g.Alternate = GPIO_AF9_QUADSPI;  g.Pin = GPIO_PIN_6 | GPIO_PIN_7; HAL_GPIO_Init(GPIOF, &g);    // IO3, IO2
  hqspi.Instance = QUADSPI;
  hqspi.Init.ClockPrescaler = 7;              // 200 MHz / 8 = 25 MHz, comfortably inside the single-line READ limit
  hqspi.Init.FifoThreshold = 4; hqspi.Init.SampleShifting = QSPI_SAMPLE_SHIFTING_HALFCYCLE;
  hqspi.Init.FlashSize = 25;                  // 2^26 = 64 MB
  hqspi.Init.ChipSelectHighTime = QSPI_CS_HIGH_TIME_2_CYCLE; hqspi.Init.ClockMode = QSPI_CLOCK_MODE_0;
  hqspi.Init.FlashID = QSPI_FLASH_ID_1; hqspi.Init.DualFlash = QSPI_DUALFLASH_DISABLE;
  if (HAL_QSPI_Init(&hqspi) != HAL_OK) return -1;
  uint8_t id[3];
  qspi_up = 1;
  if (qspi_id(id) || id[0] == 0x00 || id[0] == 0xFF) { qspi_up = 0; return -2; }
  return 0;
}
int qspi_id(uint8_t id[3]) {
  QSPI_CommandTypeDef c; qcmd(&c, 0x9F, 0, 0, 3);
  if (HAL_QSPI_Command(&hqspi, &c, 100) != HAL_OK || HAL_QSPI_Receive(&hqspi, id, 100) != HAL_OK) return -1;
  return 0;
}
int qspi_read(uint32_t addr, uint8_t *buf, uint32_t len) {
  if (!qspi_up || !len) return -1;
  QSPI_CommandTypeDef c; qcmd(&c, 0x13, 1, addr, len);      // READ, 4-byte address
  if (HAL_QSPI_Command(&hqspi, &c, 100) != HAL_OK) return -2;
  return HAL_QSPI_Receive(&hqspi, buf, 1000 + len / 1000) == HAL_OK ? 0 : -3;
}
int qspi_erase_4k(uint32_t addr) {
  if (!qspi_up || q_wren()) return -1;
  QSPI_CommandTypeDef c; qcmd(&c, 0x21, 1, addr & ~0xFFFu, 0);   // 4 KB subsector erase, 4-byte address
  if (HAL_QSPI_Command(&hqspi, &c, 100) != HAL_OK) return -2;
  return q_wait_wip(2000);
}
int qspi_erase_64k(uint32_t addr) {
  if (!qspi_up || q_wren()) return -1;
  QSPI_CommandTypeDef c; qcmd(&c, 0xDC, 1, addr & ~0xFFFFu, 0);  // 64 KB sector erase, 4-byte address
  if (HAL_QSPI_Command(&hqspi, &c, 100) != HAL_OK) return -2;
  return q_wait_wip(5000);
}
int qspi_write(uint32_t addr, const uint8_t *buf, uint32_t len) {
  if (!qspi_up) return -1;
  while (len) {
    uint32_t chunk = 256 - (addr & 0xFF); if (chunk > len) chunk = len;
    if (q_wren()) return -2;
    QSPI_CommandTypeDef c; qcmd(&c, 0x12, 1, addr, chunk);   // page program, 4-byte address
    if (HAL_QSPI_Command(&hqspi, &c, 100) != HAL_OK) return -3;
    if (HAL_QSPI_Transmit(&hqspi, (uint8_t *)buf, 100) != HAL_OK) return -4;
    if (q_wait_wip(100)) return -5;
    addr += chunk; buf += chunk; len -= chunk;
  }
  return 0;
}

#define QBUF ((uint8_t *)(SDRAM_BASE + 8u * 1024u * 1024u))
int qspi_backup_to_sd(const char *path, uint32_t bytes, line_cb cb) {
  char line[96];
  if (!qspi_up) { cb("QSPI not initialised\r\n"); return -1; }
  if (!sd_mounted()) { cb("SD not mounted\r\n"); return -2; }
  FIL f; UINT n;
  if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { cb("cannot create file\r\n"); return -3; }
  uint32_t t0 = HAL_GetTick();
  for (uint32_t off = 0; off < bytes; off += 65536) {
    uint32_t chunk = bytes - off > 65536 ? 65536 : bytes - off;
    if (qspi_read(off, QBUF, chunk)) { f_close(&f); cb("QSPI read failed\r\n"); return -4; }
    if (f_write(&f, QBUF, chunk, &n) != FR_OK || n != chunk) { f_close(&f); cb("SD write failed\r\n"); return -5; }
    if ((off & 0xFFFFF) == 0) { snprintf(line, sizeof line, "  %lu / %lu MB\r\n", (unsigned long)(off >> 20), (unsigned long)(bytes >> 20)); cb(line); }
  }
  f_close(&f);
  snprintf(line, sizeof line, "QSPI backup: %lu bytes -> %s in %lu ms\r\n", (unsigned long)bytes, path, (unsigned long)(HAL_GetTick() - t0)); cb(line);
  return 0;
}

// ============================================================ settings
#include "theme.h"
settings_t settings;
static uint32_t crc32(const uint8_t *p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
  return ~c;
}
void settings_defaults(void) {
  memset(&settings, 0, sizeof settings);
  settings.magic = SETTINGS_MAGIC; settings.version = 1;
  settings.backlight = 40; settings.page = 0; settings.dim_secs = 120; settings.dim_pct = 5; settings.slideshow_secs = 0;
  settings.can_kbps = 500; settings.can_normal = 0; settings.usb_msc = 0; settings.clock_24h = 1; settings.explore_at_boot = 0;
  strcpy(settings.imgdir, "/images");
  settings.version = 2; settings.theme = 0; settings.layout = 4;
  static const uint8_t T[6] = { 0, 1, 2, 3, 4, 5 };        // system, storage, links, inputs, clock, temp (ui.h TILE_* order)
  memcpy(settings.tiles, T, 6);
  memcpy(settings.custom, theme_colors(0), sizeof settings.custom);   // custom palette starts as the default (deck) theme
}
int settings_load(void) {
  settings_t s;
  if (qspi_up && qspi_read(SETTINGS_ADDR, (uint8_t *)&s, sizeof s) == 0 && s.magic == SETTINGS_MAGIC &&
      s.crc == crc32((const uint8_t *)&s, sizeof s - 4)) { settings = s; if (settings.backlight > 70) settings.backlight = 70; return 0; }
  settings_defaults();
  return 1;
}
int settings_save(void) {
  if (!qspi_up) return -1;
  settings.magic = SETTINGS_MAGIC;
  settings.crc = crc32((const uint8_t *)&settings, sizeof settings - 4);
  if (qspi_erase_4k(SETTINGS_ADDR)) return -2;
  if (qspi_write(SETTINGS_ADDR, (const uint8_t *)&settings, sizeof settings)) return -3;
  settings_t chk;
  if (qspi_read(SETTINGS_ADDR, (uint8_t *)&chk, sizeof chk) || memcmp(&chk, &settings, sizeof chk)) return -4;
  return 0;
}
