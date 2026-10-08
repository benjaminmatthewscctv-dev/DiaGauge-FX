#include "obd.h"
#include "canbus.h"
#include "storage.h"
#include "board.h"
#include "fatfs/ff.h"
#include <string.h>
#include <stdio.h>

#define RING    16                 // must match canbus.c (how far back can_at can still reach)
#define MAXDTC  48

static int ext_mode = 0;           // 29-bit addressing

obd_live_t obd_live;
static int live = 0;
static uint32_t live_last = 0;
static unsigned live_idx = 0;
static const uint8_t LIVE_PIDS[] = { 0x0C, 0x0D, 0x05, 0x11, 0x04, 0x0F, 0x10, 0x2F, 0x42 };

static uint16_t keys[MAXDTC];
static char     codes[MAXDTC][6];
static char     descs[MAXDTC][80];
static int      ndtc;
static char     msg[96] = "no scan yet";

void obd_set_ext(int on) { ext_mode = !!on; }
int  obd_ext(void)       { return ext_mode; }
int  obd_count(void)     { return ndtc; }
const char *obd_message(void) { return msg; }
void obd_clear(void)     { ndtc = 0; strcpy(msg, "no scan yet"); }
void obd_live_set(int on) { live = !!on; if (live) { memset(&obd_live, 0, sizeof obd_live); live_last = 0; live_idx = 0; } }
int  obd_live_on(void)   { return live; }

int obd_get(int i, const char **code, const char **desc) {
  if (i < 0 || i >= ndtc) return -1;
  *code = codes[i];
  *desc = descs[i][0] ? descs[i] : "(not in card table)";
  return 0;
}

// ---------------------------------------------------------------- addressing
// Functional request id, whether an id is an ECU's reply, and the physical id to send flow control to.
static uint32_t req_id(void)              { return ext_mode ? 0x18DB33F1u : 0x7DFu; }
static int is_resp(const can_frame_t *f) {
  if (ext_mode) return f->ext && (f->id & 0xFFFFFF00u) == 0x18DAF100u;
  return !f->ext && f->id >= 0x7E8u && f->id <= 0x7EFu;
}
static uint32_t fc_id(uint32_t resp)      { return ext_mode ? (0x18DA00F1u | ((resp & 0xFFu) << 8)) : resp - 8u; }

// ---------------------------------------------------------------- the ISO-TP engine
// Sends one request and hands each complete reply payload to `cb` (single frames from any ECU as they arrive; one
// multi-frame reply reassembled with a flow-control frame). first_only stops after the first payload. Returns the
// number of payloads delivered, or -1 if the request could not be transmitted.
typedef void (*payload_cb)(const uint8_t *p, int n, void *ctx);

static int engine(const uint8_t *req, int reqlen, payload_cb cb, void *ctx, uint32_t timeout_ms, int first_only) {
  uint8_t frame[8] = { 0 };
  frame[0] = (uint8_t)reqlen;                              // single frame, PCI = payload length
  memcpy(frame + 1, req, reqlen > 7 ? 7 : reqlen);
  uint32_t cur = can_rx_seq();                             // only frames that arrive after this
  if (can_send(req_id(), ext_mode, frame, 8) != 0) return -1;

  int mf = 0; uint32_t mf_src = 0; uint8_t asmb[256]; int asm_len = 0, asm_total = 0, next_sn = 1;
  int delivered = 0;
  uint32_t deadline = HAL_GetTick() + timeout_ms;
  while ((int32_t)(HAL_GetTick() - deadline) < 0) {
    can_frame_t f;
    if (can_at(cur, &f) != 0) {
      uint32_t head = can_rx_seq();
      if ((int32_t)(head - cur) > RING) cur = head - RING; // fell behind the ring: skip what is gone
      continue;
    }
    cur++;
    if (!is_resp(&f) || f.len < 2) continue;
    uint8_t type = f.data[0] >> 4;
    if (type == 0) {                                        // single frame
      int plen = f.data[0] & 0x0F; if (plen > 7) plen = 7;
      cb(&f.data[1], plen, ctx); delivered++;
      if (first_only) return delivered;
    } else if (type == 1 && !mf) {                          // first frame of a multi-frame reply
      asm_total = ((f.data[0] & 0x0F) << 8) | f.data[1];
      if (asm_total > (int)sizeof asmb) asm_total = (int)sizeof asmb;
      asm_len = 0;
      for (int i = 2; i < 8 && asm_len < asm_total; i++) asmb[asm_len++] = f.data[i];
      mf = 1; mf_src = f.id; next_sn = 1;
      uint8_t fc[8] = { 0x30, 0x00, 0x00, 0, 0, 0, 0, 0 };  // clear to send, no block limit, no delay
      can_send(fc_id(f.id), ext_mode, fc, 8);
    } else if (type == 2 && mf && f.id == mf_src) {         // consecutive frame
      if ((f.data[0] & 0x0F) == (next_sn & 0x0F)) {
        next_sn++;
        for (int i = 1; i < 8 && asm_len < asm_total; i++) asmb[asm_len++] = f.data[i];
        if (asm_len >= asm_total) { cb(asmb, asm_len, ctx); delivered++; mf = 0; if (first_only) return delivered; }
      }
    }
  }
  return delivered;
}

