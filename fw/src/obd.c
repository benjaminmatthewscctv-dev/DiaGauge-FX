#include "obd.h"
#include "canbus.h"
#include "storage.h"
#include "board.h"
#include "kwp.h"
#include "uds.h"
#include "fatfs/ff.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define RING    16                 // must match canbus.c (how far back can_at can still reach)
#define MAXDTC  48
#define MAXPOLL 32
#define CHUNK   6                  // PIDs per Mode 01 request when the ECU allows several

static int ext_mode = 0;           // 29-bit addressing

// ---------------------------------------------------------------- the Mode 01 decode table
// formula f: 0 = A*s + o   1 = (256A+B)*s + o   2 = A/200 (O2 sensor volts)
typedef struct { uint8_t pid; const char *key, *name, *unit; uint8_t f; float s, o; } pidinfo_t;
static const pidinfo_t TABLE[] = {
  { 0x04, "load",   "Engine load",                 "%",    0, 100.0f / 255, 0 },
  { 0x05, "cool",   "Coolant temp",                "C",    0, 1, -40 },
  { 0x06, "stft1",  "Short fuel trim B1",          "%",    0, 100.0f / 128, -100 },
  { 0x07, "ltft1",  "Long fuel trim B1",           "%",    0, 100.0f / 128, -100 },
  { 0x08, "stft2",  "Short fuel trim B2",          "%",    0, 100.0f / 128, -100 },
  { 0x09, "ltft2",  "Long fuel trim B2",           "%",    0, 100.0f / 128, -100 },
  { 0x0A, "fp",     "Fuel pressure",               "kPa",  0, 3, 0 },
  { 0x0B, "map",    "Intake manifold pressure",    "kPa",  0, 1, 0 },
  { 0x0C, "rpm",    "Engine RPM",                  "rpm",  1, 0.25f, 0 },
  { 0x0D, "spd",    "Vehicle speed",               "km/h", 0, 1, 0 },
  { 0x0E, "adv",    "Timing advance",              "deg",  0, 0.5f, -64 },
  { 0x0F, "iat",    "Intake air temp",             "C",    0, 1, -40 },
  { 0x10, "maf",    "MAF air flow",                "g/s",  1, 0.01f, 0 },
  { 0x11, "thr",    "Throttle position",           "%",    0, 100.0f / 255, 0 },
  { 0x14, "o2b1s1", "O2 B1S1 voltage",             "V",    2, 0, 0 },
  { 0x15, "o2b1s2", "O2 B1S2 voltage",             "V",    2, 0, 0 },
  { 0x1F, "run",    "Run time since start",        "s",    1, 1, 0 },
  { 0x21, "dmil",   "Distance with MIL on",        "km",   1, 1, 0 },
  { 0x22, "frp",    "Fuel rail pressure (rel)",    "kPa",  1, 0.079f, 0 },
  { 0x23, "frpg",   "Fuel rail pressure (gauge)",  "kPa",  1, 10, 0 },
  { 0x2C, "egr",    "Commanded EGR",               "%",    0, 100.0f / 255, 0 },
  { 0x2D, "egrerr", "EGR error",                   "%",    0, 100.0f / 128, -100 },
  { 0x2E, "purge",  "Evap purge",                  "%",    0, 100.0f / 255, 0 },
  { 0x2F, "fuel",   "Fuel level",                  "%",    0, 100.0f / 255, 0 },
  { 0x30, "warm",   "Warm-ups since clear",        "",     0, 1, 0 },
  { 0x31, "dclr",   "Distance since clear",        "km",   1, 1, 0 },
  { 0x33, "baro",   "Barometric pressure",         "kPa",  0, 1, 0 },
  { 0x3C, "cat11",  "Catalyst temp B1S1",          "C",    1, 0.1f, -40 },
  { 0x3D, "cat21",  "Catalyst temp B2S1",          "C",    1, 0.1f, -40 },
  { 0x3E, "cat12",  "Catalyst temp B1S2",          "C",    1, 0.1f, -40 },
  { 0x3F, "cat22",  "Catalyst temp B2S2",          "C",    1, 0.1f, -40 },
  { 0x42, "volt",   "Control module voltage",      "V",    1, 0.001f, 0 },
  { 0x43, "aload",  "Absolute load",               "%",    1, 100.0f / 255, 0 },
  { 0x44, "eqr",    "Commanded equivalence ratio", "",     1, 1.0f / 32768, 0 },
  { 0x45, "rthr",   "Relative throttle",           "%",    0, 100.0f / 255, 0 },
  { 0x46, "amb",    "Ambient air temp",            "C",    0, 1, -40 },
  { 0x47, "thrb",   "Absolute throttle B",         "%",    0, 100.0f / 255, 0 },
  { 0x49, "pedd",   "Accel pedal D",               "%",    0, 100.0f / 255, 0 },
  { 0x4A, "pede",   "Accel pedal E",               "%",    0, 100.0f / 255, 0 },
  { 0x4C, "cthr",   "Commanded throttle actuator", "%",    0, 100.0f / 255, 0 },
  { 0x4D, "tmil",   "Time with MIL on",            "min",  1, 1, 0 },
  { 0x4E, "tclr",   "Time since codes cleared",    "min",  1, 1, 0 },
  { 0x51, "ftype",  "Fuel type code",              "",     0, 1, 0 },
  { 0x52, "eth",    "Ethanol fuel",                "%",    0, 100.0f / 255, 0 },
  { 0x5A, "rped",   "Relative accel pedal",        "%",    0, 100.0f / 255, 0 },
  { 0x5C, "oil",    "Engine oil temp",             "C",    0, 1, -40 },
  { 0x5E, "frate",  "Fuel rate",                   "L/h",  1, 0.05f, 0 },
  { 0x61, "dtq",    "Driver demand torque",        "%",    0, 1, -125 },
  { 0x62, "atq",    "Actual engine torque",        "%",    0, 1, -125 },
  { 0x63, "rtq",    "Reference torque",            "Nm",   1, 1, 0 },
};
#define NTABLE ((int)(sizeof TABLE / sizeof TABLE[0]))

