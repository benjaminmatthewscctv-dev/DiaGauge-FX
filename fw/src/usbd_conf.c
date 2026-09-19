// PCD<->USBD glue and the OTG_HS (embedded FS PHY) low-level setup for the DiaGauge FX.
#include "usbd_core.h"
#include "usbd_def.h"

PCD_HandleTypeDef hpcd_USB_OTG_HS;

// ---- tiny static allocator for the one class handle
static uint32_t mem_pool[(12 * 1024) / 4];   // fits the CDC handle or the MSC BOT handle (8 KB media packet)
static uint32_t mem_used = 0;
void *usbd_static_malloc(uint32_t size) {
  uint32_t words = (size + 3) / 4;
  if (mem_used + words > (sizeof mem_pool / 4)) return 0;
  void *p = &mem_pool[mem_used]; mem_used += words; return p;
}
void usbd_static_free(void *p) { (void)p; mem_used = 0; }

// ---- HAL MSP: clocks, GPIO PB14/PB15 (AF12), NVIC
void HAL_PCD_MspInit(PCD_HandleTypeDef *hpcd) {
  GPIO_InitTypeDef g = {0};
  if (hpcd->Instance != USB_OTG_HS) return;
  __HAL_RCC_GPIOB_CLK_ENABLE();
  g.Pin = GPIO_PIN_14 | GPIO_PIN_15;             // DM / DP
  g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH; g.Alternate = GPIO_AF12_OTG_HS_FS;
  HAL_GPIO_Init(GPIOB, &g);
  __HAL_RCC_USB_OTG_HS_CLK_ENABLE();             // core clock; ULPI clock deliberately left off (embedded PHY)
  HAL_NVIC_SetPriority(OTG_HS_IRQn, 6, 0);
  HAL_NVIC_EnableIRQ(OTG_HS_IRQn);
}
void HAL_PCD_MspDeInit(PCD_HandleTypeDef *hpcd) {
  if (hpcd->Instance != USB_OTG_HS) return;
  __HAL_RCC_USB_OTG_HS_CLK_DISABLE();
  HAL_GPIO_DeInit(GPIOB, GPIO_PIN_14 | GPIO_PIN_15);
  HAL_NVIC_DisableIRQ(OTG_HS_IRQn);
}

void OTG_HS_IRQHandler(void) { HAL_PCD_IRQHandler(&hpcd_USB_OTG_HS); }

// ---- PCD events -> USBD core
void HAL_PCD_SetupStageCallback(PCD_HandleTypeDef *h) { USBD_LL_SetupStage((USBD_HandleTypeDef *)h->pData, (uint8_t *)h->Setup); }
void HAL_PCD_DataOutStageCallback(PCD_HandleTypeDef *h, uint8_t ep) { USBD_LL_DataOutStage((USBD_HandleTypeDef *)h->pData, ep, h->OUT_ep[ep].xfer_buff); }
void HAL_PCD_DataInStageCallback(PCD_HandleTypeDef *h, uint8_t ep) { USBD_LL_DataInStage((USBD_HandleTypeDef *)h->pData, ep, h->IN_ep[ep].xfer_buff); }
void HAL_PCD_SOFCallback(PCD_HandleTypeDef *h) { USBD_LL_SOF((USBD_HandleTypeDef *)h->pData); }
void HAL_PCD_ResetCallback(PCD_HandleTypeDef *h) {
  USBD_LL_SetSpeed((USBD_HandleTypeDef *)h->pData, USBD_SPEED_FULL);
  USBD_LL_Reset((USBD_HandleTypeDef *)h->pData);
}
void HAL_PCD_SuspendCallback(PCD_HandleTypeDef *h) { USBD_LL_Suspend((USBD_HandleTypeDef *)h->pData); }
void HAL_PCD_ResumeCallback(PCD_HandleTypeDef *h) { USBD_LL_Resume((USBD_HandleTypeDef *)h->pData); }
void HAL_PCD_ISOOUTIncompleteCallback(PCD_HandleTypeDef *h, uint8_t ep) { USBD_LL_IsoOUTIncomplete((USBD_HandleTypeDef *)h->pData, ep); }
void HAL_PCD_ISOINIncompleteCallback(PCD_HandleTypeDef *h, uint8_t ep) { USBD_LL_IsoINIncomplete((USBD_HandleTypeDef *)h->pData, ep); }
void HAL_PCD_ConnectCallback(PCD_HandleTypeDef *h) { USBD_LL_DevConnected((USBD_HandleTypeDef *)h->pData); }
void HAL_PCD_DisconnectCallback(PCD_HandleTypeDef *h) { USBD_LL_DevDisconnected((USBD_HandleTypeDef *)h->pData); }

