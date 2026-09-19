// FatFs disk I/O glue for the DiaGauge FX: drive 0 = microSD on SDMMC2 (see storage.c).
#include "diskio.h"
#include "ff.h"
#include "../storage.h"

DSTATUS disk_status(BYTE pdrv) { return (pdrv == 0 && sd_ok()) ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE pdrv) {
  if (pdrv != 0) return STA_NOINIT;
  if (!sd_ok() && sd_init()) return STA_NOINIT;
  return 0;
}
DRESULT disk_read(BYTE pdrv, BYTE *buff, DWORD sector, UINT count) {
  if (pdrv != 0) return RES_PARERR;
  return sd_read_blocks(buff, sector, count) == 0 ? RES_OK : RES_ERROR;
}
DRESULT disk_write(BYTE pdrv, const BYTE *buff, DWORD sector, UINT count) {
  if (pdrv != 0) return RES_PARERR;
  return sd_write_blocks(buff, sector, count) == 0 ? RES_OK : RES_ERROR;
}
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
  if (pdrv != 0) return RES_PARERR;
  switch (cmd) {
    case CTRL_SYNC: return RES_OK;
    case GET_SECTOR_COUNT: *(DWORD *)buff = sd_block_count(); return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buff = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)buff = 1; return RES_OK;
    default: return RES_PARERR;
  }
}