// data bytes each Mode 01 PID returns (SAE J1979), so several PIDs can be parsed out of one reply
static const uint8_t PIDLEN[0x66] = {
  4,4,2,2,1,1,1,1,1,1,1,1,2,1,1,1,  2,1,1,1,2,2,2,2,2,2,2,2,1,1,1,2,
  4,2,2,2,4,4,4,4,4,4,4,4,1,1,1,1,  1,2,2,1,4,4,4,4,4,4,4,4,2,2,2,2,
  4,4,2,2,2,1,1,1,1,1,1,1,1,2,2,4,  4,1,1,2,2,2,2,2,2,2,1,1,1,2,2,1,
  4,1,1,2,5,2 };
static int pidlen(uint8_t pid) { return pid < sizeof PIDLEN ? PIDLEN[pid] : 0; }

static const pidinfo_t *info(uint8_t pid) { for (int i = 0; i < NTABLE; i++) if (TABLE[i].pid == pid) return &TABLE[i]; return 0; }
int  obd_table_count(void) { return NTABLE; }
void obd_table_get(int i, uint8_t *pid, const char **key, const char **name, const char **unit) {
  if (i < 0 || i >= NTABLE) { *pid = 0; *key = *name = *unit = ""; return; }
  *pid = TABLE[i].pid; *key = TABLE[i].key; *name = TABLE[i].name; *unit = TABLE[i].unit;
}
int obd_pid_info(uint8_t pid, const char **key, const char **name, const char **unit) {
  const pidinfo_t *p = info(pid); if (!p) return 0;
  *key = p->key; *name = p->name; *unit = p->unit; return 1;
}

// ---------------------------------------------------------------- state
obd_live_t obd_live;
static float    pv[256];                 // latest decoded value per PID
static uint8_t  pok[256];
static uint32_t pt[256];
static uint8_t  sup[32];                 // supported-PID bitmap from the car
static int      discovered = 0;

