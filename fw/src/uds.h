// UDS (ISO 14229) over ISO-TP, point-to-point to one ECU at a time: the manufacturer side of diagnostics.
//
// Where obd.c talks to "whoever answers" on the functional OBD address, this talks to a selected module by its
// physical request/response ids (PCM 0x7E0/0x7E8, TCM 0x7E1/0x7E9, and whatever else uds_scan() finds). Phase 2 is
// read-only: sessions, tester-present keep-alive, ReadDataByIdentifier, all-module trouble codes, a DID scanner for
// reverse-engineering, and a profile file that names/decodes DIDs. Writes, security access and actuator control are
// Phase 3 and deliberately not here yet. 11-bit addressing (the 2008-era Chrysler bus); requests fit a single frame.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { uint32_t req, resp; } uds_ecu_t;

// ---- which module
int        uds_scan(uint32_t from, uint32_t to, uds_ecu_t *out, int max);   // tester-present probe of each id; returns modules found
void       uds_select(uint32_t req, uint32_t resp);                         // resp 0 = req + 8 (the OBD convention)
uds_ecu_t  uds_selected(void);

// ---- raw transport
// Returns the positive response length (out[0] = SID+0x40), or: -1 CAN not ready, -2 could not send, -3 no reply,
// -4 negative response (see uds_last_nrc). "Response pending" (NRC 0x78) is waited out automatically.
int         uds_xfer(const uint8_t *in, int n, uint8_t *out, int max, uint32_t timeout_ms);
uint8_t     uds_last_nrc(void);
const char *uds_nrc_text(uint8_t nrc);

// ---- services
int         uds_tester_present(void);                 // 0x3E
int         uds_session(uint8_t type);                // 0x10: 1 default, 2 programming, 3 extended; non-default is kept alive by uds_tick
uint8_t     uds_session_active(void);
void        uds_tick(void);                           // call from the main loop (sends tester-present every 2 s in a non-default session)
int         uds_read_did(uint16_t did, uint8_t *out, int max);              // 0x22; data bytes or <0 as uds_xfer
typedef struct { char code[8]; uint8_t ftb, status; } uds_dtc_t;
int         uds_read_dtcs(uint8_t mask, uds_dtc_t *out, int max);          // 0x19 02 <status mask>; count or <0
int         uds_clear_dtcs(void);                                           // 0x14 FF FF FF; 0 ok
int         uds_scan_dids(uint16_t from, uint16_t to, uint16_t *found, int max, uint32_t per_ms);   // which DIDs answer

// ---- profile: /obd/dids_<name>.csv lines of  DID,key,name,unit,f,s,o   (f: 0 A*s+o, 1 (256A+B)*s+o, 2 ascii, 3 hex)
int         uds_profile_load(const char *path);       // entries loaded, <0 cannot open
int         uds_profile_count(void);
int         uds_did_info(uint16_t did, const char **key, const char **name, const char **unit, int *f, float *s, float *o);
int         uds_decode(uint16_t did, const uint8_t *d, int n, char *out, size_t on);   // profile-aware text; 1 if decoded by profile
