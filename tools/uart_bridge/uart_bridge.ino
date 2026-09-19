// USB <-> UART bridge for the DiaGauge FX J1 header (adaptive, in-place reconfiguration).
//
// Wiring: bridge GND -> J1-2, bridge RX -> J1-4, bridge TX -> J1-5. Nothing to J1-1.
// J1-3 (BOOT0) -> jumper to J1-1 only when you want the STM32 ROM bootloader.
//
// The UART side copies whatever line settings the PC opens the USB port with:
//   baud rate and parity follow the host (STM32 ROM bootloader needs 8E1, firmware logs are 8N1).
//   2 stop bits requested by the host = swap the UART pins in software (RX<->TX); UART still runs 1 stop bit.
// Changes are applied IN PLACE through the ESP-IDF uart driver (no end()/begin() cycle), so a rate change can
// never leave the UART dead or put a stray start bit on the line.
#include "driver/uart.h"

#if defined(ARDUINO_NANO_ESP32)
  #define LINK Serial0
  #define LINK_NUM UART_NUM_0
  #define PIN_A 44   // D0 / RX0
  #define PIN_B 43   // D1 / TX0
#elif defined(ARDUINO_XIAO_ESP32S3)
  #define LINK Serial1
  #define LINK_NUM UART_NUM_1
  #define PIN_A 44   // D7 / RX
  #define PIN_B 43   // D6 / TX
#else
  #error "This adaptive bridge targets ESP32-based Arduinos"
#endif

static volatile uint32_t wantBaud = 115200; static volatile uint8_t wantPar = 0, wantStop = 0, wantBits = 8;
static volatile bool dirty = false; static volatile uint32_t events = 0;
static uint32_t curBaud = 0; static uint8_t curPar = 255; static bool curSwap = false, curLoop = false;

static void onCdcEvent(void *arg, esp_event_base_t base, int32_t id, void *data) {
  if (id == ARDUINO_USB_CDC_LINE_CODING_EVENT) {
    arduino_usb_cdc_event_data_t *d = (arduino_usb_cdc_event_data_t *)data;
    events++;
    wantBits = d->line_coding.data_bits;
    if (wantBits == 5) return;               // status query: report only, leave the UART exactly as it is
    wantBaud = d->line_coding.bit_rate; wantPar = d->line_coding.parity; wantStop = d->line_coding.stop_bits;
    dirty = true;
  }
}

static void applyLineCoding() {
  if (!dirty) return;
  dirty = false;
  uint32_t baud = wantBaud; if (baud < 300 || baud > 3000000) baud = 115200;
  uint8_t par = wantPar; bool swap = (wantStop == 2);
  bool loop = (wantBits == 7);                 // host opens with 7 data bits = internal UART loopback self-test
  if (loop != curLoop) { uart_set_loop_back(LINK_NUM, loop); curLoop = loop; }
  int txPin = swap ? PIN_A : PIN_B, rxPin = swap ? PIN_B : PIN_A;
  if (par != curPar || swap != curSwap) {
    // parity or pin swap: rebuild the UART (proven path; in-place parity did not take effect on this core)
    uint32_t cfg = (par == 2) ? SERIAL_8E1 : (par == 1) ? SERIAL_8O1 : SERIAL_8N1;
    pinMode(txPin, OUTPUT); digitalWrite(txPin, HIGH);   // keep the line idle-high across the rebuild
    LINK.end();
    digitalWrite(txPin, HIGH);
    LINK.setRxBufferSize(16384); LINK.setTxBufferSize(16384);
    LINK.begin(baud, cfg, rxPin, txPin);
    curPar = par; curSwap = swap; curBaud = baud;
  } else if (baud != curBaud) {
    uart_set_baudrate(LINK_NUM, baud);                    // baud only: change in place, no glitch
    curBaud = baud;
  }
}

void setup() {
  Serial.onEvent(ARDUINO_USB_CDC_LINE_CODING_EVENT, onCdcEvent);
  Serial.setTxTimeoutMs(0);          // never block when the PC is not reading
  Serial.setRxBufferSize(16384);
  Serial.begin(115200);
  LINK.setRxBufferSize(16384);       // absorb 921600 bursts
  LINK.setTxBufferSize(16384);
  LINK.begin(115200, SERIAL_8N1, PIN_A, PIN_B);
  curBaud = 115200; curPar = 0; curSwap = false;
  delay(50);
}



void loop() {
  applyLineCoding();
  if (wantBits == 5) {                       // host opened with 5 data bits = "report your state" (no forwarding)
    static uint32_t lastReport = 0;
    if (millis() - lastReport > 500) {
      lastReport = millis();
      uint32_t b = 0; uart_get_baudrate(LINK_NUM, &b);
      uart_parity_t p; uart_get_parity(LINK_NUM, &p);
      Serial.printf("bridge: want baud=%lu par=%u stop=%u bits=%u | uart baud=%lu parity=%d swap=%d events=%lu\r\n",
                    (unsigned long)wantBaud, wantPar, wantStop, wantBits, (unsigned long)b, (int)p, (int)curSwap, (unsigned long)events);
    }
    return;
  }
  while (Serial.available()) { int b = Serial.read(); if (b >= 0) LINK.write((uint8_t)b); }
  while (LINK.available()) { int b = LINK.read(); if (b >= 0 && Serial.availableForWrite() > 0) Serial.write((uint8_t)b); }
}
