#include "uds.h"
#include "canbus.h"
#include "storage.h"
#include "board.h"
#include "fatfs/ff.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define RING 16                    // must match canbus.c

// NOTE: the frame reassembly below mirrors the engine in obd.c on purpose - that one is proven on a car and this
// one is point-to-point with "response pending" handling; keeping them apart keeps the OBD path untouched.

static uds_ecu_t sel = { 0x7E0, 0x7E8 };
static uint8_t  last_nrc = 0;
static uint8_t  session = 1;
static uint32_t last_tp = 0;

void      uds_select(uint32_t req, uint32_t resp) { sel.req = req; sel.resp = resp ? resp : req + 8; session = 1; }
uds_ecu_t uds_selected(void) { return sel; }
uint8_t   uds_last_nrc(void) { return last_nrc; }
uint8_t   uds_session_active(void) { return session; }

const char *uds_nrc_text(uint8_t n) {
  switch (n) {
    case 0x10: return "general reject";            case 0x11: return "service not supported";
    case 0x12: return "sub-function not supported"; case 0x13: return "incorrect length / format";
    case 0x21: return "busy, repeat request";      case 0x22: return "conditions not correct";
    case 0x24: return "request sequence error";    case 0x31: return "request out of range";
    case 0x33: return "security access denied";    case 0x35: return "invalid key";
    case 0x36: return "exceeded number of attempts"; case 0x37: return "required time delay not expired";
    case 0x72: return "general programming failure"; case 0x78: return "response pending";
    case 0x7E: return "sub-function not supported in active session";
    case 0x7F: return "service not supported in active session";
    default: return "negative response";
  }
}

static int ready(void) { return can_up() && !can_is_silent(); }

// ---------------------------------------------------------------- point-to-point ISO-TP
int uds_xfer(const uint8_t *in, int n, uint8_t *out, int max, uint32_t timeout_ms) {
  last_nrc = 0;
  if (!ready()) return -1;
  if (n < 1 || n > 7) return -2;                            // Phase 2 requests are single-frame
  uint8_t frame[8] = { 0 };
  frame[0] = (uint8_t)n; memcpy(frame + 1, in, (size_t)n);
  uint32_t cur = can_rx_seq();
  if (can_send(sel.req, 0, frame, 8) != 0) return -2;

  int mf = 0; uint8_t asmb[256]; int asm_len = 0, asm_total = 0, next_sn = 1, pending_waits = 0;
  uint32_t deadline = HAL_GetTick() + timeout_ms;
  while ((int32_t)(HAL_GetTick() - deadline) < 0) {
    can_frame_t f;
    if (can_at(cur, &f) != 0) {
      uint32_t head = can_rx_seq();
      if ((int32_t)(head - cur) > RING) cur = head - RING;
      continue;
    }
    cur++;
    if (f.ext || f.id != sel.resp || f.len < 2) continue;
    uint8_t type = f.data[0] >> 4;
    const uint8_t *p = 0; int plen = 0;
    if (type == 0) { plen = f.data[0] & 0x0F; if (plen > 7) plen = 7; p = &f.data[1]; }
    else if (type == 1 && !mf) {
      asm_total = ((f.data[0] & 0x0F) << 8) | f.data[1];
      if (asm_total > (int)sizeof asmb) asm_total = (int)sizeof asmb;
      asm_len = 0; for (int i = 2; i < 8 && asm_len < asm_total; i++) asmb[asm_len++] = f.data[i];
      mf = 1; next_sn = 1;
      uint8_t fc[8] = { 0x30, 0x00, 0x00, 0, 0, 0, 0, 0 };
      can_send(sel.req, 0, fc, 8);
      continue;
    } else if (type == 2 && mf) {
      if ((f.data[0] & 0x0F) != (next_sn & 0x0F)) continue;
      next_sn++;
      for (int i = 1; i < 8 && asm_len < asm_total; i++) asmb[asm_len++] = f.data[i];
      if (asm_len < asm_total) continue;
      p = asmb; plen = asm_len; mf = 0;
    } else continue;

    if (plen >= 3 && p[0] == 0x7F) {                        // negative response
      if (p[2] == 0x78) {                                   // "response pending": the ECU is working on it - keep waiting
        if (++pending_waits > 6) { last_nrc = 0x78; return -4; }
        deadline = HAL_GetTick() + 2500; continue;
      }
      last_nrc = p[2]; return -4;
    }
    if (plen > max) plen = max;
    memcpy(out, p, (size_t)plen);
    return plen;
  }
  return -3;
}

