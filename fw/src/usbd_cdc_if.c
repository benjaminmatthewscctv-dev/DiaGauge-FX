// CDC interface for the DiaGauge FX: a receive ring the app drains (with NAK flow control when it fills) and a
// blocking-with-timeout writer.
#include "usbd_cdc_if.h"

#define APP_RX_SIZE 16384   // keeps all static data inside the 128 KB DTCM; 64 KB here crashed at boot (unexplained)
#define APP_TX_SIZE 2048

static uint8_t rx_ep_buf[CDC_DATA_FS_MAX_PACKET_SIZE];
static uint8_t tx_buf[APP_TX_SIZE];
static volatile uint8_t rx_ring[APP_RX_SIZE];
static volatile uint32_t rx_head = 0, rx_tail = 0;
static volatile int port_open = 0, rx_armed = 0;

extern USBD_HandleTypeDef hUsbDevice;

static int8_t CDC_Init(void);
static int8_t CDC_DeInit(void);
static int8_t CDC_Control(uint8_t cmd, uint8_t *pbuf, uint16_t length);
static int8_t CDC_Receive(uint8_t *pbuf, uint32_t *Len);

USBD_CDC_ItfTypeDef USBD_Interface_fops_FS = { CDC_Init, CDC_DeInit, CDC_Control, CDC_Receive };

static uint32_t rx_free(void) { return (rx_tail + APP_RX_SIZE - rx_head - 1) % APP_RX_SIZE; }

// Re-arm the OUT endpoint only when a full packet fits: otherwise the host is NAKed (hardware flow control)
static void rx_arm(void) {
  if (rx_armed || rx_free() < 2 * CDC_DATA_FS_MAX_PACKET_SIZE) return;
  rx_armed = 1;
  USBD_CDC_SetRxBuffer(&hUsbDevice, rx_ep_buf);
  USBD_CDC_ReceivePacket(&hUsbDevice);
}

static int8_t CDC_Init(void) {
  USBD_CDC_SetTxBuffer(&hUsbDevice, tx_buf, 0);
  rx_armed = 0; rx_head = rx_tail = 0;
  rx_arm();
  return USBD_OK;
}
static int8_t CDC_DeInit(void) { port_open = 0; rx_armed = 0; return USBD_OK; }

static int8_t CDC_Control(uint8_t cmd, uint8_t *pbuf, uint16_t length) {
  (void)pbuf; (void)length;
  switch (cmd) {
    case CDC_SET_CONTROL_LINE_STATE:
      // bit0 of wValue is DTR; a terminal opening the port sets it. We just mark the port live on any line-state set.
      port_open = 1;
      break;
    default: break;
  }
  return USBD_OK;
}

static int8_t CDC_Receive(uint8_t *buf, uint32_t *len) {
  uint32_t n = *len;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t next = (rx_head + 1) % APP_RX_SIZE;
    if (next != rx_tail) { rx_ring[rx_head] = buf[i]; rx_head = next; }
  }
  rx_armed = 0;
  rx_arm();                         // stays un-armed (host NAKed) while the ring is nearly full
  return USBD_OK;
}

int usb_cdc_read(uint8_t *ch) {
  if (rx_tail == rx_head) return 0;
  *ch = rx_ring[rx_tail]; rx_tail = (rx_tail + 1) % APP_RX_SIZE;
  if (!rx_armed) { __disable_irq(); rx_arm(); __enable_irq(); }   // space freed: let the host continue
  return 1;
}
int usb_cdc_ready(void) {
  return port_open && hUsbDevice.dev_state == USBD_STATE_CONFIGURED;
}

int usb_cdc_write(const uint8_t *data, uint32_t len) {
  if (!usb_cdc_ready()) return 0;
  USBD_CDC_HandleTypeDef *h = (USBD_CDC_HandleTypeDef *)hUsbDevice.pClassData;
  if (!h) return 0;
  uint32_t sent = 0;
  while (sent < len) {
    uint32_t chunk = len - sent; if (chunk > APP_TX_SIZE) chunk = APP_TX_SIZE;
    uint32_t t0 = HAL_GetTick();
    while (h->TxState != 0) { if (HAL_GetTick() - t0 > 20) return sent; }   // wait for the previous packet, bounded
    memcpy(tx_buf, data + sent, chunk);
    USBD_CDC_SetTxBuffer(&hUsbDevice, tx_buf, chunk);
    if (USBD_CDC_TransmitPacket(&hUsbDevice) != USBD_OK) return sent;
    sent += chunk;
  }
  return sent;
}
