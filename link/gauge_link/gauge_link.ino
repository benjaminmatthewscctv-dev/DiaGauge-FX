// gauge_link - the Arduino Nano ESP32 that lives inside the DiaGauge FX display, wired to its J1 header for good.
//
//   Nano GND           -> J1-2 GND
//   Nano D6 (GPIO9)    <- J1-4 display TX            (UART RX; D5 on the first unit was damaged, so D6)
//   Nano D5 (GPIO8)    -> J1-5 display RX            (UART TX; the old solder-bridge damage on D5 was cleared, TX lives here now)
//   Nano D2 (GPIO5)    -> J1-3 BOOT0                 (1 k in series recommended)
//   Nano D3 (GPIO6)    -> SW1's NRST pad             (open drain: only ever pulled low)
//   Nano VIN           <- display 5 V through a Schottky diode (1N5817 / SS14, band towards the Nano)
//   J1-1 (the display's 3.3 V) stays unconnected: its regulator cannot carry WiFi transmit peaks.
//   D0/D1 are avoided on purpose: the ESP32's boot ROM prints its log on D1 at every reset.
//
// What it does
//  - WiFi follows the display's USB port. The display reports on J1 (ESC _ @usb1 / @usb0 ESC \, firmware 1.1+) whether a program
//    on its USB host has the serial port open (DTR). While one does - the Gauge Link app, deckd, deck.py - WiFi is off (or in
//    power save, configurable). A charger, or a USB host with nothing open, leaves WiFi on. No report for 12 s = no host.
//  - USB bridge: plug the Nano into a PC and its port is the display's J1 console. Baud and parity follow the PC. Opening with
//    even parity (the STM32 ROM bootloader's 8E1) raises BOOT0 and resets the display into its bootloader, so tools/bl_session.py
//    works with no jumper and no power-cycling; going back to no parity releases BOOT0 and restarts it normally.
//  - Over WiFi (gauge-link.local): a console bridge on TCP 47820 (first line HELLO,<token>), and an HTTP API on port 80 to update
//    the display (through its own self-update, falling back to the ROM bootloader), recover it from a stored known-good image,
//    reset it, and update this board itself. tools/gauge_link.py drives it.
//  - Bluetooth LE: "Gauge Link", Nordic UART Service (the usual BLE serial profile). The same console as TCP 47820 - first line
//    HELLO,<token>, then bytes both ways. Phones use it with any NUS terminal app (or Gauge Link); it stays on when WiFi is off.
//  - Known-good image: every firmware that the display is seen running after an update here is kept (plus the one before it) on
//    this board's flash. If an update leaves the display silent, the kept one is written back through the bootloader.
//
// Build: tools/build_link.sh (GPIO pin numbering; WiFi and DECK_TOKEN from the deck's shared arduino_secrets.h).
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <FFat.h>
#include <Update.h>
#include <Preferences.h>
#include "driver/uart.h"
#include "esp32-hal-tinyusb.h"
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include "arduino_secrets.h"
#include "types.h"

#if !defined(BOARD_USES_HW_GPIO_NUMBERS)
#error "build with GPIO pin numbering: esp32:esp32:nano_nora:PinNumbers=byGPIONumber (tools/build_link.sh does)"
#endif

#define LINK_VERSION "0.3"
// When no known WiFi joins in time, the Nano becomes its own access point so the phone can reach it in the car with no router.
// The deck token still gates the console; this password only gates joining the AP. Override AP_PASS in arduino_secrets.h to change it.
#define AP_SSID        "DiaGauge"
#ifndef AP_PASS
#define AP_PASS        "diagauge"          // WPA2 needs >= 8 chars
#endif
#define AP_FALLBACK_MS 20000               // try known networks this long before standing up our own AP
#define PIN_RX    9                 // D6 (GPIO9). D5 (GPIO8) was the original plan, but that pin had a solder bridge, so RX stayed on D6
#define PIN_TX    8                 // D5 (GPIO8). Solder bridge cleared; the TX wire is physically here (was GPIO7/D4 in firmware, mismatched)
#define PIN_BOOT0 5
#define PIN_NRST  6
#define LED_R     46                // RGB LED, active low
#define LED_G     0
#define LED_B     45
#define DISP      Serial1
#define DISP_UART UART_NUM_1
#define CONSOLE_PORT 47820
#define IMG_MAX   (1024u * 1024u)
#define APP_MAX   (256u * 1024u)    // the display rewrites sectors 0-4 itself; beyond that is its updater
#define BEAT_TIMEOUT_MS 12000

static const char *const wifiList[][2] = { WIFI_NETWORKS };
static const int WIFI_COUNT = sizeof wifiList / sizeof wifiList[0];

// ---------------------------------------------------------------- log (shown by /status)
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;
static char logLines[24][100]; static int logHead = 0, logCount = 0; static uint32_t noteSeq = 0;   // line n lives at logLines[n % 24]
static void note(const char *fmt, ...) {
  char b[100]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  char t[100]; snprintf(t, sizeof t, "%5lus %s", (unsigned long)(millis() / 1000), b);
  portENTER_CRITICAL(&logMux); strcpy(logLines[logHead], t); logHead = (logHead + 1) % 24; if (logCount < 24) logCount++; noteSeq++; portEXIT_CRITICAL(&logMux);
}

// ---------------------------------------------------------------- state
static volatile Owner owner = OWN_NONE;
static volatile bool hostUsb = false; static volatile uint32_t lastBeat = 0, beats = 0;
static volatile bool bootMode = false;                     // BOOT0 held high for a PC bootloader session
static uint32_t curBaud = 115200; static uint8_t curPar = 0;
static char dispVersion[16] = ""; static int dispCode = 0; static uint32_t dispSeen = 0;
static uint8_t whenUsb = 0;                                // 0 = WiFi off while the USB host has the port, 1 = power save
static Preferences prefs;
static uint8_t *upBuf = NULL, *jobBuf = NULL;              // 1 MB each, PSRAM

static bool hostNow() { return hostUsb && millis() - lastBeat < BEAT_TIMEOUT_MS; }
static const char *ownerName() { static const char *n[] = { "none", "usb", "tcp", "job", "ble" }; return n[owner]; }

static uint32_t crc32(const uint8_t *p, uint32_t n) {
  uint32_t c = 0xFFFFFFFFu;
  while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
  return ~c;
}

