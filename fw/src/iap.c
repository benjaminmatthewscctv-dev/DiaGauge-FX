// In-application update: verify, then program from RAM with the flash registers directly (no HAL, no calls).
#include "iap.h"
#include <stdio.h>
#include <string.h>

uint32_t iap_crc32(const uint8_t *p, uint32_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
  return ~c;
}

#define IAP_APP_MAX (256u * 1024u)   // sectors 0-4: all the programmer rewrites
#define IAP_CODE    0x08040000u     // sector 5: the programmer itself, never rewritten

int iap_check(const uint8_t *img, uint32_t len, uint32_t crc, char *msg, size_t n) {
  if (len < 1024 || len > IAP_MAX_LEN) { snprintf(msg, n, "bad length %lu", (unsigned long)len); return -1; }
  uint32_t got = iap_crc32(img, len);
  if (got != crc) { snprintf(msg, n, "CRC mismatch: got %08lX, expected %08lX", (unsigned long)got, (unsigned long)crc); return -2; }
  uint32_t sp = ((const uint32_t *)img)[0], rv = ((const uint32_t *)img)[1];
  if (sp < 0x20000000u || sp > 0x20080000u || rv < 0x08000000u || rv >= 0x08000000u + IAP_APP_MAX || !(rv & 1)) { snprintf(msg, n, "not a firmware image (SP %08lX, reset %08lX)", (unsigned long)sp, (unsigned long)rv); return -3; }
  // Everything past 256 KB is the programmer's own sector. It is never written, so it must already be exactly what is in flash -
  // otherwise the new build expects a different programmer than the one it would run with.
  if (len > IAP_APP_MAX && memcmp(img + IAP_APP_MAX, (const void *)IAP_CODE, len - IAP_APP_MAX) != 0) {
    snprintf(msg, n, "this build changes the updater itself - flash it once with the J1 cable"); return -4;
  }
  snprintf(msg, n, "image ok: %lu bytes, CRC %08lX", (unsigned long)len, (unsigned long)crc);
  return 0;
}

// The programmer is linked into flash sector 5 (0x08040000, section .iapcode, see STM32F769_iap.ld) which the update
// never touches: the classic bootloader arrangement. The CPU simply stalls on instruction fetches while a flash
// operation is in progress on another sector. It makes no calls (tx is inlined). Progress letters go out on USART1 (J1):
// U unlocked, E per erased sector, P programming, . per 32 KB, V verified / X mismatch, D done -> reset.
// Single-bank F76x sector map: 0-3 = 32 KB, 4 = 128 KB, 5-11 = 256 KB. Only sectors 0-4 (256 KB) are rewritten, so a
// change to this routine itself needs one J1 bootloader flash.
static inline __attribute__((always_inline)) void tx(char c) { while (!(USART1->ISR & USART_ISR_TXE)) {} USART1->TDR = (uint8_t)c; }
static inline __attribute__((always_inline)) void txhex(uint32_t v) {   // " xxxxxxxx" on J1, no calls
  tx(' ');
  for (int sh = 28; sh >= 0; sh -= 4) { uint32_t n = (v >> sh) & 0xF; tx((char)(n < 10 ? '0' + n : 'A' + n - 10)); }
}
__attribute__((section(".iapcode"), noinline, noreturn, optimize("O1"))) static void iap_ram(const uint32_t *src, uint32_t words, uint32_t nsectors) {
  // Writing the keys while already unlocked bus-faults on the F7, and the ROM bootloader's GO leaves the flash unlocked
  if (FLASH->CR & FLASH_CR_LOCK) { FLASH->KEYR = 0x45670123u; FLASH->KEYR = 0xCDEF89ABu; }
  while (FLASH->SR & FLASH_SR_BSY) {}
  FLASH->SR = FLASH_SR_EOP | FLASH_SR_OPERR | FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_ERSERR;
  tx('U');
  for (uint32_t s = 0; s < nsectors; s++) {
    FLASH->CR = FLASH_CR_PSIZE_1 | FLASH_CR_SER | (s << FLASH_CR_SNB_Pos);
    FLASH->CR |= FLASH_CR_STRT;
    while (FLASH->SR & FLASH_SR_BSY) {}
    tx('E');
  }
  txhex(FLASH->SR); txhex(FLASH->CR);          // status/control after the erases
  FLASH->CR = FLASH_CR_PSIZE_1 | FLASH_CR_PG;
  tx('P');
  volatile uint32_t *dst = (volatile uint32_t *)0x08000000u;
  for (uint32_t i = 0; i < words; i++) {
    dst[i] = src[i];
    __DSB();
    while (FLASH->SR & FLASH_SR_BSY) {}
    if ((i & 0x1FFF) == 0) tx('.');
  }
  txhex(FLASH->SR); txhex(FLASH->CR);          // status/control after programming
  FLASH->CR = FLASH_CR_LOCK;
  uint32_t bad = 0, first = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < words; i++) if (dst[i] != src[i]) { if (first == 0xFFFFFFFFu) first = i; bad++; }
  tx(bad ? 'X' : 'V');
  if (bad) { txhex(bad); txhex(first); txhex(dst[first]); txhex(src[first]); }
  tx('D');
  while (!(USART1->ISR & USART_ISR_TC)) {}
  __DSB();
  SCB->AIRCR = (0x5FAu << SCB_AIRCR_VECTKEY_Pos) | SCB_AIRCR_SYSRESETREQ_Msk;
  __DSB();
  for (;;) {}
}

void iap_program(const uint8_t *img, uint32_t len) {
  if (len > IAP_APP_MAX) len = IAP_APP_MAX;          // the part of the image beyond sector 4 is the programmer itself: left as is
  uint32_t words = (len + 3) / 4;
  uint32_t nsectors = len <= 128u * 1024u ? 4 : 5;
  __disable_irq();
  SysTick->CTRL = 0;
  // The programmer must see real flash, never cache lines. This chip hangs on a set/way clean+invalidate issued while the
  // data cache is disabled (CMSIS SCB_DisableDCache does exactly that), so: flush while the cache is on, then just switch it off.
  if (SCB->CCR & SCB_CCR_DC_Msk) { SCB_CleanInvalidateDCache(); __DSB(); SCB->CCR &= ~SCB_CCR_DC_Msk; __DSB(); __ISB(); }
  if (SCB->CCR & SCB_CCR_IC_Msk) { SCB->ICIALLU = 0; __DSB(); __ISB(); SCB->CCR &= ~SCB_CCR_IC_Msk; __DSB(); __ISB(); }
  iap_ram((const uint32_t *)img, words, nsectors);   // executes from sector 5
}