static int live = 0, multi_ok = 1;
static uint32_t live_last = 0;
static unsigned chunk_idx = 0;
static const uint8_t DEFAULT_SET[] = { 0x0C, 0x0D, 0x05, 0x11, 0x04, 0x0F, 0x10, 0x2F, 0x42 };
static uint8_t poll_set[MAXPOLL]; static int poll_n = 0;

static FIL  logf; static int logging = 0; static int log_kwp = 0; static char logname[48]; static uint32_t log_flushed = 0;

// Also log the PCM's 21 1E enhanced block per row, for offline decoding of the engineering data against the OBD values.
void obd_log_kwp(int on) { log_kwp = on; if (on) uds_select(0x7E0, 0x7E8); }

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
int  obd_live_on(void)   { return live; }
int  obd_discovered(void) { return discovered; }
int  obd_supported(uint8_t pid) { return discovered ? (sup[pid >> 3] >> (7 - (pid & 7))) & 1 : 1; }
int  obd_poll_count(void) { return poll_n; }
float obd_value(uint8_t pid, int *ok) { if (ok) *ok = pok[pid]; return pv[pid]; }
int  obd_logging(void)   { return logging; }
const char *obd_log_name(void) { return logname; }

int obd_get(int i, const char **code, const char **desc) {
  if (i < 0 || i >= ndtc) return -1;
  *code = codes[i];
  *desc = descs[i][0] ? descs[i] : "(not in card table)";
  return 0;
}

// ---------------------------------------------------------------- addressing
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
  if (reqlen > 7) reqlen = 7;
  frame[0] = (uint8_t)reqlen;                              // single frame, PCI = payload length
  memcpy(frame + 1, req, reqlen);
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

// ---------------------------------------------------------------- Mode 01
static void decode(uint8_t pid, const uint8_t *d, int n) {
  const pidinfo_t *p = info(pid);
  if (!p || n < 1) return;
  int A = d[0], B = n > 1 ? d[1] : 0;
  float v = p->f == 1 ? (256.0f * A + B) * p->s + p->o : p->f == 2 ? A / 200.0f : A * p->s + p->o;
  pv[pid] = v; pok[pid] = 1; pt[pid] = HAL_GetTick();
  obd_live.updated = pt[pid];
  switch (pid) {                                            // mirror the dashboard subset for the display tiles
    case 0x0C: obd_live.rpm = v;          obd_live.ok |= OBD_RPM; break;
    case 0x0D: obd_live.speed_kmh = v;    obd_live.ok |= OBD_SPEED; break;
    case 0x05: obd_live.coolant_c = v;    obd_live.ok |= OBD_COOLANT; break;
    case 0x0F: obd_live.intake_c = v;     obd_live.ok |= OBD_INTAKE; break;
    case 0x10: obd_live.maf_gs = v;       obd_live.ok |= OBD_MAF; break;
    case 0x11: obd_live.throttle_pct = v; obd_live.ok |= OBD_THROTTLE; break;
    case 0x2F: obd_live.fuel_pct = v;     obd_live.ok |= OBD_FUEL; break;
    case 0x04: obd_live.load_pct = v;     obd_live.ok |= OBD_LOAD; break;
    case 0x42: obd_live.volts = v;        obd_live.ok |= OBD_VOLTS; break;
    default: break;
  }
}

// a Mode 01 reply: 0x41 then (pid, data...) repeated - several PIDs when several were asked for
typedef struct { int got; } m01_ctx_t;
static void cb_m01(const uint8_t *p, int n, void *ctx) {
  m01_ctx_t *c = ctx;
  if (n < 2 || p[0] != 0x41) return;
  int i = 1;
  while (i < n) {
    uint8_t pid = p[i]; int len = pidlen(pid);
    if (len == 0 || i + 1 + len > n) { if (len == 0 && i + 1 < n) decode(pid, p + i + 1, n - i - 1); break; }
    decode(pid, p + i + 1, len);
    c->got++;
    i += 1 + len;
  }
}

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
  if (c.n >= 0) decode(pid, out, c.n);
  return c.n;                                               // -1 = no matching reply
}