// The display's own acceptance rules (iap_check), so a wrong file never reaches it. NULL = fine.
static const char *imageProblem(const uint8_t *img, uint32_t len) {
  if (len < 1024) return "too small to be display firmware";
  if (len > IMG_MAX) return "larger than the display accepts";
  uint32_t sp = img[0] | img[1] << 8 | img[2] << 16 | (uint32_t)img[3] << 24, rv = img[4] | img[5] << 8 | img[6] << 16 | (uint32_t)img[7] << 24;
  if (sp < 0x20000000u || sp > 0x20080000u || rv < 0x08000000u || rv >= 0x08000000u + APP_MAX || !(rv & 1)) return "not firmware for this display";
  return NULL;
}

// ---------------------------------------------------------------- the display's status reports, filtered out of the stream
// ESC _ @<payload> ESC \ is ours; every other byte passes through untouched (an ESC that is not ours is released as soon as the
// next byte shows it, or after 30 ms of silence).
static void onReport(const char *p, int n) {
  if (n == 4 && !memcmp(p, "usb", 3) && (p[3] == '0' || p[3] == '1')) {
    bool h = p[3] == '1';
    if (h != hostUsb) note("display: USB host %s the port", h ? "opened" : "closed");
    hostUsb = h; lastBeat = millis(); beats++;
  }
}
struct Filter {
  uint8_t h[20]; int n = 0; uint32_t t = 0;
  template <typename F> void feed(uint8_t b, F &&out) {
    t = millis();
    if (n == 0) { if (b == 0x1B) h[n++] = b; else out(b); return; }
    if ((n == 1 && b != '_') || (n == 2 && b != '@')) { flush(out); feed(b, out); return; }
    h[n++] = b;
    if (n >= 5 && h[n - 2] == 0x1B && h[n - 1] == '\\') { onReport((const char *)h + 3, n - 5); n = 0; return; }
    if (n == (int)sizeof h) flush(out);
  }
  template <typename F> void idle(F &&out) { if (n && millis() - t > 30) flush(out); }
  template <typename F> void flush(F &&out) { for (int i = 0; i < n; i++) out(h[i]); n = 0; }
};
static Filter pumpFilter, jobFilter;
static volatile uint32_t j1Bytes = 0;                    // everything received from the display on J1, for diagnosis

// ---------------------------------------------------------------- the display's reset and boot pins, and its UART
static void nrstPulse() {
  pinMode(PIN_NRST, OUTPUT); digitalWrite(PIN_NRST, LOW); delay(30);
  pinMode(PIN_NRST, INPUT);                                  // released: the STM32's own pull-up takes it high
}
static void boot0(bool high) { digitalWrite(PIN_BOOT0, high ? HIGH : LOW); }
static void uartConfig(uint32_t baud, uint8_t par) {        // par: 0 none, 2 even (as USB line coding numbers it)
  if (par != curPar) {
    pinMode(PIN_TX, OUTPUT); digitalWrite(PIN_TX, HIGH);     // idle-high across the rebuild: no stray start bit
    DISP.end();
    DISP.setRxBufferSize(16384); DISP.setTxBufferSize(4096);
    DISP.begin(baud, par == 2 ? SERIAL_8E1 : par == 1 ? SERIAL_8O1 : SERIAL_8N1, PIN_RX, PIN_TX);
    curPar = par; curBaud = baud;
  } else if (baud != curBaud) { uart_set_baudrate(DISP_UART, baud); curBaud = baud; }
}
static void apcSend(const char *cmd) { DISP.write(0x1B); DISP.write('_'); DISP.print(cmd); DISP.write(0x1B); DISP.write('\\'); }

// ---------------------------------------------------------------- known-good images on this board's flash
static Stored golden, prevGolden;
static void loadInfo(const char *path, Stored &s) {
  s = Stored(); File f = FFat.open(path, "r"); if (!f) return;
  String l = f.readStringUntil('\n'); f.close();
  s.present = sscanf(l.c_str(), "size=%lu crc=%lx code=%d version=%15s", (unsigned long *)&s.size, (unsigned long *)&s.crc, &s.code, s.version) >= 2;
}
static void loadStored() { loadInfo("/golden.txt", golden); loadInfo("/golden.prev.txt", prevGolden); }
static bool saveGolden(const uint8_t *img, uint32_t len, int code, const char *version) {
  uint32_t c = crc32(img, len);
  if (golden.present && golden.crc == c) return true;        // already the kept one: do not push the previous one out
  if (FFat.exists("/golden.bin")) {
    FFat.remove("/golden.prev.bin"); FFat.remove("/golden.prev.txt");
    FFat.rename("/golden.bin", "/golden.prev.bin"); FFat.rename("/golden.txt", "/golden.prev.txt");
  }
  File f = FFat.open("/golden.bin", "w"); if (!f) return false;
  bool ok = f.write(img, len) == len; f.close();
  f = FFat.open("/golden.txt", "w"); if (!f) return false;
  f.printf("size=%lu crc=%08lx code=%d version=%s\n", (unsigned long)len, (unsigned long)c, code, version && *version ? version : "?"); f.close();
  loadStored();
  note("kept %s (build %d) as the known-good display firmware", version && *version ? version : "?", code);
  return ok;
}
static uint32_t loadImage(const char *path, uint8_t *dst) {
  File f = FFat.open(path, "r"); if (!f) return 0;
  uint32_t n = f.size(); if (n > IMG_MAX) { f.close(); return 0; }
  uint32_t got = f.read(dst, n); f.close();
  return got == n ? n : 0;
}

// ---------------------------------------------------------------- jobs (run in their own task, owning the UART)
static volatile bool jobPending = false, jobRunning = false;
static JobKind jobKind; static uint8_t *jobImg; static uint32_t jobLen; static char jobLabel[40];
static char jobState[100] = "idle"; static volatile int jobPct = -1;
static void setState(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf(jobState, sizeof jobState, fmt, ap); va_end(ap); note("%s", jobState); }

