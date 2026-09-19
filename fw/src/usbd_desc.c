// USB descriptors for the DiaGauge FX CDC device. Reuses ST's VID/PID so Windows binds usbser with no driver install.
#include "usbd_core.h"
#include "usbd_def.h"

#define USBD_VID           0x0483
#define USBD_PID           0x5740
#define USBD_LANGID        0x0409
#define USBD_MANUFACTURER  "DiaGauge FX"
static const char *product_str = "DiaGauge FX Cyberdeck";
#define USBD_CONFIG_STR    "CDC Config"
#define USBD_INTERFACE_STR "CDC Interface"

static uint8_t *DescDevice(USBD_SpeedTypeDef s, uint16_t *len);
static uint8_t *DescLangID(USBD_SpeedTypeDef s, uint16_t *len);
static uint8_t *DescManufacturer(USBD_SpeedTypeDef s, uint16_t *len);
static uint8_t *DescProduct(USBD_SpeedTypeDef s, uint16_t *len);
static uint8_t *DescSerial(USBD_SpeedTypeDef s, uint16_t *len);
static uint8_t *DescConfigStr(USBD_SpeedTypeDef s, uint16_t *len);
static uint8_t *DescInterfaceStr(USBD_SpeedTypeDef s, uint16_t *len);

USBD_DescriptorsTypeDef CDC_Desc = {
  DescDevice, DescLangID, DescManufacturer, DescProduct, DescSerial, DescConfigStr, DescInterfaceStr
};

#if defined(__ICCARM__)
#pragma data_alignment=4
#endif
__ALIGN_BEGIN static uint8_t DevDesc[USB_LEN_DEV_DESC] __ALIGN_END = {
  0x12, USB_DESC_TYPE_DEVICE, 0x00, 0x02, 0x02, 0x02, 0x00, USB_MAX_EP0_SIZE,
  LOBYTE(USBD_VID), HIBYTE(USBD_VID), LOBYTE(USBD_PID), HIBYTE(USBD_PID),   // PID and class bytes patched by usbd_desc_set_product
  0x00, 0x02, USBD_IDX_MFC_STR, USBD_IDX_PRODUCT_STR, USBD_IDX_SERIAL_STR, USBD_MAX_NUM_CONFIGURATION
};
__ALIGN_BEGIN static uint8_t LangIDDesc[USB_LEN_LANGID_STR_DESC] __ALIGN_END = {
  USB_LEN_LANGID_STR_DESC, USB_DESC_TYPE_STRING, LOBYTE(USBD_LANGID), HIBYTE(USBD_LANGID)
};
__ALIGN_BEGIN static uint8_t StrDesc[USBD_MAX_STR_DESC_SIZ] __ALIGN_END;
__ALIGN_BEGIN static uint8_t SerialStr[26] __ALIGN_END = {
  26, USB_DESC_TYPE_STRING
};

static void u32_to_unicode(uint32_t v, uint8_t *p, uint8_t digits) {
  for (uint8_t i = 0; i < digits; i++) {
    uint8_t nib = (v >> (28 - i * 4)) & 0xF;
    p[i * 2] = nib < 10 ? '0' + nib : 'A' + nib - 10; p[i * 2 + 1] = 0;
  }
}
static void build_serial(void) {
  uint32_t a = *(uint32_t *)0x1FF0F420, b = *(uint32_t *)0x1FF0F424, c = *(uint32_t *)0x1FF0F428;
  a += c;
  u32_to_unicode(a, &SerialStr[2], 6);
  u32_to_unicode(b, &SerialStr[14], 6);
}

void usbd_desc_set_product(uint16_t pid, const char *product, uint8_t dev_class) {
  DevDesc[10] = LOBYTE(pid); DevDesc[11] = HIBYTE(pid); DevDesc[4] = dev_class; DevDesc[5] = dev_class ? 0x02 : 0x00; product_str = product;
}
static uint8_t *DescDevice(USBD_SpeedTypeDef s, uint16_t *len) { (void)s; *len = sizeof DevDesc; return DevDesc; }
static uint8_t *DescLangID(USBD_SpeedTypeDef s, uint16_t *len) { (void)s; *len = sizeof LangIDDesc; return LangIDDesc; }
static uint8_t *DescProduct(USBD_SpeedTypeDef s, uint16_t *len) { USBD_GetString((uint8_t *)product_str, StrDesc, len); return StrDesc; }
static uint8_t *DescManufacturer(USBD_SpeedTypeDef s, uint16_t *len) { (void)s; USBD_GetString((uint8_t *)USBD_MANUFACTURER, StrDesc, len); return StrDesc; }
static uint8_t *DescSerial(USBD_SpeedTypeDef s, uint16_t *len) { (void)s; *len = sizeof SerialStr; build_serial(); return SerialStr; }
static uint8_t *DescConfigStr(USBD_SpeedTypeDef s, uint16_t *len) { (void)s; USBD_GetString((uint8_t *)USBD_CONFIG_STR, StrDesc, len); return StrDesc; }
static uint8_t *DescInterfaceStr(USBD_SpeedTypeDef s, uint16_t *len) { (void)s; USBD_GetString((uint8_t *)USBD_INTERFACE_STR, StrDesc, len); return StrDesc; }
