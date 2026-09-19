#ifndef USBD_DESC_H
#define USBD_DESC_H
#include "usbd_def.h"
extern USBD_DescriptorsTypeDef CDC_Desc;
void usbd_desc_set_product(uint16_t pid, const char *product, uint8_t dev_class);   // called before USBD_Init when switching class
#endif