static String jobRead(uint32_t ms, const char *a, const char *b = NULL, const char *c = NULL) {
  String s; uint32_t t0 = millis();
  auto out = [&](uint8_t ch) { if (s.length() < 2000) s += (char)ch; };
  while (millis() - t0 < ms) {
    while (DISP.available()) jobFilter.feed((uint8_t)DISP.read(), out);
    jobFilter.idle(out);
    if ((a && s.indexOf(a) >= 0) || (b && s.indexOf(b) >= 0) || (c && s.indexOf(c) >= 0)) {
      uint32_t t1 = millis();                                // let that line finish
      while (!s.endsWith("\n") && millis() - t1 < 300) { while (DISP.available()) jobFilter.feed((uint8_t)DISP.read(), out); vTaskDelay(2); }
      break;
    }
    vTaskDelay(2);
  }
  return s;
}
static void drainDisp(uint32_t ms) { uint32_t t0 = millis(); while (millis() - t0 < ms) { while (DISP.available()) DISP.read(); vTaskDelay(5); } }

static bool identify() {
  drainDisp(100); apcSend("H");
  String r = jobRead(1500, "hello DiaGauge-FX");
  int at = r.indexOf("hello DiaGauge-FX"); if (at < 0) return false;
  String l = r.substring(at, r.indexOf('\n', at) < 0 ? r.length() : r.indexOf('\n', at));
  int f = l.indexOf("fw="), c = l.indexOf("code=");
  if (f >= 0) { String v = l.substring(f + 3, l.indexOf(' ', f)); strncpy(dispVersion, v.c_str(), sizeof dispVersion - 1); }
  if (c >= 0) dispCode = l.substring(c + 5).toInt();
  dispSeen = millis();
  return true;
}

// the display's own self-update: 1 = it is programming, 0 = it refused (nothing changed), -1 = it cannot/did not answer
static int selfUpdate(const uint8_t *img, uint32_t len) {
  char cmd[40]; snprintf(cmd, sizeof cmd, "w%lu %08lX", (unsigned long)len, (unsigned long)crc32(img, len));
  drainDisp(150); apcSend(cmd);
  String hello = jobRead(3000, "fw: send", "fw: w<len>", "ignored");
  if (hello.indexOf("fw: send") < 0) { setState(hello.length() ? "the display's firmware cannot update itself" : "the display did not answer"); return -1; }
  for (uint32_t off = 0; off < len; ) {
    uint32_t n = len - off > 1024 ? 1024 : len - off;
    DISP.write(img + off, n); off += n; jobPct = off * 100 / len;
  }
  DISP.flush();
  String end = jobRead(20000, "programming", "REJECTED", "timed out");
  if (end.indexOf("programming") >= 0) { setState("the display accepted the image and is programming itself"); return 2; }
  if (end.indexOf("REJECTED") >= 0) { int a = end.indexOf("fw:"); setState("the display refused it: %s", end.substring(a < 0 ? 0 : a + 4, a < 0 ? 60 : a + 90).c_str()); return 0; }
  setState(end.indexOf("timed out") >= 0 ? "the display timed out receiving it (nothing changed)" : "no answer after the image - it may be programming");
  return end.indexOf("timed out") >= 0 ? 0 : 1;
}

// ---- STM32 ROM bootloader over J1 (as tools/bl_session.py does it), for when the display cannot update itself
static int blByte(uint32_t ms) { uint32_t t0 = millis(); while (millis() - t0 < ms) { if (DISP.available()) return DISP.read(); vTaskDelay(1); } return -1; }
static bool blAck(uint32_t ms = 2000) { return blByte(ms) == 0x79; }
static bool blCmd(uint8_t c) { while (DISP.available()) DISP.read(); uint8_t b[2] = { c, (uint8_t)(c ^ 0xFF) }; DISP.write(b, 2); return blAck(); }
static bool blAddr(uint32_t a) { uint8_t b[5] = { (uint8_t)(a >> 24), (uint8_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a, 0 }; b[4] = b[0] ^ b[1] ^ b[2] ^ b[3]; DISP.write(b, 5); return blAck(); }
static void leaveBootloader() { boot0(false); uartConfig(115200, 0); delay(20); nrstPulse(); }
static bool bootloaderFlash(const uint8_t *img, uint32_t len) {
  setState("resetting the display into its ROM bootloader");
  uartConfig(115200, 2); boot0(true); delay(5); nrstPulse(); delay(150);
  bool synced = false;
  for (int i = 0; i < 20 && !synced; i++) { while (DISP.available()) DISP.read(); DISP.write(0x7F); int r = blByte(400); synced = r == 0x79 || r == 0x1F; }
  if (!synced) { setState("the bootloader did not answer (is the NRST wire on SW1 connected?)"); leaveBootloader(); return false; }
  static const uint32_t base[] = { 0x08000000, 0x08008000, 0x08010000, 0x08018000, 0x08020000, 0x08040000, 0x08080000, 0x080C0000 };
  static const uint32_t size[] = { 32768, 32768, 32768, 32768, 131072, 262144, 262144, 262144 };
  uint32_t padded = (len + 3) & ~3u, end = 0x08000000 + padded; uint8_t ids[8]; int nid = 0;
  for (int i = 0; i < 8; i++) if (base[i] < end) ids[nid++] = i;
  setState("erasing %d sectors", nid);
  if (!blCmd(0x44)) { setState("erase refused (flash protected? run tools/bl_session.py from a PC)"); leaveBootloader(); return false; }
  uint8_t p[2 + 16 + 1]; int k = 0; p[k++] = 0; p[k++] = nid - 1; uint8_t cs = p[0] ^ p[1];
  for (int i = 0; i < nid; i++) { p[k++] = 0; p[k++] = ids[i]; cs ^= ids[i]; }
  p[k++] = cs; DISP.write(p, k);
  if (!blAck(60000)) { setState("erase failed"); leaveBootloader(); return false; }
  setState("writing %lu bytes through the bootloader", (unsigned long)len);
  static uint8_t chunk[256];
  for (uint32_t off = 0; off < padded; off += 256) {
    uint32_t n = padded - off > 256 ? 256 : padded - off;
    for (uint32_t i = 0; i < n; i++) chunk[i] = off + i < len ? img[off + i] : 0xFF;
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
      if (!blCmd(0x31) || !blAddr(0x08000000 + off)) continue;
      uint8_t c = n - 1; for (uint32_t i = 0; i < n; i++) c ^= chunk[i];
      DISP.write((uint8_t)(n - 1)); DISP.write(chunk, n); DISP.write(c);
      ok = blAck(3000);
    }
    if (!ok) { setState("write failed at %08lX", (unsigned long)(0x08000000 + off)); leaveBootloader(); return false; }
    jobPct = off * 50 / padded;
  }
  setState("verifying");
  static uint8_t back[256];
  for (uint32_t off = 0; off < padded; off += 256) {
    uint32_t n = padded - off > 256 ? 256 : padded - off;
    bool ok = blCmd(0x11) && blAddr(0x08000000 + off);
    if (ok) { uint8_t q[2] = { (uint8_t)(n - 1), (uint8_t)((n - 1) ^ 0xFF) }; DISP.write(q, 2); ok = blAck(); }
    for (uint32_t i = 0; ok && i < n; i++) { int b = blByte(500); ok = b >= 0 && (uint8_t)b == (off + i < len ? img[off + i] : 0xFF); }
    if (!ok) { setState("verify failed at %08lX", (unsigned long)(0x08000000 + off)); leaveBootloader(); return false; }
    jobPct = 50 + off * 50 / padded;
  }
  setState("written and verified - restarting the display");
  leaveBootloader();
  return true;
}

