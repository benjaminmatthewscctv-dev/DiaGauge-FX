// USB mass-storage glue for the DiaGauge FX: exposes the microSD card (SDMMC2) as a removable drive.
#include "usbd_msc.h"
#include "storage.h"

static int8_t S_Init(uint8_t lun) { (void)lun; return sd_ok() ? 0 : (sd_init() == 0 ? 0 : -1); }
static int8_t S_GetCapacity(uint8_t lun, uint32_t *block_num, uint16_t *block_size) {
  (void)lun;
  if (!sd_ok()) return -1;
  *block_num = sd_block_count(); *block_size = 512; return 0;
}
static int8_t S_IsReady(uint8_t lun) { (void)lun; return sd_ok() ? 0 : -1; }
static int8_t S_IsWriteProtected(uint8_t lun) { (void)lun; return 0; }
static int8_t S_Read(uint8_t lun, uint8_t *buf, uint32_t blk, uint16_t n) { (void)lun; return sd_read_blocks(buf, blk, n) == 0 ? 0 : -1; }
static int8_t S_Write(uint8_t lun, uint8_t *buf, uint32_t blk, uint16_t n) { (void)lun; return sd_write_blocks(buf, blk, n) == 0 ? 0 : -1; }
static int8_t S_GetMaxLun(void) { return 0; }

static int8_t inquiry[] = {
  0x00, 0x80, 0x02, 0x02, (0x24 - 5), 0x00, 0x00, 0x00,
  'D', 'i', 'a', 'G', 'a', 'u', 'g', 'e',                                       // vendor (8)
  'F', 'X', ' ', 'm', 'i', 'c', 'r', 'o', 'S', 'D', ' ', ' ', ' ', ' ', ' ', ' ', // product (16)
  '1', '.', '0', ' ',                                                           // revision (4)
};

USBD_StorageTypeDef USBD_Storage_fops = { S_Init, S_GetCapacity, S_IsReady, S_IsWriteProtected, S_Read, S_Write, S_GetMaxLun, inquiry };
