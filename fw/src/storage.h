// Storage for the DiaGauge FX: microSD on SDMMC2 (FatFs, exFAT-capable), Micron 64 MB QSPI NOR, persistent settings.
#pragma once
#include "board.h"
#include <stddef.h>

typedef void (*line_cb)(const char *);

// ---- microSD
int      sd_init(void);                 // (re)initialise SDMMC2 and the card; 0 = ok
int      sd_ok(void);                   // card initialised
int      sd_mounted(void);              // filesystem mounted
int      sd_mount(void);                // init + f_mount; 0 = ok
void     sd_unmount(void);
void     sd_poll(void);                 // hot-plug: retries a missing card, drops a removed one (call every ~500 ms)
int      sd_read_blocks(uint8_t *buf, uint32_t blk, uint32_t n);
int      sd_write_blocks(const uint8_t *buf, uint32_t blk, uint32_t n);
uint32_t sd_block_count(void);
uint32_t sd_last_error(void);           // HAL ErrorCode of the last failed block transfer
uint32_t sd_last_error_block(void);
uint32_t sd_size_mb(void);
int      sd_fs_info(uint32_t *total_mb, uint32_t *free_mb, char *label, size_t n);
int      sd_ls(const char *path, line_cb cb);                 // one line per entry
int      sd_cat(const char *path, line_cb cb, uint32_t max);  // stream a text file
int      sd_write_file(const char *path, const void *data, uint32_t len, int append);
int      sd_scan_bmp(const char *dir, char names[][64], int max);   // fills names, returns count
const char *sd_status_text(void);
int      sd_detect_pin(void);           // raw PG11 level (card detect switch, polarity unverified)

// ---- QSPI NOR (Micron N25Q/MT25Q 512 Mbit): 3-byte addressing, first 16 MB reachable
int      qspi_init(void);
int      qspi_id(uint8_t id[3]);
int      qspi_read(uint32_t addr, uint8_t *buf, uint32_t len);
int      qspi_erase_4k(uint32_t addr);
int      qspi_erase_64k(uint32_t addr);
int      qspi_write(uint32_t addr, const uint8_t *buf, uint32_t len);   // pages, sectors must be erased first
int      qspi_ok(void);
int      qspi_backup_to_sd(const char *path, uint32_t bytes, line_cb cb);

// ---- settings (QSPI 4 KB subsector at SETTINGS_ADDR = last 64 KB of the 64 MB chip, well clear of the factory assets)
#define SETTINGS_ADDR   0x03FF0000u
#define SETTINGS_MAGIC  0x58464744u   // "DGFX"
typedef struct {
  uint32_t magic;
  uint16_t version;
  uint8_t  backlight;        // percent, capped at 70 on USB power
  uint8_t  page;             // start page
  uint16_t dim_secs;         // idle seconds before dimming (0 = never)
  uint8_t  dim_pct;          // backlight while dimmed
  uint8_t  slideshow_secs;   // image page auto-advance (0 = manual)
  uint16_t can_kbps;         // 0 = CAN off
  uint8_t  can_normal;       // 0 = listen-only (never drives the bus)
  uint8_t  usb_msc;          // 1 = enumerate as a USB drive at boot instead of the serial console
  uint8_t  clock_24h;
  uint8_t  explore_at_boot;
  char     imgdir[32];
  // dashboard (settings version 2, 2026-09-24)
  uint8_t  theme;            // theme.h index; THEME_CUSTOM uses custom[]
  uint8_t  layout;           // dashboard tiles: 4 (2x2) or 6 (3x2)
  uint8_t  tiles[6];         // ui.h TILE_* per slot
  uint32_t custom[11];       // custom palette, theme.h TC_* order, 0xRRGGBB
  uint32_t crc;
} settings_t;
extern settings_t settings;
void settings_defaults(void);
int  settings_load(void);   // 0 = loaded from flash, 1 = defaults used
int  settings_save(void);
