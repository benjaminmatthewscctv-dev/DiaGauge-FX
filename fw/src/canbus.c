// CAN1 driver for the DiaGauge FX: interrupt-driven receive into a 16-frame ring, per-second rate, optional transmit.
// Bit timing: APB1 = 50 MHz, 10 time quanta per bit (SJW 1, BS1 7, BS2 2) so prescaler = 5000 / kbps.
#include "canbus.h"
#include <stdio.h>
#include <string.h>

static CAN_HandleTypeDef hcan;
static int up = 0, silent = 1;
static uint32_t bitrate = 0;
static volatile uint32_t rx_count = 0, err_count = 0, rate = 0, rate_acc = 0, rate_t0 = 0;
#define RING 16
static can_frame_t ring[RING];
static volatile uint32_t ring_head = 0;

void CAN1_RX0_IRQHandler(void) { HAL_CAN_IRQHandler(&hcan); }
void CAN1_SCE_IRQHandler(void) { HAL_CAN_IRQHandler(&hcan); }

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *h) {
  CAN_RxHeaderTypeDef hd; uint8_t d[8];
  if (HAL_CAN_GetRxMessage(h, CAN_RX_FIFO0, &hd, d) != HAL_OK) return;
  can_frame_t *f = &ring[ring_head % RING];
  f->ext = hd.IDE == CAN_ID_EXT; f->id = f->ext ? hd.ExtId : hd.StdId; f->len = (uint8_t)hd.DLC; memcpy(f->data, d, 8); f->tick = HAL_GetTick();
  ring_head++; rx_count++;
  uint32_t now = HAL_GetTick();
  if (now - rate_t0 >= 1000) { rate = rate_acc; rate_acc = 0; rate_t0 = now; }
  rate_acc++;
}
void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *h) { (void)h; err_count++; }

int can_init(uint32_t kbps, int normal_mode) {
  if (kbps == 0 || 5000 % kbps != 0 || 5000 / kbps > 1024) return -1;
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_CAN1_CLK_ENABLE();
  g.Pin = GPIO_PIN_11 | GPIO_PIN_12; g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_PULLUP; g.Speed = GPIO_SPEED_FREQ_HIGH; g.Alternate = GPIO_AF9_CAN1;
  HAL_GPIO_Init(GPIOA, &g);
  if (up) { HAL_CAN_Stop(&hcan); HAL_CAN_DeInit(&hcan); up = 0; }
  hcan.Instance = CAN1;
  hcan.Init.Prescaler = 5000 / kbps;
  hcan.Init.Mode = normal_mode ? CAN_MODE_NORMAL : CAN_MODE_SILENT;
  hcan.Init.SyncJumpWidth = CAN_SJW_1TQ; hcan.Init.TimeSeg1 = CAN_BS1_7TQ; hcan.Init.TimeSeg2 = CAN_BS2_2TQ;
  hcan.Init.TimeTriggeredMode = DISABLE; hcan.Init.AutoBusOff = ENABLE; hcan.Init.AutoWakeUp = ENABLE;
  hcan.Init.AutoRetransmission = normal_mode ? ENABLE : DISABLE; hcan.Init.ReceiveFifoLocked = DISABLE; hcan.Init.TransmitFifoPriority = DISABLE;
  if (HAL_CAN_Init(&hcan) != HAL_OK) return -2;
  CAN_FilterTypeDef f = {0};                 // accept everything into FIFO 0
  f.FilterBank = 0; f.FilterMode = CAN_FILTERMODE_IDMASK; f.FilterScale = CAN_FILTERSCALE_32BIT;
  f.FilterIdHigh = 0; f.FilterIdLow = 0; f.FilterMaskIdHigh = 0; f.FilterMaskIdLow = 0;
  f.FilterFIFOAssignment = CAN_RX_FIFO0; f.FilterActivation = ENABLE; f.SlaveStartFilterBank = 14;
  if (HAL_CAN_ConfigFilter(&hcan, &f) != HAL_OK) return -3;
  if (HAL_CAN_Start(&hcan) != HAL_OK) return -4;
  HAL_CAN_ActivateNotification(&hcan, CAN_IT_RX_FIFO0_MSG_PENDING | CAN_IT_ERROR | CAN_IT_BUSOFF);
  HAL_NVIC_SetPriority(CAN1_RX0_IRQn, 7, 0); HAL_NVIC_EnableIRQ(CAN1_RX0_IRQn);
  HAL_NVIC_SetPriority(CAN1_SCE_IRQn, 7, 0); HAL_NVIC_EnableIRQ(CAN1_SCE_IRQn);
  up = 1; silent = !normal_mode; bitrate = kbps; rate_t0 = HAL_GetTick();
  return 0;
}
void can_stop(void) { if (up) { HAL_CAN_Stop(&hcan); HAL_CAN_DeInit(&hcan); up = 0; } }
int can_up(void) { return up; }
uint32_t can_rx_count(void) { return rx_count; }
uint32_t can_rx_rate(void) { return (HAL_GetTick() - rate_t0 > 2000) ? 0 : rate; }
uint32_t can_err_count(void) { return err_count; }
uint32_t can_bitrate(void) { return bitrate; }
int can_is_silent(void) { return silent; }
void can_reset_stats(void) { rx_count = 0; err_count = 0; rate = 0; rate_acc = 0; ring_head = 0; }