// ---------------------------------------------------------------- services
int uds_tester_present(void) {
  uint8_t req[2] = { 0x3E, 0x00 }, rsp[8];
  int r = uds_xfer(req, 2, rsp, sizeof rsp, 300);
  if (r >= 0) last_tp = HAL_GetTick();
  return r >= 0 ? 0 : r;
}

int uds_session(uint8_t type) {
  uint8_t req[2] = { 0x10, type }, rsp[8];
  int r = uds_xfer(req, 2, rsp, sizeof rsp, 800);
  if (r >= 0) { session = type; last_tp = HAL_GetTick(); return 0; }
  return r;
}

void uds_tick(void) {
  if (session == 1 || !ready()) return;
  if (HAL_GetTick() - last_tp < 2000) return;
  uint8_t tp[8] = { 0x02, 0x3E, 0x80, 0, 0, 0, 0, 0 };     // suppress the positive response: no reply to wait for
  can_send(sel.req, 0, tp, 8);
  last_tp = HAL_GetTick();
}

int uds_read_did(uint16_t did, uint8_t *out, int max) {
  uint8_t req[3] = { 0x22, (uint8_t)(did >> 8), (uint8_t)did }, rsp[260];
  int r = uds_xfer(req, 3, rsp, sizeof rsp, 800);
  if (r < 0) return r;
  if (r < 3 || rsp[0] != 0x62) return -3;
  int n = r - 3; if (n > max) n = max;
  memcpy(out, rsp + 3, (size_t)n);
  return n;
}

static void dtc_name(uint16_t k, char *out) {
  static const char L[4] = { 'P', 'C', 'B', 'U' };
  snprintf(out, 8, "%c%u%03X", L[(k >> 14) & 3], (unsigned)((k >> 12) & 3), (unsigned)(k & 0x0FFF));
}
int uds_read_dtcs(uint8_t mask, uds_dtc_t *out, int max) {
  uint8_t req[3] = { 0x19, 0x02, mask }, rsp[260];
  int r = uds_xfer(req, 3, rsp, sizeof rsp, 1500);
  if (r < 0) return r;
  if (r < 3 || rsp[0] != 0x59) return -3;
  int n = 0;
  for (int i = 3; i + 3 < r && n < max; i += 4) {           // 3-byte DTC + status byte
    uint16_t k = (uint16_t)((rsp[i] << 8) | rsp[i + 1]);
    if (k == 0 && rsp[i + 2] == 0) continue;
    dtc_name(k, out[n].code); out[n].ftb = rsp[i + 2]; out[n].status = rsp[i + 3]; n++;
  }
  return n;
}

int uds_clear_dtcs(void) {
  uint8_t req[4] = { 0x14, 0xFF, 0xFF, 0xFF }, rsp[8];
  int r = uds_xfer(req, 4, rsp, sizeof rsp, 2000);
  return (r >= 1 && rsp[0] == 0x54) ? 0 : (r < 0 ? r : -3);
}

// Probe each id with tester-present and record who answers (any 11-bit id in the probed range that replies with a
// UDS positive/negative response within the window). Only the diagnostic id range is ever probed.
int uds_scan(uint32_t from, uint32_t to, uds_ecu_t *out, int max) {
  if (!ready()) return -1;
  int found = 0;
  uds_ecu_t keep = sel;
  for (uint32_t id = from; id <= to && found < max; id++) {
    int known = 0; for (int i = 0; i < found; i++) if (out[i].resp == id) known = 1;
    if (known) continue;
    uint8_t tp[8] = { 0x02, 0x3E, 0x00, 0, 0, 0, 0, 0 };
    uint32_t cur = can_rx_seq();
    if (can_send(id, 0, tp, 8) != 0) break;
    uint32_t deadline = HAL_GetTick() + 35;
    while ((int32_t)(HAL_GetTick() - deadline) < 0) {
      can_frame_t f;
      if (can_at(cur, &f) != 0) { uint32_t h = can_rx_seq(); if ((int32_t)(h - cur) > RING) cur = h - RING; continue; }
      cur++;
      if (f.ext || f.id == id || f.len < 2) continue;
      if (f.id < 0x700 && !(f.id >= from && f.id <= to)) continue;
      uint8_t pci = f.data[0] >> 4, sid = f.data[1];
      if (pci == 0 && (sid == 0x7E || sid == 0x7F)) {       // positive 0x3E reply, or a negative response = somebody's home
        out[found].req = id; out[found].resp = f.id; found++; break;
      }
    }
  }
  sel = keep;
  return found;
}