int obd_discover(void) {
  if (!ready()) return -1;
  memset(sup, 0, sizeof sup);
  int count = 0;
  for (int base = 0x00; base <= 0xC0; base += 0x20) {
    uint8_t d[4] = { 0 };
    uint8_t req[2] = { 0x01, (uint8_t)base };
    pid_ctx_t c = { (uint8_t)base, d, 4, -1 };
    if (engine(req, 2, cb_pid, &c, 400, 1) <= 0 || c.n < 4) break;
    sup[base >> 3] |= (uint8_t)(0x80 >> (base & 7)); count++;
    for (int bit = 0; bit < 32; bit++)
      if (d[bit >> 3] & (0x80 >> (bit & 7))) { int pid = base + bit + 1; if (pid < 256) { sup[pid >> 3] |= (uint8_t)(0x80 >> (pid & 7)); count++; } }
    if (!(d[3] & 1)) break;                                 // the next range is not supported
  }
  discovered = count > 0;
  return count;
}

int obd_set_poll(const uint8_t *pids, int n) {
  uint8_t tmp[MAXPOLL]; int k = 0;
  if (n <= 0) { pids = DEFAULT_SET; n = (int)sizeof DEFAULT_SET; }
  for (int i = 0; i < n && k < MAXPOLL; i++) if (!discovered || obd_supported(pids[i])) tmp[k++] = pids[i];
  if (k == 0) for (int i = 0; i < n && k < MAXPOLL; i++) tmp[k++] = pids[i];   // the car claims nothing: poll anyway
  memcpy(poll_set, tmp, (size_t)k); poll_n = k; chunk_idx = 0;
  return k;
}

void obd_live_set(int on) {
  live = !!on;
  if (!live) return;
  memset(&obd_live, 0, sizeof obd_live); memset(pok, 0, sizeof pok);
  live_last = 0; chunk_idx = 0; multi_ok = 1;
  if (!discovered) obd_discover();
  if (poll_n == 0) obd_set_poll(0, 0);
}

static int chunks(void) { return multi_ok ? (poll_n + CHUNK - 1) / CHUNK : poll_n; }

static void log_row(void) {
  if (!logging) return;
  char row[560]; int p = snprintf(row, sizeof row, "%lu", (unsigned long)HAL_GetTick());
  for (int i = 0; i < poll_n && p < (int)sizeof row - 16; i++) {
    if (pok[poll_set[i]]) { float v = pv[poll_set[i]]; p += snprintf(row + p, sizeof row - p, ",%d.%02d", (int)v, abs((int)(v * 100)) % 100); }
    else p += snprintf(row + p, sizeof row - p, ",");
  }
  if (log_kwp) {                                            // append the PCM 21 1E block as hex
    uint8_t rs[120]; int r = kwp_read_local(0x1E, rs, sizeof rs);
    p += snprintf(row + p, sizeof row - p, ",");
    for (int i = 2; i < r && p < (int)sizeof row - 4; i++) p += snprintf(row + p, sizeof row - p, "%02X", rs[i]);
  }
  p += snprintf(row + p, sizeof row - p, "\n");
  UINT w; if (f_write(&logf, row, (UINT)p, &w) != FR_OK) { logging = 0; f_close(&logf); return; }
  if (HAL_GetTick() - log_flushed > 2000) { f_sync(&logf); log_flushed = HAL_GetTick(); }
}

void obd_tick(void) {
  if (!live || !ready() || poll_n == 0) return;
  uint32_t now = HAL_GetTick();
  if (now - live_last < 60) return;
  live_last = now;
  int nch = chunks();
  if (multi_ok) {
    int start = (int)(chunk_idx % (unsigned)nch) * CHUNK, n = poll_n - start; if (n > CHUNK) n = CHUNK;
    uint8_t req[8] = { 0x01 }; memcpy(req + 1, poll_set + start, (size_t)n);
    m01_ctx_t c = { 0 };
    int r = engine(req, 1 + n, cb_m01, &c, 180, 1);
    if (r <= 0 || c.got == 0) {
      obd_live.errors++;
      if (n > 1 && obd_live.errors >= 3 && obd_live.ok == 0) multi_ok = 0;   // this ECU wants one PID at a time
    }
  } else {
    uint8_t d[8]; if (obd_pid(poll_set[chunk_idx % (unsigned)poll_n], d, sizeof d) < 0) obd_live.errors++;
  }
  chunk_idx++;
  if (chunk_idx % (unsigned)nch == 0) log_row();            // a full pass over the set
}

