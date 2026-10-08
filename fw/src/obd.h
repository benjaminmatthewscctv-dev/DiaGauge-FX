// OBD-II over the CAN1 transceiver: the DiaGauge back in its original job as a car gauge.
//
// One ISO-TP (ISO 15765-2) engine handles the diagnostic services:
//   Mode 01  live data  (RPM, speed, coolant, intake, MAF, throttle, fuel, load, battery volts)
//   Mode 03  stored trouble codes, with descriptions from /obd/dtc_english.csv on the card
//   Mode 04  clear trouble codes
// Needs CAN up in NORMAL mode (Cn500 for almost every car; Cn250 for a few). 11-bit addressing by default,
// 29-bit (ISO 15765-4 extended) with obd_set_ext(1) for the cars that use it.
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- live data (Mode 01), refreshed by obd_tick() while live mode is on
typedef struct {
  float rpm, speed_kmh, coolant_c, intake_c, maf_gs, throttle_pct, fuel_pct, load_pct, volts;
  uint32_t ok;        // OBD_* bit set once that value has been read at least once
  uint32_t updated;   // HAL tick of the last successful read
  uint32_t errors;    // failed requests since live mode started
} obd_live_t;
extern obd_live_t obd_live;
enum { OBD_RPM = 1, OBD_SPEED = 2, OBD_COOLANT = 4, OBD_INTAKE = 8, OBD_MAF = 16,
       OBD_THROTTLE = 32, OBD_FUEL = 64, OBD_LOAD = 128, OBD_VOLTS = 256 };

void        obd_live_set(int on);     // start/stop polling the live PIDs
int         obd_live_on(void);
void        obd_tick(void);           // call from the main loop: issues one PID request when due
int         obd_live_text(char *out, size_t n);   // one-line snapshot for the host: rpm=.. spd=.. ...
int         obd_pid(uint8_t pid, uint8_t *out, int max);   // raw Mode 01 data bytes for one PID; n or <0

// ---- trouble codes
int         obd_scan(void);           // Mode 03 read; returns DTC count, <0 if CAN is not ready
int         obd_count(void);
int         obd_get(int i, const char **code, const char **desc);
const char *obd_message(void);
void        obd_clear(void);          // forget the last scan (UI only)
int         obd_clear_codes(void);    // Mode 04: 0 = ECU acknowledged, 1 = no ack, <0 = CAN not ready

// ---- addressing
void        obd_set_ext(int on);      // 1 = 29-bit (0x18DB33F1 / 0x18DAF1xx), 0 = 11-bit (0x7DF / 0x7E8..0x7EF)
int         obd_ext(void);
