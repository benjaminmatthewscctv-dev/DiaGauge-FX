// Independent touch-controller probe for the DiaGauge FX panel, run on the Arduino Nano ESP32.
// Wiring to the mainboard's J4 (touch flex connector) while the gauge is powered and its firmware has released the bus
// (send  ESC _ Wx ESC \  to the gauge first):
//   Nano GND  -> J4 pin 6 (GND)          Nano A4 (SDA) -> J4 pin 3 (SDA)          Nano A5 (SCL) -> J4 pin 2 (SCL)
//   optional: Nano D2 -> J4 pin 5 (INT, read only)   Nano D3 -> J4 pin 4 (RESET: driven low for 20 ms at start, then released as input)
// Serial monitor at 115200. Adapted from the "5-inch Salvaged Touch Display Bring-Up" notes (Sitronix ST1633, address 0x55).
#include <Wire.h>

#define ST_ADDR 0x55
#define PIN_INT 2
#define PIN_RST 3
#define MAX_FINGERS 5

static bool readReg(uint8_t reg, uint8_t *buf, size_t len) {
  Wire.beginTransmission(ST_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)ST_ADDR, (int)len) != (int)len) return false;
  for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

static void scan() {
  int n = 0;
  Serial.print("I2C scan:");
  for (uint8_t a = 0x03; a < 0x78; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { Serial.printf(" 0x%02X", a); n++; }
  }
  Serial.printf("  (%d device%s)\n", n, n == 1 ? "" : "s");
}

static uint16_t maxX, maxY;

void setup() {
  Serial.begin(115200);
  delay(500);
  pinMode(PIN_INT, INPUT_PULLUP);
  // Phase 1 (90 s): pure listener, no I2C traffic of our own. The gauge wiggles PB8 (SCL), PB9 (SDA), PC2 (INT) in turn and
  // the edge counts show which Nano wire sits on which panel net.
  pinMode(A4, INPUT_PULLUP); pinMode(A5, INPUT_PULLUP); pinMode(PIN_RST, INPUT_PULLUP);
  Serial.println("wiring monitor: 90 s of edge counting, no bus traffic");
  uint32_t t_end = millis() + 90000, last = millis(); uint32_t e[4] = {0, 0, 0, 0}; int lv[4] = {-1, -1, -1, -1};
  while ((int32_t)(millis() - t_end) < 0) {
    int now[4] = { digitalRead(A5), digitalRead(A4), digitalRead(PIN_INT), digitalRead(PIN_RST) };
    for (int i = 0; i < 4; i++) { if (lv[i] >= 0 && now[i] != lv[i]) e[i]++; lv[i] = now[i]; }
    if (millis() - last >= 5000) { last = millis(); Serial.printf("edges/5s: SCL(A5)=%lu SDA(A4)=%lu INT(D2)=%lu RST(D3)=%lu   levels %d %d %d %d\n", e[0], e[1], e[2], e[3], now[0], now[1], now[2], now[3]); e[0] = e[1] = e[2] = e[3] = 0; }
    delay(2);
  }
  Serial.println("monitor done; starting the I2C probe");
  pinMode(PIN_RST, OUTPUT);
  digitalWrite(PIN_RST, LOW);            // proper reset pulse: low >= 10 ms, release, wait for firmware boot
  delay(20);
  pinMode(PIN_RST, INPUT_PULLUP);        // release (the board's own pull-up holds it high)
  delay(200);
  Wire.begin();                          // Nano ESP32: SDA = A4, SCL = A5
  Wire.setClock(100000);
  Serial.println("DiaGauge touch probe (Nano ESP32)");
  Serial.printf("levels after reset: INT=%d RST=%d\n", digitalRead(PIN_INT), digitalRead(PIN_RST));
  scan();
  uint8_t r[8] = {0};
  if (!readReg(0x00, r, 7)) { Serial.println("No response at 0x55."); return; }
  maxX = ((r[4] & 0x70) << 4) | r[5];
  maxY = ((r[4] & 0x07) << 8) | r[6];
  Serial.printf("ST16xx at 0x55: fw ver %02X status %02X ctrl %02X, touch resolution %u x %u\n", r[0], r[1], r[2], maxX, maxY);
}

// Edge counting on the raw pins: with the gauge wiggling one line at 0.5 Hz, the wire on that net shows ~5 edges per 5 s
static uint32_t edges[4]; static int last_lv[4] = {-1, -1, -1, -1};
static void count_edges() {
  int lv[4] = { digitalRead(A5), digitalRead(A4), digitalRead(PIN_INT), digitalRead(PIN_RST) };
  for (int i = 0; i < 4; i++) { if (last_lv[i] >= 0 && lv[i] != last_lv[i]) edges[i]++; last_lv[i] = lv[i]; }
}

void loop() {
  static uint32_t last_scan = 0, last_edge_report = 0;
  uint8_t b[MAX_FINGERS * 4];
  count_edges();
  if (millis() - last_edge_report > 5000) {
    last_edge_report = millis();
    Serial.printf("edges in 5 s: SCL(A5)=%lu SDA(A4)=%lu INT(D2)=%lu RST(D3)=%lu\n", edges[0], edges[1], edges[2], edges[3]);
    edges[0] = edges[1] = edges[2] = edges[3] = 0;
  }
  if (readReg(0x12, b, sizeof(b))) {
    for (int i = 0; i < MAX_FINGERS; i++) {
      uint8_t *f = &b[i * 4];
      if (f[0] & 0x80) {
        uint16_t x = ((f[0] & 0x70) << 4) | f[1];
        uint16_t y = ((f[0] & 0x07) << 8) | f[2];
        Serial.printf("F%d: %u, %u   INT=%d\n", i, x, y, digitalRead(PIN_INT));
      }
    }
  } else if (millis() - last_scan > 3000) {
    last_scan = millis(); scan();
    // raw pin levels: with the gauge wiggling PB8 (SCL) or PB9 (SDA) these must follow, proving the wires make contact
    Serial.printf("levels: SCL(A5)=%d SDA(A4)=%d INT(D2)=%d RST(D3)=%d\n", digitalRead(A5), digitalRead(A4), digitalRead(PIN_INT), digitalRead(PIN_RST));
  }
  delay(20);
}