static void fmt(char *o, size_t n, float v) {
  float a = v < 0 ? -v : v;
  if (a >= 100) snprintf(o, n, "%d", (int)v);
  else snprintf(o, n, "%d.%02d", (int)v, (int)(a * 100) % 100);
}
int obd_live_text(char *out, size_t n) {
  static const uint8_t FIXED[] = { 0x0C, 0x0D, 0x05, 0x0F, 0x10, 0x11, 0x2F, 0x04, 0x42 };
  static const char *FK[] = { "rpm", "spd", "cool", "iat", "maf", "thr", "fuel", "load", "volt" };
  int p = snprintf(out, n, "live=%d", live);
  for (unsigned i = 0; i < sizeof FIXED; i++) {
    char v[16] = "-"; if (pok[FIXED[i]]) { if (FIXED[i] == 0x10 || FIXED[i] == 0x42) fmt(v, sizeof v, pv[FIXED[i]]); else snprintf(v, sizeof v, "%d", (int)pv[FIXED[i]]); }
    p += snprintf(out + p, n - p, " %s=%s", FK[i], v);
  }
  p += snprintf(out + p, n - p, " age=%lu err=%lu", (unsigned long)(obd_live.updated ? HAL_GetTick() - obd_live.updated : 0), (unsigned long)obd_live.errors);
  for (int i = 0; i < poll_n && p < (int)n - 24; i++) {     // everything else being polled, by key
    uint8_t pid = poll_set[i]; int fixed = 0;
    for (unsigned j = 0; j < sizeof FIXED; j++) if (FIXED[j] == pid) fixed = 1;
    if (fixed || !pok[pid]) continue;
    const pidinfo_t *pi = info(pid); char v[16]; fmt(v, sizeof v, pv[pid]);
    if (pi) p += snprintf(out + p, n - p, " %s=%s", pi->key, v); else p += snprintf(out + p, n - p, " p%02X=%s", pid, v);
  }
  return p;
}

// ---------------------------------------------------------------- Mode 09: identity
typedef struct { uint8_t pid; char *out; size_t n; int got; } id_ctx_t;
static void cb_id(const uint8_t *p, int n, void *ctx) {
  id_ctx_t *c = ctx;
  if (n < 3 || p[0] != 0x49 || p[1] != c->pid || c->got) return;
  size_t k = 0;
  for (int i = 3; i < n && k < c->n - 1; i++) if (p[i] >= 0x20 && p[i] < 0x7F) c->out[k++] = (char)p[i];
  c->out[k] = 0; c->got = 1;
}
int obd_identify(char *vin, size_t vn, char *cal, size_t cn) {
  if (!ready()) return -1;
  vin[0] = 0; if (cal && cn) cal[0] = 0;
  uint8_t req[2] = { 0x09, 0x02 };
  id_ctx_t c = { 0x02, vin, vn, 0 };
  engine(req, 2, cb_id, &c, 1500, 1);
  if (cal && cn) { uint8_t r2[2] = { 0x09, 0x04 }; id_ctx_t c2 = { 0x04, cal, cn, 0 }; engine(r2, 2, cb_id, &c2, 1500, 1); }
  return c.got ? 0 : 1;
}

