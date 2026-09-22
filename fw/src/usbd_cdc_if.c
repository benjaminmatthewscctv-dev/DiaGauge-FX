// CDC interface for the DiaGauge FX: a receive ring the app drains (with NAK flow control when it fills) and a
// blocking-with-timeout writer.
#include "usbd_cdc_if.h"

#define APP_RX_SIZE (256u * 1024u)   // in SDRAM: a whole video frame (or more) can arrive while the previous one decodes
#define APP_TX_SIZE 2048

static uint8_t rx_ep_buf[CDC_DATA_FS_MAX_PACKET_SIZE];
static uint8_t tx_buf[APP_TX_SIZE];
#define rx_ring ((volatile uint8_t *)(0xC0000000u + 26u * 1024u * 1024u))   // SDRAM +26 MB (CPU-only access, cache-coherent)
static volatile uint32_t rx_head = 0, rx_tail = 0;
static volatile int port_open = 0, rx_armed = 0, host_dtr = 0;
static volatile int link_reset = 0;   // set by the USB interrupt on (re)configuration, handled by the main loop
static volatile uint32_t rx_stale = 0; // rx_head when the link was reset: everything before it belongs to the previous host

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
  USBD_CDC_SetRxBuffer(&hUsbDevice, rx_ep_buf);
  rx_armed = USBD_CDC_ReceivePacket(&hUsbDevice) == USBD_OK;   // fails between a bus reset and SET_CONFIGURATION: stays unarmed
}

static int8_t CDC_Init(void) {
  USBD_CDC_SetTxBuffer(&hUsbDevice, tx_buf, 0);
  // REQUIRED: the CDC class clears RxBuffer just before calling this and fails SET_CONFIGURATION (USBD_EMEM -> the host
  // sees a stalled request, the port never configures, Android cannot claim it) unless a receive buffer is set here. The
  // class then arms the OUT endpoint itself, hence rx_armed = 1.
  USBD_CDC_SetRxBuffer(&hUsbDevice, rx_ep_buf);
  rx_armed = 1;
  // The main loop may be half-way through reading the ring, so the ring indices are not touched here: usb_cdc_take_reset()
  // drops the old link's bytes there and lets the caller abandon whatever transfer the old link was in the middle of.
  rx_stale = rx_head; link_reset = 1;
  return USBD_OK;
}
static int8_t CDC_DeInit(void) { port_open = 0; host_dtr = 0; rx_armed = 0; rx_stale = rx_head; link_reset = 1; return USBD_OK; }

int usb_cdc_take_reset(void) {
  if (!link_reset) return 0;
  __disable_irq();
  link_reset = 0;
  // skip the previous link's leftovers, keep anything the new host has already sent (unless the reader is already past them)
  uint32_t avail = (rx_head + APP_RX_SIZE - rx_tail) % APP_RX_SIZE, stale = (rx_stale + APP_RX_SIZE - rx_tail) % APP_RX_SIZE;
  if (stale <= avail) rx_tail = rx_stale;
  rx_arm();                                  // no-op while armed
  __enable_irq();
  return 1;
}
void usb_cdc_request_reset(void) { __disable_irq(); rx_stale = rx_head; link_reset = 1; __enable_irq(); }

static int8_t CDC_Control(uint8_t cmd, uint8_t *pbuf, uint16_t length) {
  (void)pbuf; (void)length;
  switch (cmd) {
    case CDC_SET_CONTROL_LINE_STATE:
      // Output is enabled on any line-state set (some hosts never raise DTR). DTR itself (bit 0 of wValue - the class passes
      // the setup request as pbuf) says whether a program has the port open: the app, deckd and deck.py all raise it, a
      // charger never enumerates, a PC with nothing open leaves it low. The WiFi link board follows it (usb_cdc_host_open).
      port_open = 1;
      host_dtr = (((USBD_SetupReqTypedef *)pbuf)->wValue & 1u) != 0;
      break;
    default: break;
  }
  return USBD_OK;
}

static int8_t CDC_Receive(uint8_t *buf, uint32_t *len) {
  uint32_t n = *len;
  uint32_t free = rx_free(); if (n > free) n = free;                 // (never happens: the endpoint is only armed with room for it)
  uint32_t head = rx_head, first = APP_RX_SIZE - head; if (first > n) first = n;
  memcpy((void *)(rx_ring + head), buf, first);                      // block copies: far fewer SDRAM transactions than byte writes
  if (n > first) memcpy((void *)rx_ring, buf + first, n - first);
  rx_head = (head + n) % APP_RX_SIZE;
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

// Bulk drain for the binary modes (frames, uploads, firmware): copies up to max bytes, returns how many
uint32_t usb_cdc_read_block(uint8_t *dst, uint32_t max) {
  uint32_t head = rx_head, tail = rx_tail;
  uint32_t avail = (head + APP_RX_SIZE - tail) % APP_RX_SIZE; if (avail > max) avail = max;
  if (!avail) return 0;
  uint32_t first = APP_RX_SIZE - tail; if (first > avail) first = avail;
  memcpy(dst, (const void *)(rx_ring + tail), first);
  if (avail > first) memcpy(dst + first, (const void *)rx_ring, avail - first);
  rx_tail = (tail + avail) % APP_RX_SIZE;
  if (!rx_armed) { __disable_irq(); rx_arm(); __enable_irq(); }
  return avail;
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

// A program on the USB host has the serial port open right now: configured (not suspended - an unplugged cable shows up
// as a suspend, there is no VBUS sensing) and DTR raised.
int usb_cdc_host_open(void) {
  return host_dtr && hUsbDevice.dev_state == USBD_STATE_CONFIGURED;
}