// ---- USBD LL layer -> PCD
USBD_StatusTypeDef USBD_LL_Init(USBD_HandleTypeDef *pdev) {
  hpcd_USB_OTG_HS.pData = pdev; pdev->pData = &hpcd_USB_OTG_HS;
  hpcd_USB_OTG_HS.Instance = USB_OTG_HS;
  hpcd_USB_OTG_HS.Init.dev_endpoints = 9;
  hpcd_USB_OTG_HS.Init.speed = PCD_SPEED_FULL;
  hpcd_USB_OTG_HS.Init.dma_enable = DISABLE;
  hpcd_USB_OTG_HS.Init.phy_itface = USB_OTG_EMBEDDED_PHY;    // internal FS PHY on the HS core
  hpcd_USB_OTG_HS.Init.Sof_enable = DISABLE;
  hpcd_USB_OTG_HS.Init.low_power_enable = DISABLE;
  hpcd_USB_OTG_HS.Init.lpm_enable = DISABLE;
  hpcd_USB_OTG_HS.Init.vbus_sensing_enable = DISABLE;
  hpcd_USB_OTG_HS.Init.use_dedicated_ep1 = DISABLE;
  if (HAL_PCD_Init(&hpcd_USB_OTG_HS) != HAL_OK) return USBD_FAIL;
  // OTG_HS has 4 KB (1024 words) of FIFO RAM
  HAL_PCDEx_SetRxFiFo(&hpcd_USB_OTG_HS, 0x200);
  HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_HS, 0, 0x80);   // EP0
  HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_HS, 1, 0x174);  // CDC data IN
  HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_HS, 2, 0x40);   // CDC cmd IN
  return USBD_OK;
}
USBD_StatusTypeDef USBD_LL_DeInit(USBD_HandleTypeDef *pdev) { HAL_PCD_DeInit(pdev->pData); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_Start(USBD_HandleTypeDef *pdev) { HAL_PCD_Start(pdev->pData); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_Stop(USBD_HandleTypeDef *pdev) { HAL_PCD_Stop(pdev->pData); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_OpenEP(USBD_HandleTypeDef *pdev, uint8_t ep, uint8_t type, uint16_t mps) { HAL_PCD_EP_Open(pdev->pData, ep, mps, type); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_CloseEP(USBD_HandleTypeDef *pdev, uint8_t ep) { HAL_PCD_EP_Close(pdev->pData, ep); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_FlushEP(USBD_HandleTypeDef *pdev, uint8_t ep) { HAL_PCD_EP_Flush(pdev->pData, ep); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_StallEP(USBD_HandleTypeDef *pdev, uint8_t ep) { HAL_PCD_EP_SetStall(pdev->pData, ep); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_ClearStallEP(USBD_HandleTypeDef *pdev, uint8_t ep) { HAL_PCD_EP_ClrStall(pdev->pData, ep); return USBD_OK; }
uint8_t USBD_LL_IsStallEP(USBD_HandleTypeDef *pdev, uint8_t ep) {
  PCD_HandleTypeDef *h = pdev->pData;
  return (ep & 0x80) ? h->IN_ep[ep & 0x7F].is_stall : h->OUT_ep[ep & 0x7F].is_stall;
}
USBD_StatusTypeDef USBD_LL_SetUSBAddress(USBD_HandleTypeDef *pdev, uint8_t addr) { HAL_PCD_SetAddress(pdev->pData, addr); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_Transmit(USBD_HandleTypeDef *pdev, uint8_t ep, uint8_t *buf, uint32_t size) { HAL_PCD_EP_Transmit(pdev->pData, ep, buf, size); return USBD_OK; }
USBD_StatusTypeDef USBD_LL_PrepareReceive(USBD_HandleTypeDef *pdev, uint8_t ep, uint8_t *buf, uint32_t size) { HAL_PCD_EP_Receive(pdev->pData, ep, buf, size); return USBD_OK; }
uint32_t USBD_LL_GetRxDataSize(USBD_HandleTypeDef *pdev, uint8_t ep) { return HAL_PCD_EP_GetRxCount(pdev->pData, ep); }