// ---------------------------------------------------------------- logging
int obd_log_start(const char *name) {
  obd_log_stop();
  if (!sd_mounted()) return -1;
  f_mkdir("/obd"); f_mkdir("/obd/log");
  char path[80]; snprintf(path, sizeof path, "/obd/log/%s.csv", (name && *name) ? name : "live");
  if (f_open(&logf, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -2;
  char hdr[320]; int p = snprintf(hdr, sizeof hdr, "ms");
  for (int i = 0; i < poll_n && p < (int)sizeof hdr - 12; i++) { const pidinfo_t *pi = info(poll_set[i]); p += pi ? snprintf(hdr + p, sizeof hdr - p, ",%s", pi->key) : snprintf(hdr + p, sizeof hdr - p, ",p%02X", poll_set[i]); }
  if (log_kwp) p += snprintf(hdr + p, sizeof hdr - p, ",kwp1E");
  p += snprintf(hdr + p, sizeof hdr - p, "\n");
  UINT w; f_write(&logf, hdr, (UINT)p, &w); f_sync(&logf);
  strncpy(logname, path, sizeof logname - 1); logname[sizeof logname - 1] = 0;
  logging = 1; log_flushed = HAL_GetTick();
  return 0;
}
void obd_log_stop(void) { if (logging) { logging = 0; f_close(&logf); } log_kwp = 0; }

// ---------------------------------------------------------------- Modes 03 / 07 / 0A / 04: trouble codes
static void name_from_key(uint16_t k, char *out) {   // 2-byte DTC key -> "P0420" (same encoding as tools/extract_obd.py)
  static const char L[4] = { 'P', 'C', 'B', 'U' };
  snprintf(out, 6, "%c%u%03X", L[(k >> 14) & 3], (unsigned)((k >> 12) & 3), (unsigned)(k & 0x0FFF));
}
static void cb_dtc(const uint8_t *p, int nbytes, void *ctx) {   // [sid][count][hi lo]...
  uint8_t sid = *(uint8_t *)ctx;
  if (nbytes < 2 || p[0] != sid) return;
  int count = p[1];
  for (int i = 0; i < count && ndtc < MAXDTC; i++) {
    int o = 2 + i * 2;
    if (o + 1 >= nbytes) break;
    uint16_t k = (uint16_t)((p[o] << 8) | p[o + 1]);
    if (k == 0) continue;
    int dup = 0; for (int j = 0; j < ndtc; j++) if (keys[j] == k) dup = 1;
    if (dup) continue;
    keys[ndtc] = k; name_from_key(k, codes[ndtc]); descs[ndtc][0] = 0; ndtc++;
  }
}

static void lookup_descs(const char *what) {
  FIL fil;
  if (f_open(&fil, "/obd/dtc_english.csv", FA_READ) != FR_OK &&
      f_open(&fil, "/dtc_english.csv", FA_READ) != FR_OK) {
    snprintf(msg, sizeof msg, "%d %s DTC(s) - /obd/dtc_english.csv not on card", ndtc, what);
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
          if (need <= 0) { f_close(&fil); snprintf(msg, sizeof msg, "%d %s DTC(s)", ndtc, what); return; }
        }
      } else if (c != '\r') {
        line[ll++] = c;
      }
    }
  }
  f_close(&fil);
  snprintf(msg, sizeof msg, "%d %s DTC(s)", ndtc, what);
}

int obd_scan_mode(uint8_t mode) {
  const char *what = mode == 0x07 ? "pending" : mode == 0x0A ? "permanent" : "stored";
  if (!can_up())       { ndtc = 0; snprintf(msg, sizeof msg, "CAN is off - start it first (Cn500)"); return -1; }
  if (can_is_silent()) { ndtc = 0; snprintf(msg, sizeof msg, "CAN is listen-only - use Cn<kbps> to send"); return -2; }
  ndtc = 0;
  uint8_t req[1] = { mode }, sid = (uint8_t)(mode | 0x40);
  int resp = engine(req, 1, cb_dtc, &sid, 1200, 0);         // every ECU may answer: keep collecting
  if (resp < 0)  { snprintf(msg, sizeof msg, "could not transmit the request"); return -3; }
  if (ndtc == 0) { snprintf(msg, sizeof msg, "no %s DTCs (mode %02X)", what, mode); return 0; }
  lookup_descs(what);
  return ndtc;
}
int obd_scan(void) { return obd_scan_mode(0x03); }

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