static bool waitForDisplay(uint32_t ms) {                   // polls H until the display answers again
  uint32_t t0 = millis();
  while (millis() - t0 < ms) { vTaskDelay(2000); if (identify()) return true; }
  return false;
}

static void jobTask(void *) {
  jobPct = -1;
  if (curBaud != 115200 || curPar != 0) uartConfig(115200, 0);
  if (jobKind == JOB_RESET) { setState("resetting the display"); nrstPulse(); waitForDisplay(15000); }
  else if (jobKind == JOB_IDENTIFY) { if (identify()) setState("the display runs %s (build %d)", dispVersion, dispCode); else setState("the display does not report a version"); }
  else {
    // 2 = the display confirmed it is programming, 1 = no answer after the image (it may be), 0 = refused, -1 = cannot self-update
    int r = jobKind == JOB_UPDATE ? selfUpdate(jobImg, jobLen) : -1;
    bool confirmed = r == 2, written = r >= 1;
    if (r == -1) confirmed = written = bootloaderFlash(jobImg, jobLen);   // verified byte for byte
    if (written) {
      setState("waiting for the display to start %s", jobLabel);
      if (waitForDisplay(60000)) {
        setState("the display is back, running %s (build %d)", dispVersion, dispCode);
        if (confirmed) saveGolden(jobImg, jobLen, dispCode, dispVersion);   // only an image known to be the one running is kept
      }
      else {
        uint32_t n = golden.present && golden.crc != crc32(jobImg, jobLen) ? loadImage("/golden.bin", jobBuf) : 0;
        if (n) {
          setState("the display did not come back - restoring the known-good firmware %s", golden.version);
          if (bootloaderFlash(jobBuf, n) && waitForDisplay(60000)) setState("restored: the display runs %s (build %d)", dispVersion, dispCode);
          else setState("restore failed - flash it from a PC with tools/bl_session.py");
        } else setState("the display did not come back and there is no other known-good image here");
      }
    }
  }
  jobPct = -1; jobRunning = false; owner = OWN_NONE;
  vTaskDelete(NULL);
}
static bool startJob(JobKind k, uint8_t *img, uint32_t len, const char *label) {
  if (jobPending || jobRunning) return false;
  jobKind = k; jobImg = img; jobLen = len; strncpy(jobLabel, label ? label : "", sizeof jobLabel - 1); jobLabel[sizeof jobLabel - 1] = 0;
  jobPending = true; return true;
}

// ---------------------------------------------------------------- USB bridge (PC on the Nano's USB-C)
static volatile uint32_t wantBaud = 115200; static volatile uint8_t wantPar = 0; static volatile bool codingDirty = false;
static volatile bool usbDtr = false;                         // DTR from the PC: a program has the port open
static volatile bool diag = false;                           // PC opened at 7777 baud (or 5 data bits): print status and log, no bridging
static uint32_t usbSeen = 0;
static void onCdc(void *, esp_event_base_t, int32_t id, void *data) {
  arduino_usb_cdc_event_data_t *d = (arduino_usb_cdc_event_data_t *)data;
  if (id == ARDUINO_USB_CDC_LINE_STATE_EVENT) { usbDtr = d->line_state.dtr; return; }
  if (id != ARDUINO_USB_CDC_LINE_CODING_EVENT) return;
  // The "1200 baud touch" that arduino-cli uses before an upload: kept by hand, because the core's own reboot triggers are off
  if (d->line_coding.bit_rate == 1200) { usb_persist_restart(RESTART_BOOTLOADER); return; }
  diag = d->line_coding.data_bits == 5 || d->line_coding.bit_rate == 7777;   // Windows refuses 5 data bits: 7777 baud works everywhere
  if (diag) return;
  wantBaud = d->line_coding.bit_rate; wantPar = d->line_coding.parity; codingDirty = true;
}
static void usbCoding() {
  if (!codingDirty || owner == OWN_JOB) return;
  codingDirty = false;
  uint32_t b = wantBaud < 300 || wantBaud > 3000000 ? 115200 : wantBaud; uint8_t p = wantPar == 2 ? 2 : wantPar == 1 ? 1 : 0;
  if (p == 2 && !bootMode) {                                 // a bootloader tool (8E1): hold BOOT0 and reset into the ROM bootloader
    bootMode = true; uartConfig(b, p); boot0(true); delay(5); nrstPulse(); note("PC bootloader session: display reset into its bootloader");
    return;
  }
  if (p != 2 && bootMode) { bootMode = false; uartConfig(b, p); boot0(false); delay(5); nrstPulse(); note("bootloader session over: display restarted"); return; }
  uartConfig(b, p);
}