static int ready(void) { return can_up() && !can_is_silent(); }

// ---------------------------------------------------------------- Mode 01: live data
typedef struct { uint8_t pid; uint8_t *out; int max; int n; } pid_ctx_t;
static void cb_pid(const uint8_t *p, int n, void *ctx) {
  pid_ctx_t *c = ctx;
  if (n >= 2 && p[0] == 0x41 && p[1] == c->pid && c->n < 0) {
    int k = n - 2; if (k > c->max) k = c->max;
    memcpy(c->out, p + 2, k); c->n = k;
  }
}
int obd_pid(uint8_t pid, uint8_t *out, int max) {
  if (!ready()) return -2;
  uint8_t req[2] = { 0x01, pid };
  pid_ctx_t c = { pid, out, max, -1 };
  if (engine(req, 2, cb_pid, &c, 150, 1) < 0) return -3;
  return c.n;                                               // -1 = no matching reply
}

static void decode(uint8_t pid, const uint8_t *d, int n) {
  int A = d[0], B = n > 1 ? d[1] : 0;
  switch (pid) {
    case 0x0C: obd_live.rpm = (256.0f * A + B) / 4.0f;     obd_live.ok |= OBD_RPM; break;
    case 0x0D: obd_live.speed_kmh = (float)A;               obd_live.ok |= OBD_SPEED; break;
    case 0x05: obd_live.coolant_c = (float)(A - 40);        obd_live.ok |= OBD_COOLANT; break;
    case 0x0F: obd_live.intake_c = (float)(A - 40);         obd_live.ok |= OBD_INTAKE; break;
    case 0x10: obd_live.maf_gs = (256.0f * A + B) / 100.0f; obd_live.ok |= OBD_MAF; break;
    case 0x11: obd_live.throttle_pct = A * 100.0f / 255.0f; obd_live.ok |= OBD_THROTTLE; break;
    case 0x2F: obd_live.fuel_pct = A * 100.0f / 255.0f;     obd_live.ok |= OBD_FUEL; break;
    case 0x04: obd_live.load_pct = A * 100.0f / 255.0f;     obd_live.ok |= OBD_LOAD; break;
    case 0x42: obd_live.volts = (256.0f * A + B) / 1000.0f; obd_live.ok |= OBD_VOLTS; break;
    default: return;
  }
  obd_live.updated = HAL_GetTick();
}

void obd_tick(void) {
  if (!live || !ready()) return;
  uint32_t now = HAL_GetTick();
  if (now - live_last < 90) return;                         // ~10 requests a second across the set
  live_last = now;
  uint8_t pid = LIVE_PIDS[live_idx++ % (sizeof LIVE_PIDS)];
  uint8_t d[4];
  int n = obd_pid(pid, d, sizeof d);
  if (n >= 1) decode(pid, d, n); else obd_live.errors++;
}

int obd_live_text(char *out, size_t n) {
  const obd_live_t *l = &obd_live;
  char rpm[12] = "-", spd[12] = "-", cool[12] = "-", iat[12] = "-", maf[12] = "-", thr[12] = "-", fuel[12] = "-", load[12] = "-", vlt[12] = "-";
  if (l->ok & OBD_RPM)      snprintf(rpm, sizeof rpm, "%d", (int)l->rpm);
  if (l->ok & OBD_SPEED)    snprintf(spd, sizeof spd, "%d", (int)l->speed_kmh);
  if (l->ok & OBD_COOLANT)  snprintf(cool, sizeof cool, "%d", (int)l->coolant_c);
  if (l->ok & OBD_INTAKE)   snprintf(iat, sizeof iat, "%d", (int)l->intake_c);
  if (l->ok & OBD_MAF)      snprintf(maf, sizeof maf, "%d.%02d", (int)l->maf_gs, (int)(l->maf_gs * 100) % 100);
  if (l->ok & OBD_THROTTLE) snprintf(thr, sizeof thr, "%d", (int)l->throttle_pct);
  if (l->ok & OBD_FUEL)     snprintf(fuel, sizeof fuel, "%d", (int)l->fuel_pct);
  if (l->ok & OBD_LOAD)     snprintf(load, sizeof load, "%d", (int)l->load_pct);
  if (l->ok & OBD_VOLTS)    snprintf(vlt, sizeof vlt, "%d.%02d", (int)l->volts, (int)(l->volts * 100) % 100);
  return snprintf(out, n, "live=%d rpm=%s spd=%s cool=%s iat=%s maf=%s thr=%s fuel=%s load=%s volt=%s age=%lu err=%lu",
                  live, rpm, spd, cool, iat, maf, thr, fuel, load, vlt,
                  (unsigned long)(l->updated ? HAL_GetTick() - l->updated : 0), (unsigned long)l->errors);
}

