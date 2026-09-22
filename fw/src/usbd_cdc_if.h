#ifndef USBD_CDC_IF_H
#define USBD_CDC_IF_H
#include "usbd_cdc.h"
extern USBD_CDC_ItfTypeDef USBD_Interface_fops_FS;
// app-facing helpers
int  usb_cdc_write(const uint8_t *data, uint32_t len);   // returns bytes queued (0 if busy/not ready)
int  usb_cdc_read(uint8_t *ch);                          // 1 if a byte was available
uint32_t usb_cdc_read_block(uint8_t *dst, uint32_t max); // bulk drain for binary modes; returns bytes copied
int  usb_cdc_take_reset(void);                          // 1 once after the link was (re)configured: the ring was emptied
void usb_cdc_request_reset(void);                       // empty the ring at the next usb_cdc_take_reset()
int  usb_cdc_host_open(void);                           // 1 while a program on the USB host has the port open (DTR)
int  usb_cdc_ready(void);                                // 1 once the host has opened the port
#endif