// ---------------------------------------------------------------- Bluetooth LE console (Nordic UART Service)
#define NUS_SERVICE "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define NUS_RX      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"          // the phone writes here
#define NUS_TX      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"          // we notify here
static BLEServer *bleServer = NULL; static BLECharacteristic *bleTx = NULL;
static volatile bool bleConnected = false, bleRestartAdv = false; static bool bleAuthed = false;
static uint8_t bleIn[4096]; static volatile uint16_t bleHead = 0, bleTail = 0;   // written by the BLE task, read by loop()
static String bleHello;
class NusServerCb : public BLEServerCallbacks {
  void onConnect(BLEServer *) override { bleConnected = true; }
  void onDisconnect(BLEServer *) override { bleConnected = false; bleRestartAdv = true; }
};
class NusRxCb : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) override {
    String v = c->getValue();
    for (size_t i = 0; i < v.length(); i++) { uint16_t nh = (bleHead + 1) % sizeof bleIn; if (nh == bleTail) break; bleIn[bleHead] = (uint8_t)v[i]; bleHead = nh; }
  }
};
static void bleSend(const uint8_t *d, int n) {                    // notifications of at most MTU - 3 bytes
  if (!bleConnected || !bleTx) return;
  int chunk = BLEDevice::getMTU() > 23 ? BLEDevice::getMTU() - 3 : 20; if (chunk > 244) chunk = 244;
  for (int off = 0; off < n; off += chunk) { int m = n - off < chunk ? n - off : chunk; bleTx->setValue((uint8_t *)d + off, m); bleTx->notify(); delay(4); }
}
static void bleSay(const char *s) { bleSend((const uint8_t *)s, strlen(s)); }
static void dropBle(const char *why) {                             // ends the session; the phone may stay connected and say HELLO again
  if (bleAuthed && why) { bleSay("!link: "); bleSay(why); bleSay("\n"); }
  bleAuthed = false; bleHello = "";
  if (owner == OWN_BLE) {
    owner = OWN_NONE;
    if (curBaud != 115200) { apcSend("B1"); delay(60); uartConfig(115200, curPar); }
  }
}
static void bleBegin() {
  BLEDevice::init("Gauge Link");
  BLEDevice::setMTU(247);
  bleServer = BLEDevice::createServer(); bleServer->setCallbacks(new NusServerCb());
  BLEService *svc = bleServer->createService(NUS_SERVICE);
  bleTx = svc->createCharacteristic(NUS_TX, BLECharacteristic::PROPERTY_NOTIFY); bleTx->addDescriptor(new BLE2902());
  BLECharacteristic *rx = svc->createCharacteristic(NUS_RX, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new NusRxCb());
  svc->start();
  BLEAdvertising *adv = BLEDevice::getAdvertising(); adv->addServiceUUID(NUS_SERVICE); adv->setScanResponse(true);
  BLEDevice::startAdvertising();
  note("Bluetooth LE advertising as \"Gauge Link\"");
}

// ---------------------------------------------------------------- WiFi services
static WebServer http(80);
static WiFiServer consoleSrv(CONSOLE_PORT);
static WiFiClient tcp;
static bool servicesUp = false, wifiWanted = true, apUp = false;
static int joinIdx = -1; static uint32_t joinT = 0, pendSince = 0, staStart = 0;
static uint32_t tcpPendingBaud = 0; static uint8_t outScan[8]; static int outScanN = 0; static int switchMatch = 0;