int uds_scan_dids(uint16_t from, uint16_t to, uint16_t *found, int max, uint32_t per_ms) {
  if (!ready()) return -1;
  int n = 0;
  for (uint32_t did = from; did <= to && n < max; did++) {
    uint8_t req[3] = { 0x22, (uint8_t)(did >> 8), (uint8_t)did }, rsp[260];
    int r = uds_xfer(req, 3, rsp, sizeof rsp, per_ms);
    if (r >= 3 && rsp[0] == 0x62) found[n++] = (uint16_t)did;
    else if (r == -4 && last_nrc == 0x33) found[n++] = (uint16_t)(did | 0x0000);   // exists, but locked behind security access
  }
  return n;
}

// ---------------------------------------------------------------- profile
typedef struct { uint16_t did; char key[12], name[32], unit[8]; uint8_t f; float s, o; } didinfo_t;
#define MAXPROF 48                 // static RAM is tight (DTCM): keep the profile table small; the card file can hold more
static didinfo_t prof[MAXPROF]; static int nprof = 0;

int uds_profile_count(void) { return nprof; }
int uds_did_info(uint16_t did, const char **key, const char **name, const char **unit, int *f, float *s, float *o) {
  for (int i = 0; i < nprof; i++) if (prof[i].did == did) {
    *key = prof[i].key; *name = prof[i].name; *unit = prof[i].unit; *f = prof[i].f; *s = prof[i].s; *o = prof[i].o; return 1;
  }
  return 0;
}

static char *field(char **p) {                              // next comma-separated field, in place
  char *s = *p; if (!s) return "";
  char *c = strchr(s, ','); if (c) { *c = 0; *p = c + 1; } else *p = 0;
  return s;
}
int uds_profile_load(const char *path) {
  FIL fil; if (f_open(&fil, path, FA_READ) != FR_OK) return -1;
  nprof = 0;
  char line[160]; int ll = 0; UINT n; char buf[512];
  for (;;) {
    if (f_read(&fil, buf, sizeof buf, &n) != FR_OK || n == 0) break;
    for (UINT i = 0; i < n; i++) {
      char c = buf[i];
      if (c == '\n' || ll >= (int)sizeof line - 1) {
        line[ll] = 0; ll = 0;
        if (line[0] == '#' || line[0] == 0 || !strncmp(line, "DID", 3) || nprof >= MAXPROF) continue;
        char *p = line; didinfo_t *d = &prof[nprof];
        d->did = (uint16_t)strtoul(field(&p), 0, 16);
        strncpy(d->key, field(&p), sizeof d->key - 1); d->key[sizeof d->key - 1] = 0;
        strncpy(d->name, field(&p), sizeof d->name - 1); d->name[sizeof d->name - 1] = 0;
        strncpy(d->unit, field(&p), sizeof d->unit - 1); d->unit[sizeof d->unit - 1] = 0;
        d->f = (uint8_t)atoi(field(&p)); d->s = (float)atof(field(&p)); d->o = (float)atof(field(&p));
        if (d->did) nprof++;
      } else if (c != '\r') line[ll++] = c;
    }
  }
  f_close(&fil);
  return nprof;
}

int uds_decode(uint16_t did, const uint8_t *d, int n, char *out, size_t on) {
  const char *k, *nm, *u; int f; float s, o;
  if (!uds_did_info(did, &k, &nm, &u, &f, &s, &o) || n < 1) {
    int p = 0; for (int i = 0; i < n && p < (int)on - 4; i++) p += snprintf(out + p, on - p, "%02X", d[i]);
    int ascii = n > 0; for (int i = 0; i < n; i++) if (d[i] < 0x20 || d[i] > 0x7E) ascii = 0;
    if (ascii && p < (int)on - n - 4) { out[p++] = ' '; out[p++] = '"'; memcpy(out + p, d, (size_t)n); p += n; out[p++] = '"'; out[p] = 0; }
    return 0;
  }
  if (f == 2) { int m = n < (int)on - 1 ? n : (int)on - 1; memcpy(out, d, (size_t)m); out[m] = 0; }
  else if (f == 3) { int p = 0; for (int i = 0; i < n && p < (int)on - 3; i++) p += snprintf(out + p, on - p, "%02X", d[i]); }
  else {
    float v = f == 1 && n > 1 ? (256.0f * d[0] + d[1]) * s + o : d[0] * s + o;
    float a = v < 0 ? -v : v;
    if (a >= 100) snprintf(out, on, "%d %s", (int)v, u); else snprintf(out, on, "%d.%02d %s", (int)v, (int)(a * 100) % 100, u);
  }
  return 1;
}