// ---------------------------------------------------------------- Mode 03 / 04: trouble codes
static void name_from_key(uint16_t k, char *out) {   // 2-byte DTC key -> "P0420" (same encoding as tools/extract_obd.py)
  static const char L[4] = { 'P', 'C', 'B', 'U' };
  snprintf(out, 6, "%c%u%03X", L[(k >> 14) & 3], (unsigned)((k >> 12) & 3), (unsigned)(k & 0x0FFF));
}

static void cb_dtc(const uint8_t *p, int nbytes, void *ctx) {   // [0x43][count][hi lo]...
  (void)ctx;
  if (nbytes < 2 || p[0] != 0x43) return;
  int count = p[1];
  for (int i = 0; i < count && ndtc < MAXDTC; i++) {
    int o = 2 + i * 2;
    if (o + 1 >= nbytes) break;
    uint16_t k = (uint16_t)((p[o] << 8) | p[o + 1]);
    if (k == 0) continue;                                    // 0x0000 = padding
    int dup = 0; for (int j = 0; j < ndtc; j++) if (keys[j] == k) dup = 1;
    if (dup) continue;
    keys[ndtc] = k; name_from_key(k, codes[ndtc]); descs[ndtc][0] = 0; ndtc++;
  }
}

// One pass over the card CSV filling in descriptions (block-read and split on newlines ourselves).
static void lookup_descs(void) {
  FIL fil;
  if (f_open(&fil, "/obd/dtc_english.csv", FA_READ) != FR_OK &&
      f_open(&fil, "/dtc_english.csv", FA_READ) != FR_OK) {
    snprintf(msg, sizeof msg, "%d DTC(s) - /obd/dtc_english.csv not on card", ndtc);
    return;
  }
  char line[192]; int ll = 0; UINT n; char buf[512]; int need = ndtc;
  for (;;) {
    if (f_read(&fil, buf, sizeof buf, &n) != FR_OK || n == 0) break;
    for (UINT i = 0; i < n; i++) {
      char c = buf[i];
      if (c == '\n' || ll >= (int)sizeof line - 1) {
        line[ll] = 0; ll = 0;
        char *c1 = strchr(line, ',');
        if (c1) {
          *c1 = 0;
          for (int k = 0; k < ndtc; k++) {
            if (descs[k][0] == 0 && strcmp(line, codes[k]) == 0) {
              char *c2 = strchr(c1 + 1, ',');
              if (c2) {
                char *d = c2 + 1;
                int L = (int)strlen(d); while (L && d[L - 1] == '\r') d[--L] = 0;
                if (d[0] == '"') { d++; L = (int)strlen(d); if (L && d[L - 1] == '"') d[L - 1] = 0; }
                strncpy(descs[k], d, sizeof descs[k] - 1); descs[k][sizeof descs[k] - 1] = 0;
              }
              need--;
            }
          }
          if (need <= 0) { f_close(&fil); snprintf(msg, sizeof msg, "%d DTC(s) via Mode 03", ndtc); return; }
        }
      } else if (c != '\r') {
        line[ll++] = c;
      }
    }
  }
  f_close(&fil);
  snprintf(msg, sizeof msg, "%d DTC(s) via Mode 03", ndtc);
}

int obd_scan(void) {
  if (!can_up())       { ndtc = 0; snprintf(msg, sizeof msg, "CAN is off - start it first (Cn500)"); return -1; }
  if (can_is_silent()) { ndtc = 0; snprintf(msg, sizeof msg, "CAN is listen-only - use Cn<kbps> to send"); return -2; }
  ndtc = 0;
  uint8_t req[1] = { 0x03 };
  int resp = engine(req, 1, cb_dtc, 0, 1200, 0);          // every ECU may answer: keep collecting
  if (resp < 0)  { snprintf(msg, sizeof msg, "could not transmit the request"); return -3; }
  if (ndtc == 0) { snprintf(msg, sizeof msg, "no DTCs (or no ECU answered Mode 03)"); return 0; }
  lookup_descs();
  return ndtc;
}

static void cb_flag(const uint8_t *p, int n, void *ctx) { if (n >= 1 && p[0] == 0x44) *(int *)ctx = 1; }
int obd_clear_codes(void) {
  if (!ready()) return -1;
  uint8_t req[1] = { 0x04 };
  int acked = 0;
  if (engine(req, 1, cb_flag, &acked, 1500, 0) < 0) return -2;
  if (acked) { ndtc = 0; snprintf(msg, sizeof msg, "codes cleared (Mode 04 acknowledged)"); return 0; }
  snprintf(msg, sizeof msg, "clear sent, no ECU acknowledged");
  return 1;
}