static void servicesStart() {
  http.begin(); consoleSrv.begin(); consoleSrv.setNoDelay(true);
  if (MDNS.begin("gauge-link")) { MDNS.addService("http", "tcp", 80); MDNS.addService("gaugelink", "tcp", CONSOLE_PORT); }
  servicesUp = true; note("WiFi up: %s  %s  (gauge-link.local)", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
}
static void apStart() {                                       // no known network in range: become our own, so the phone can join in the car
  if (apUp) return;
  WiFi.mode(WIFI_AP_STA);                                     // keep trying known networks while we serve our own
  WiFi.softAP(AP_SSID, AP_PASS);
  apUp = true;
  note("no known WiFi joined; own AP \"%s\" at %s", AP_SSID, WiFi.softAPIP().toString().c_str());
  if (!servicesUp) servicesStart();
}
static void dropTcp(const char *why) {
  if (!tcp) { if (owner == OWN_TCP) owner = OWN_NONE; return; }
  if (why) { tcp.print("!link: "); tcp.print(why); tcp.print("\n"); }
  tcp.stop();
  if (owner == OWN_TCP) {
    owner = OWN_NONE;
    if (curBaud != 115200) { apcSend("B1"); delay(60); uartConfig(115200, curPar); }   // back to the display's default
  }
}
static void servicesStop() {
  if (!servicesUp) return;
  dropTcp("WiFi going off"); http.stop(); consoleSrv.end(); MDNS.end(); servicesUp = false;
}
static void wifiPolicy() {
  if (millis() < 4000 && beats == 0) return;                 // give the display a moment to say whether a host is attached
  bool want = !hostNow();
  if (jobPending || jobRunning) want = wifiWanted;           // never switch in the middle of an update
  if (want != wifiWanted) {
    if (!pendSince) pendSince = millis();
    if (millis() - pendSince >= (want ? 2000u : 1000u)) {
      wifiWanted = want; pendSince = 0;
      if (!want) {
        if (whenUsb == 0) { note("USB host has the display: WiFi off"); servicesStop(); WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
        else { note("USB host has the display: WiFi power save"); WiFi.setSleep(WIFI_PS_MAX_MODEM); }
      } else { note("USB host released the display: WiFi on"); WiFi.setSleep(WIFI_PS_MIN_MODEM); joinIdx = -1; staStart = 0; }
    }
  } else pendSince = 0;
  if (!wifiWanted && whenUsb == 0) return;
  if (WiFi.status() == WL_CONNECTED) {                        // a known network: prefer it, drop our own AP if it was up
    if (apUp) { WiFi.softAPdisconnect(true); apUp = false; note("joined %s; own AP off", WiFi.SSID().c_str()); }   // stay in AP_STA so STA isn't dropped
    if (!servicesUp) servicesStart();
    staStart = 0; return;
  }
  if (!apUp && servicesUp) servicesStop();                   // once the AP is up its services stay; STA-only tears them between tries
  if (!staStart) staStart = millis();
  if (joinIdx < 0 || millis() - joinT > 10000) {             // next network in the list, without blocking the bridge
    for (int i = 0; i < WIFI_COUNT; i++) { joinIdx = (joinIdx + 1) % (WIFI_COUNT > 0 ? WIFI_COUNT : 1); if (WIFI_COUNT && wifiList[joinIdx][0][0]) break; }
    if (WIFI_COUNT && wifiList[joinIdx][0][0]) {
      WiFi.mode(apUp ? WIFI_AP_STA : WIFI_STA); WiFi.setHostname("gauge-link"); WiFi.begin(wifiList[joinIdx][0], wifiList[joinIdx][1]); joinT = millis();
    }
  }
  if (!apUp && millis() - staStart > AP_FALLBACK_MS) apStart();   // no known network joined in time: be our own
}

static void tcpAccept() {
  if (!servicesUp || !consoleSrv.hasClient()) return;
  WiFiClient c = consoleSrv.accept(); c.setTimeout(3);
  String hello = c.readStringUntil('\n'); hello.trim();
  if (hello != String("HELLO,") + DECK_TOKEN) { c.print("!token\n"); c.stop(); return; }
  if (owner == OWN_USB || owner == OWN_JOB || owner == OWN_BLE || jobPending) { c.print(owner == OWN_USB ? "!busy: a PC is using the link's USB port\n" : owner == OWN_BLE ? "!busy: a phone is connected over Bluetooth\n" : "!busy: updating the display\n"); c.stop(); return; }
  dropTcp("another client connected");
  tcp = c; tcp.setNoDelay(true); owner = OWN_TCP; tcp.print("OK gauge-link " LINK_VERSION "\n");
}

// ---------------------------------------------------------------- moving bytes (everything except jobs)
static uint8_t outBuf[2048]; static int outN = 0;
static void sinkFlush() {
  if (!outN) return;
  if (owner == OWN_USB) { if (Serial.availableForWrite() >= outN) Serial.write(outBuf, outN); }
  else if (owner == OWN_TCP && tcp) tcp.write(outBuf, outN);
  else if (owner == OWN_BLE) bleSend(outBuf, outN);
  outN = 0;
}
static void sinkByte(uint8_t b) {
  if ((owner == OWN_TCP || owner == OWN_BLE) && tcpPendingBaud) {                 // the display confirms a B command with "... switching now"
    static const char key[] = "switching now";
    switchMatch = b == (uint8_t)key[switchMatch] ? switchMatch + 1 : (b == 's' ? 1 : 0);
    if (switchMatch == 13) { switchMatch = 0; sinkFlush(); delay(5); uart_set_baudrate(DISP_UART, tcpPendingBaud); curBaud = tcpPendingBaud; tcpPendingBaud = 0; }
  }
  outBuf[outN++] = b; if (outN == sizeof outBuf) sinkFlush();
}
static void watchOutgoing(const uint8_t *d, int n) {         // ESC _ B<c> ESC \ from a TCP client: follow the display's baud change
  static const uint8_t pat[6] = { 0x1B, '_', 'B', 0, 0x1B, '\\' };   // position 3: the rate digit
  for (int i = 0; i < n; i++) {
    uint8_t b = d[i];
    if (outScanN == 3) { outScan[outScanN++] = b; continue; }
    if (b != pat[outScanN]) { outScanN = b == 0x1B ? 1 : 0; continue; }
    outScan[outScanN++] = b;
    if (outScanN == 6) {
      uint8_t k = outScan[3]; outScanN = 0;
      tcpPendingBaud = k == '9' ? 921600 : k == '4' ? 460800 : k == '2' ? 230400 : 115200; switchMatch = 0;
    }
  }
}
static void pump() {
  if (owner == OWN_JOB) return;
  uint8_t buf[512];
  int n = DISP.available();
  while (n > 0) {
    int r = DISP.read(buf, n > (int)sizeof buf ? sizeof buf : n); if (r <= 0) break; n -= r; j1Bytes += r;
    if (bootMode) { for (int i = 0; i < r; i++) sinkByte(buf[i]); }          // bootloader bytes are binary: no filtering
    else for (int i = 0; i < r; i++) pumpFilter.feed(buf[i], sinkByte);
  }
  pumpFilter.idle(sinkByte);
  sinkFlush();
  // PC -> display
  if (diag) { while (Serial.available()) Serial.read(); }
  else if (Serial.available()) {
    usbSeen = millis();
    if (owner == OWN_TCP) dropTcp("a PC took over through the USB port");
    if (owner == OWN_BLE) dropBle("a PC took over through the USB port");
    if (owner == OWN_NONE) { owner = OWN_USB; note("PC bridge active"); }
    int m = Serial.read(buf, sizeof buf); if (m > 0 && owner == OWN_USB) DISP.write(buf, m);
  }
  if (owner == OWN_USB && !usbDtr && millis() - usbSeen > 2000) {
    owner = OWN_NONE; note("PC bridge closed");
    if (bootMode) { bootMode = false; boot0(false); delay(5); nrstPulse(); }
    uartConfig(115200, 0);
  }
  if (owner == OWN_NONE && usbDtr && !diag) { owner = OWN_USB; usbSeen = millis(); note("PC bridge active"); dropTcp(NULL); }
  // Bluetooth -> display (HELLO first)
  if (bleRestartAdv) { bleRestartAdv = false; delay(200); BLEDevice::startAdvertising(); dropBle(NULL); note("Bluetooth: phone left"); }
  while (bleTail != bleHead) {
    uint8_t b = bleIn[bleTail]; bleTail = (bleTail + 1) % sizeof bleIn;
    if (bleAuthed) { if (owner == OWN_BLE) { watchOutgoing(&b, 1); DISP.write(b); } continue; }
    if (b == '\n') {
      bleHello.trim();
      if (bleHello != String("HELLO,") + DECK_TOKEN) bleSay("!token\n");
      else if (owner != OWN_NONE || jobPending) bleSay(owner == OWN_USB ? "!busy: a PC is using the link's USB port\n" : owner == OWN_TCP ? "!busy: a WiFi client has the console\n" : "!busy: updating the display\n");
      else { bleAuthed = true; owner = OWN_BLE; bleSay("OK gauge-link " LINK_VERSION "\n"); note("Bluetooth: phone has the console"); }
      bleHello = "";
    } else if (bleHello.length() < 120) bleHello += (char)b;
  }
  // TCP -> display
  if (owner == OWN_TCP) {
    if (!tcp.connected()) { dropTcp(NULL); note("console client left"); return; }
    int m = tcp.available(); if (m > (int)sizeof buf) m = sizeof buf;
    if (m > 0) { m = tcp.read(buf, m); if (m > 0) { watchOutgoing(buf, m); DISP.write(buf, m); } }
  }
}

// ---------------------------------------------------------------- HTTP API
static bool authed() { String t = http.header("X-Deck-Token"); return t.length() > 0 && t == DECK_TOKEN; }
static uint32_t upLen = 0; static bool upOk = false; static const char *upErr = "";
static void rawToBuf() {
  HTTPRaw &r = http.raw();
  if (r.status == RAW_START) {
    upLen = 0; upOk = true; upErr = "";
    if (!authed()) { upOk = false; upErr = "send the deck token as X-Deck-Token"; }
    else if (jobPending || jobRunning) { upOk = false; upErr = "busy updating the display"; }
    else if ((uint32_t)http.clientContentLength() > IMG_MAX) { upOk = false; upErr = "too large"; }
  } else if (r.status == RAW_WRITE && upOk) {
    if (upLen + r.currentSize > IMG_MAX) { upOk = false; upErr = "too large"; }
    else { memcpy(upBuf + upLen, r.buf, r.currentSize); upLen += r.currentSize; }
  } else if (r.status == RAW_ABORTED) { upOk = false; upErr = "upload interrupted"; }
}
static void reply(int code, const String &msg) {
  String j = String("{\"ok\":") + (code < 300 ? "true" : "false") + ",\"message\":\"" + msg + "\"}";
  http.send(code, "application/json", j);
}
static void flashFromUpload(JobKind k) {
  if (!upOk) { reply(upErr[0] == 's' ? 403 : 409, upErr); return; }
  const char *p = imageProblem(upBuf, upLen); if (p) { reply(400, p); return; }
  if (owner == OWN_USB) { reply(409, "a PC is using the link's USB port"); return; }
  memcpy(jobBuf, upBuf, upLen);
  startJob(k, jobBuf, upLen, "the new firmware");
  reply(202, "updating the display - follow /status");
}
static String jsonStr(const char *s) { String o = "\""; for (; *s; s++) { if (*s == '"' || *s == '\\') o += '\\'; if ((uint8_t)*s >= 32) o += *s; } return o + "\""; }
static String storedJson(const Stored &s) {
  if (!s.present) return "null";
  return String("{\"version\":") + jsonStr(s.version) + ",\"code\":" + s.code + ",\"size\":" + s.size + "}";
}
// The UART keeps a pull-up on its RX pin, which reads high with nothing attached: measure against a pull-down instead.
static int j1Level() {
  gpio_num_t p = (gpio_num_t)PIN_RX;
  gpio_pullup_dis(p); gpio_pulldown_en(p); delayMicroseconds(300);
  int v = gpio_get_level(p);
  gpio_pulldown_dis(p); gpio_pullup_en(p);
  return v;
}
static void handleStatus() {
  String j = "{\"link\":\"" LINK_VERSION "\",\"uptime_s\":" + String(millis() / 1000);
  j += ",\"wifi\":{\"ssid\":" + jsonStr(WiFi.SSID().c_str()) + ",\"ip\":\"" + WiFi.localIP().toString() + "\",\"rssi\":" + WiFi.RSSI() + ",\"when_usb_host\":\"" + (whenUsb ? "power save" : "off") + "\"}";
  j += String(",\"j1_display_tx_level\":") + j1Level() + ",\"j1_bytes_in\":" + j1Bytes;   // idle high while the display runs
  j += String(",\"usb_host_has_port\":") + (hostNow() ? "true" : "false") + ",\"display_reports\":" + (beats ? "true" : "false");
  j += ",\"last_report_s_ago\":" + String(beats ? (millis() - lastBeat) / 1000 : -1);
  j += String(",\"bluetooth\":{\"connected\":") + (bleConnected ? "true" : "false") + ",\"console\":" + (owner == OWN_BLE ? "true" : "false") + "}";
  j += String(",\"owner\":\"") + ownerName() + "\",\"bootloader_session\":" + (bootMode ? "true" : "false");
  j += ",\"display\":{\"version\":" + jsonStr(dispVersion) + ",\"code\":" + dispCode + ",\"seen_s_ago\":" + String(dispSeen ? (millis() - dispSeen) / 1000 : -1) + "}";
  j += ",\"known_good\":" + storedJson(golden) + ",\"previous\":" + storedJson(prevGolden);
  j += String(",\"job\":{\"running\":") + (jobRunning || jobPending ? "true" : "false") + ",\"state\":" + jsonStr(jobState) + ",\"percent\":" + jobPct + "}";
  j += ",\"log\":[";
  portENTER_CRITICAL(&logMux);
  for (int i = 0; i < logCount; i++) { if (i) j += ","; j += jsonStr(logLines[(logHead - logCount + i + 24) % 24]); }
  portEXIT_CRITICAL(&logMux);
  j += "]}";
  http.send(200, "application/json", j);
}
static void setupHttp() {
  const char *hdrs[] = { "X-Deck-Token" }; http.collectHeaders(hdrs, 1);
  http.on("/", HTTP_GET, [] {
    http.send(200, "text/html", F("<!doctype html><meta name=viewport content='width=device-width'><title>Gauge link</title>"
      "<body style='background:#0a0e14;color:#e8eef4;font-family:monospace;padding:12px'><h3>DiaGauge link</h3><pre id=s>...</pre>"
      "<script>setInterval(()=>fetch('/status').then(r=>r.json()).then(j=>s.textContent=JSON.stringify(j,null,1)),1500)</script>"));
  });
  http.on("/status", HTTP_GET, handleStatus);
  http.on("/display/flash", HTTP_POST, [] { flashFromUpload(JOB_UPDATE); }, rawToBuf);
  http.on("/display/flash-bootloader", HTTP_POST, [] { flashFromUpload(JOB_BOOTLOADER); }, rawToBuf);
  http.on("/display/known-good", HTTP_POST, [] {
    if (!upOk) { reply(403, upErr); return; }
    const char *p = imageProblem(upBuf, upLen); if (p) { reply(400, p); return; }
    reply(saveGolden(upBuf, upLen, 0, "uploaded") ? 200 : 500, "kept as the known-good image");
  }, rawToBuf);
  auto recover = [](const char *path, const Stored &s) {
    if (!authed()) { reply(403, "send the deck token as X-Deck-Token"); return; }
    if (!s.present) { reply(404, "no image kept here yet"); return; }
    if (owner == OWN_USB) { reply(409, "a PC is using the link's USB port"); return; }
    if (jobPending || jobRunning) { reply(409, "busy"); return; }
    uint32_t n = loadImage(path, jobBuf); if (!n) { reply(500, "could not read the kept image"); return; }
    startJob(JOB_BOOTLOADER, jobBuf, n, s.version); reply(202, "restoring through the bootloader - follow /status");
  };
  http.on("/display/recover", HTTP_POST, [recover] { recover("/golden.bin", golden); });
  http.on("/display/recover-previous", HTTP_POST, [recover] { recover("/golden.prev.bin", prevGolden); });
  http.on("/display/reset", HTTP_POST, [] {
    if (!authed()) { reply(403, "token"); return; }
    if (!startJob(JOB_RESET, NULL, 0, "")) { reply(409, "busy"); return; }
    reply(202, "resetting");
  });
  http.on("/display/identify", HTTP_POST, [] { if (!startJob(JOB_IDENTIFY, NULL, 0, "")) { reply(409, "busy"); return; } reply(202, "asking"); });
  http.on("/wifi", HTTP_POST, [] {
    if (!authed()) { reply(403, "token"); return; }
    String w = http.arg("when_usb");
    if (w == "off" || w == "sleep") { whenUsb = w == "sleep"; prefs.putUChar("whenUsb", whenUsb); reply(200, w); } else reply(400, "when_usb=off|sleep");
  });
  static bool linkUpdOk = false;
  http.on("/link/update", HTTP_POST, [] {
    if (!linkUpdOk || !Update.end(true)) { reply(400, linkUpdOk ? Update.errorString() : "send the deck token as X-Deck-Token"); Update.abort(); return; }
    reply(200, "updated - restarting"); delay(300); ESP.restart();
  }, [] {
    HTTPRaw &r = http.raw();
    if (r.status == RAW_START) { linkUpdOk = authed() && !jobRunning && Update.begin(http.clientContentLength()); if (linkUpdOk) note("updating this board"); }
    else if (r.status == RAW_WRITE && linkUpdOk) linkUpdOk = Update.write(r.buf, r.currentSize) == r.currentSize;
    else if (r.status == RAW_ABORTED) linkUpdOk = false;
  });
  http.onNotFound([] { reply(404, "not found"); });
}

// ---------------------------------------------------------------- LED
static void led() {
  bool r = jobRunning || bootMode, g = !r && servicesUp && !hostNow(), b = !r && hostNow();
  digitalWrite(LED_R, r ? LOW : HIGH); digitalWrite(LED_G, g ? LOW : HIGH); digitalWrite(LED_B, b ? LOW : HIGH);
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  pinMode(PIN_BOOT0, OUTPUT); boot0(false);                  // BOOT0 low from the start: the display always boots its own firmware
  pinMode(PIN_NRST, INPUT);
  pinMode(LED_R, OUTPUT); pinMode(LED_G, OUTPUT); pinMode(LED_B, OUTPUT); digitalWrite(LED_R, HIGH); digitalWrite(LED_G, HIGH); digitalWrite(LED_B, HIGH);
  // The core reboots the board into its bootloader on a DTR/RTS pattern that Windows produces just by opening and closing the
  // port. Fine for a dev board, fatal for a serial bridge: off. (The 1200 baud upload touch is handled in onCdc.)
  Serial.enableReboot(false);
  Serial.onEvent(ARDUINO_USB_CDC_LINE_CODING_EVENT, onCdc);
  Serial.onEvent(ARDUINO_USB_CDC_LINE_STATE_EVENT, onCdc);   // the core's "connected" needs DTR and RTS; ours is DTR alone
  Serial.setTxTimeoutMs(10); Serial.setRxBufferSize(8192); Serial.begin(115200);   // 10 ms: whole lines, but never stuck on a PC that stopped reading
  curPar = 255; uartConfig(115200, 0);
  upBuf = (uint8_t *)ps_malloc(IMG_MAX); jobBuf = (uint8_t *)ps_malloc(IMG_MAX);
  if (!upBuf || !jobBuf) note("PSRAM allocation failed: uploads disabled");
  // A blank storage partition has to be formatted once, which erases 9 MB and takes minutes: do that in the background so the
  // bridge, WiFi and the display link work from the first second. Kept images simply become available when it is done.
  if (FFat.begin(false)) loadStored();
  else xTaskCreatePinnedToCore([](void *) {
    note("formatting this board's storage (first start, a few minutes)");
    bool ok = FFat.format(FFAT_WIPE_QUICK) && FFat.begin(false);
    note(ok ? "storage ready" : "storage unavailable: no known-good image can be kept");
    if (ok) loadStored();
    vTaskDelete(NULL);
  }, "fmt", 6144, NULL, 1, NULL, 0);
  prefs.begin("gaugelink", false); whenUsb = prefs.getUChar("whenUsb", 0);
  WiFi.persistent(false); WiFi.setAutoReconnect(true);
  setupHttp();
  bleBegin();
  note("gauge-link %s started (known-good: %s)", LINK_VERSION, golden.present ? golden.version : "none");
}

void loop() {
  if (jobPending && owner != OWN_USB) {
    dropTcp("updating the display"); dropBle("updating the display");
    owner = OWN_JOB; jobPending = false; jobRunning = true;
    xTaskCreatePinnedToCore(jobTask, "job", 8192, NULL, 1, NULL, 1);
  }
  usbCoding();
  pump();
  if (curBaud != 115200 && owner == OWN_NONE && millis() - lastBeat > BEAT_TIMEOUT_MS) uartConfig(115200, curPar);   // display restarted at its default
  wifiPolicy();
  if (servicesUp) { http.handleClient(); tcpAccept(); }
  static uint32_t lastId = 0;                                // learn the display's version once it talks, when nobody else is using the link
  if (!jobPending && !jobRunning && owner == OWN_NONE && beats && !dispSeen && millis() - lastId > 30000) { lastId = millis(); startJob(JOB_IDENTIFY, NULL, 0, ""); }
  led();
  if (diag && usbDtr) {                                      // diagnostics: python -c "import serial; s=serial.Serial('COMx', 115200, bytesize=5)..."
    static uint32_t lastDiag = 0;
    if (millis() - lastDiag > 1000) {
      lastDiag = millis();
      Serial.printf("gauge-link %s  up %lus  wifi status %d  want %d  ssid[%d]=%s  ip %s  services %d  owner %s  beats %lu  host %d  job %s\r\n",
                    LINK_VERSION, (unsigned long)(millis() / 1000), (int)WiFi.status(), (int)wifiWanted, joinIdx,
                    joinIdx >= 0 ? wifiList[joinIdx][0] : "-", WiFi.localIP().toString().c_str(), (int)servicesUp, ownerName(),
                    (unsigned long)beats, (int)hostNow(), jobState);
      static uint32_t printed = 0;
      portENTER_CRITICAL(&logMux); uint32_t seq = noteSeq; portEXIT_CRITICAL(&logMux);
      if (seq - printed > 24) printed = seq - 24;
      for (; printed < seq; printed++) Serial.printf("  log: %s\r\n", logLines[printed % 24]);
    }
  }
  delay(1);
}
