// Native USB for the DiaGauge FX: CDC serial console by default, or a mass-storage view of the microSD card.
#ifndef USB_DEVICE_H
#define USB_DEVICE_H
#include <stdint.h>
enum { USB_MODE_CDC = 0, USB_MODE_MSC = 1 };
void MX_USB_DEVICE_Init(void);          // starts in the mode saved in settings (CDC unless usb_msc is set)
int  usb_set_mode(int mode);            // re-enumerates; MSC unmounts the SD from FatFs, CDC remounts it
int  usb_mode(void);
int  usb_configured(void);              // host finished enumeration
const char *usb_status_text(void);
const char *usb_status_short(void);
#endif
