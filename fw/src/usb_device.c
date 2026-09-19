// USB device bring-up and class switching for the DiaGauge FX (OTG_HS core, embedded full-speed PHY).
#include "usb_device.h"
#include "usbd_core.h"
#include "usbd_desc.h"
#include "usbd_cdc.h"
#include "usbd_cdc_if.h"
#include "usbd_msc.h"
#include "storage.h"
#include <stdio.h>

USBD_HandleTypeDef hUsbDevice;
extern USBD_StorageTypeDef USBD_Storage_fops;
static int mode = USB_MODE_CDC, started = 0;
static char status[48];

static int start(int m) {
  if (m == USB_MODE_MSC) {
    sd_unmount();                                   // the host owns the card while it is a drive
    sd_init();                                      // raw block access only
    usbd_desc_set_product(0x5720, "DiaGauge FX SD Card", 0x00);
    if (USBD_Init(&hUsbDevice, &CDC_Desc, DEVICE_FS) != USBD_OK) return -1;
    USBD_RegisterClass(&hUsbDevice, &USBD_MSC);
    USBD_MSC_RegisterStorage(&hUsbDevice, &USBD_Storage_fops);
  } else {
    usbd_desc_set_product(0x5740, "DiaGauge FX Cyberdeck", 0x02);
    if (USBD_Init(&hUsbDevice, &CDC_Desc, DEVICE_FS) != USBD_OK) return -1;
    USBD_RegisterClass(&hUsbDevice, &USBD_CDC);
    USBD_CDC_RegisterInterface(&hUsbDevice, &USBD_Interface_fops_FS);
  }
  USBD_Start(&hUsbDevice);
  mode = m; started = 1;
  return 0;
}

// Make the host see a genuine detach: transceiver off, then D+/D- held low as plain outputs. The OTG soft-disconnect
// alone was not noticed by Windows on this board (the CDC port stayed listed after a class switch).
static void force_detach(void) {
  if (started) {
    USB_OTG_HS->GCCFG &= ~USB_OTG_GCCFG_PWRDWN;          // power the embedded PHY down (drops the D+ pull-up)
    USBD_Stop(&hUsbDevice); USBD_DeInit(&hUsbDevice); started = 0;
  }
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE();
  g.Pin = GPIO_PIN_14 | GPIO_PIN_15; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOB, &g); HAL_GPIO_WritePin(GPIOB, GPIO_PIN_14 | GPIO_PIN_15, GPIO_PIN_RESET);
  HAL_Delay(300);                                        // well past the host's disconnect debounce
}

void MX_USB_DEVICE_Init(void) { force_detach(); start(settings.usb_msc ? USB_MODE_MSC : USB_MODE_CDC); }

int usb_set_mode(int m) {
  force_detach();
  int r = start(m);
  if (m == USB_MODE_CDC) sd_mount();                // give the card back to FatFs
  return r;
}
int usb_mode(void) { return mode; }
int usb_configured(void) { return started && hUsbDevice.dev_state == USBD_STATE_CONFIGURED; }
const char *usb_status_text(void) {
  if (!started) return "off";
  if (mode == USB_MODE_MSC) snprintf(status, sizeof status, "MSC %s", usb_configured() ? "(host mounted)" : "(waiting)");
  else snprintf(status, sizeof status, "CDC %s", !usb_configured() ? "(not enumerated)" : usb_cdc_ready() ? "(port open)" : "(idle)");
  return status;
}
const char *usb_status_short(void) { return !started ? "USB --" : mode == USB_MODE_MSC ? (usb_configured() ? "USB drive" : "USB msc..") : usb_configured() ? (usb_cdc_ready() ? "USB open" : "USB cdc") : "USB .."; }
