// USB Device library configuration for the DiaGauge FX (OTG_HS core, embedded full-speed PHY).
#ifndef USBD_CONF_H
#define USBD_CONF_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stm32f7xx.h"
#include "stm32f7xx_hal.h"

#define USBD_MAX_NUM_INTERFACES     2U
#define USBD_MAX_NUM_CONFIGURATION  1U
#define USBD_MAX_STR_DESC_SIZ       512U
#define USBD_DEBUG_LEVEL            0U
#define USBD_SELF_POWERED           1U
#define DEVICE_FS                   0
#define DEVICE_HS                   1

// The device runs at full speed (embedded PHY on the HS core): the CDC class uses its own 64-byte FS packet size.

// Mass-storage class: 8 KB media packets = 16 SD blocks per transfer
#define MSC_MEDIA_PACKET            8192U

// Memory management: a static bump allocator (12 KB) that holds the CDC handle or the MSC BOT handle. No heap needed.
void *usbd_static_malloc(uint32_t size);
void  usbd_static_free(void *p);
#define USBD_malloc         (void *)usbd_static_malloc
#define USBD_free           usbd_static_free
#define USBD_memset         memset
#define USBD_memcpy         memcpy
#define USBD_Delay          HAL_Delay

#define USBD_UsrLog(...)
#define USBD_ErrLog(...)
#define USBD_DbgLog(...)

#endif
