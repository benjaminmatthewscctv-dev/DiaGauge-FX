// OBD-II over the CAN1 transceiver: the DiaGauge back in its original job as a car gauge.
//
// One ISO-TP (ISO 15765-2) engine handles the diagnostic services:
//   Mode 01  live data - any of ~50 decoded PIDs, discovered from the car's own supported-PID bitmaps and polled
//            several at a time; the dashboard set (RPM, speed, coolant...) is mirrored into obd_live for the tiles
//   Mode 03 / 07 / 0A  stored / pending / permanent trouble codes, descriptions from /obd/dtc_english.csv on the card
//   Mode 04  clear trouble codes
//   Mode 09  VIN and calibration ID
// Needs CAN up in NORMAL mode (Cn500 for almost every car). 11-bit addressing by default, 29-bit with obd_set_ext(1).
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- the dashboard subset, kept in a struct for the display's car-gauge tiles
typedef struct {
  float rpm, speed_kmh, coolant_c, intake_c, maf_gs, throttle_pct, fuel_pct, load_pct, volts;
  uint32_t ok;        // OBD_* bit set once that value has been read at least once
  uint32_t updated;   // HAL tick of the last successful read
  uint32_t errors;    // failed requests since live mode started
} obd_live_t;
extern obd_live_t obd_live;
enum { OBD_RPM = 1, OBD_SPEED = 2, OBD_COOLANT = 4, OBD_INTAKE = 8, OBD_MAF = 16,
       OBD_THROTTLE = 32, OBD_FUEL = 64, OBD_LOAD = 128, OBD_VOLTS = 256 };

// ---- live data
void        obd_live_set(int on);     // start/stop polling (discovers supported PIDs first if not done yet)
int         obd_live_on(void);
void        obd_tick(void);           // call from the main loop: issues one request when due
int         obd_live_text(char *out, size_t n);   // one-line snapshot: live=.. rpm=.. spd=.. ... then key=value for every other polled PID
int         obd_set_poll(const uint8_t *pids, int n);   // which PIDs to poll (n = 0 restores the dashboard set); returns count kept
int         obd_poll_count(void);
int         obd_pid(uint8_t pid, uint8_t *out, int max);   // raw Mode 01 data bytes for one PID; n or <0
float       obd_value(uint8_t pid, int *ok);

// ---- what the car supports, and what we can decode
int         obd_discover(void);       // Mode 01 PID 00/20/40.. bitmaps; returns supported count, <0 if CAN not ready
int         obd_discovered(void);
int         obd_supported(uint8_t pid);
int         obd_table_count(void);    // the decode table
void        obd_table_get(int i, uint8_t *pid, const char **key, const char **name, const char **unit);
int         obd_pid_info(uint8_t pid, const char **key, const char **name, const char **unit);

// ---- identity (Mode 09)
int         obd_identify(char *vin, size_t vn, char *cal, size_t cn);   // 0 = VIN read

// ---- logging: a CSV row of the polled set per poll cycle, /obd/log/<name>.csv on the card
int         obd_log_start(const char *name);   // 0 ok, <0 no card / cannot open
void        obd_log_stop(void);
void        obd_log_kwp(int on);               // also log the PCM 21 1E enhanced block per row (for offline decode)
int         obd_logging(void);
const char *obd_log_name(void);

// ---- trouble codes
int         obd_scan_mode(uint8_t mode);   // 0x03 stored, 0x07 pending, 0x0A permanent; returns DTC count, <0 if CAN not ready
int         obd_scan(void);                // = obd_scan_mode(0x03)
int         obd_count(void);
int         obd_get(int i, const char **code, const char **desc);
const char *obd_message(void);
void        obd_clear(void);               // forget the last scan (UI only)
int         obd_clear_codes(void);         // Mode 04: 0 = ECU acknowledged, 1 = no ack, <0 = CAN not ready

// ---- addressing
void        obd_set_ext(int on);           // 1 = 29-bit (0x18DB33F1 / 0x18DAF1xx), 0 = 11-bit (0x7DF / 0x7E8..0x7EF)
int         obd_ext(void);