int can_send(uint32_t id, int ext, const uint8_t *data, uint8_t len) {
  if (!up) return -1;
  if (silent) return -2;                   // listen-only: refuse to drive the bus
  CAN_TxHeaderTypeDef h = {0}; uint32_t mb;
  h.IDE = ext ? CAN_ID_EXT : CAN_ID_STD; h.ExtId = ext ? id : 0; h.StdId = ext ? 0 : (id & 0x7FF); h.RTR = CAN_RTR_DATA; h.DLC = len > 8 ? 8 : len;
  return HAL_CAN_AddTxMessage(&hcan, &h, (uint8_t *)data, &mb) == HAL_OK ? 0 : -3;
}

int can_last(int back, can_frame_t *out) {
  if (back < 0 || back >= RING || (uint32_t)back >= ring_head) return -1;
  *out = ring[(ring_head - 1 - (uint32_t)back) % RING];
  return 0;
}
int can_autodetect(can_detect_t *out, uint32_t window_ms) {
  static const uint32_t RATES[] = { 500, 250, 125, 1000, 100, 50 };
  memset(out, 0, sizeof *out);
  uint32_t best = 0, best_frames = 0, best_errs = 0;
  for (unsigned i = 0; i < sizeof RATES / sizeof RATES[0]; i++) {
    if (can_init(RATES[i], 0) != 0) continue;              // silent: PA12 is never driven
    can_reset_stats();
    HAL_Delay(window_ms);
    uint32_t fr = can_rx_count(), er = can_err_count();
    if (fr > best_frames && fr >= 3 * er) { best = RATES[i]; best_frames = fr; best_errs = er; }
  }
  if (!best) { can_stop(); return -1; }
  can_init(best, 0); can_reset_stats();
  uint32_t t0 = HAL_GetTick();
  while (HAL_GetTick() - t0 < 500) {                       // collect the distinct ids on the bus
    for (int b = 0; b < RING; b++) {
      can_frame_t f; if (can_last(b, &f)) break;
      int dup = 0; for (int k = 0; k < out->nids; k++) if (out->ids[k] == f.id) dup = 1;
      if (!dup && out->nids < 12) out->ids[out->nids++] = f.id;
    }
    HAL_Delay(5);
  }
  out->kbps = best; out->frames = best_frames; out->errs = best_errs;
  out->fps = can_rx_count() * 2;                            // frames in the 500 ms sample
  return 0;
}

uint32_t can_rx_seq(void) { return ring_head; }
int can_at(uint32_t seq, can_frame_t *out) {
  uint32_t head = ring_head;
  if ((int32_t)(head - seq) <= 0 || head - seq > RING) return -1;   // not arrived yet, or already overwritten
  *out = ring[seq % RING];
  if (ring_head - seq > RING) return -1;                            // overwritten while we copied
  return 0;
}

void can_frame_text(const can_frame_t *f, char *out, size_t n) {
  char d[32] = ""; size_t p = 0;
  for (int i = 0; i < f->len && i < 8; i++) p += (size_t)snprintf(d + p, sizeof d - p, "%02X ", f->data[i]);
  if (f->ext) snprintf(out, n, "%08lX [%u] %s", (unsigned long)f->id, f->len, d);
  else snprintf(out, n, "     %03lX [%u] %s", (unsigned long)f->id, f->len, d);
}
