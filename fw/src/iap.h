// In-application firmware update for the DiaGauge FX: a new image is staged in SDRAM, checked, then a RAM-resident
// routine erases and reprograms the internal flash and resets. The J1 ROM bootloader remains the recovery path.
#pragma once
#include "board.h"
#include <stddef.h>

#define IAP_BUF      ((uint8_t *)(SDRAM_BASE + 24u * 1024u * 1024u))
#define IAP_MAX_LEN  (1024u * 1024u)

uint32_t iap_crc32(const uint8_t *p, uint32_t n);
int  iap_check(const uint8_t *img, uint32_t len, uint32_t crc, char *msg, size_t n);   // 0 = image acceptable
void iap_program(const uint8_t *img, uint32_t len) __attribute__((noreturn));
