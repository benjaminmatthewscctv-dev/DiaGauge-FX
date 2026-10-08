#include "obd.h"
#include "canbus.h"
#include "storage.h"
#include "board.h"
#include "fatfs/ff.h"
#include <string.h>
#include <stdio.h>

// 11-bit OBD-II addressing: functional request on 0x7DF, ECUs answer on 0x7E8..0x7EF. For a multi-frame
// answer the flow-control frame goes to that ECU's physical request id (its response id minus 8).
#define REQ_ID  0x7DFu
#define RESP_LO 0x7E8u
#define RESP_HI 0x7EFu
#define RING    16                 // must match canbus.c (how far back can_at can still reach)
#define MAXDTC  48

static uint16_t keys[MAXDTC];
static char     codes[MAXDTC][6];
static char     descs[MAXDTC][80];
static int      ndtc;
static char     msg[96] = "no scan yet";

int         obd_count(void)   { return ndtc; }
const char *obd_message(void) { return msg; }
void        obd_clear(void)   { ndtc = 0; strcpy(msg, "no scan yet"); }

int obd_get(int i, const char **code, const char **desc) {
  if (i < 0 || i >= ndtc) return -1;
  *code = codes[i];
  *desc = descs[i][0] ? descs[i] : "(not in card table)";
  return 0;
}

// 2-byte DTC key -> "P0420" style text (same encoding as tools/extract_obd.py)
static void name_from_key(uint16_t k, char *out) {
  static const char L[4] = { 'P', 'C', 'B', 'U' };
  snprintf(out, 6, "%c%u%03X", L[(k >> 14) & 3], (unsigned)((k >> 12) & 3), (unsigned)(k & 0x0FFF));
}

// Parse a reassembled Mode 03 payload: [0x43][count][hi lo]...  (nbytes = valid bytes in p)
static void add_pairs(const uint8_t *p, int nbytes) {
  if (nbytes < 2 || p[0] != 0x43) return;
  int count = p[1];
  for (int i = 0; i < count && ndtc < MAXDTC; i++) {
    int o = 2 + i * 2;
    if (o + 1 >= nbytes) break;
    uint16_t k = (uint16_t)((p[o] << 8) | p[o + 1]);
    if (k == 0) continue;                                  // 0x0000 = padding / no code
    for (int j = 0; j < ndtc; j++) if (keys[j] == k) { k = 0; break; }
    if (k == 0) continue;                                  // already have it
    keys[ndtc] = (uint16_t)((p[o] << 8) | p[o + 1]);
    name_from_key(keys[ndtc], codes[ndtc]);
    descs[ndtc][0] = 0;
    ndtc++;
  }
}

// Send the request and gather the ISO-TP response(s) for a short window. Returns the number of
// responding ECUs (0 = silence). One multi-frame stream is reassembled at a time; single frames
// from any ECU are taken as they arrive.
static int collect(void) {
  uint8_t req[8] = { 0x01, 0x03, 0, 0, 0, 0, 0, 0 };       // SF, length 1, service 0x03 (no PID)
  uint32_t cur = can_rx_seq();                             // only look at frames that arrive after this
  if (can_send(REQ_ID, 0, req, 8) != 0) return -1;

  int mf = 0; uint32_t mf_src = 0; uint8_t asmb[256]; int asm_len = 0, asm_total = 0, next_sn = 1;
  int responders = 0;
  uint32_t deadline = HAL_GetTick() + 1200;
  while ((int32_t)(HAL_GetTick() - deadline) < 0) {
    can_frame_t f;
    if (can_at(cur, &f) != 0) {                            // nothing new, or we fell behind the ring
      uint32_t head = can_rx_seq();
      if ((int32_t)(head - cur) > RING) cur = head - RING; // lost frames: skip to what is still held
      continue;
    }
    cur++;
    if (f.ext || f.id < RESP_LO || f.id > RESP_HI || f.len < 2) continue;
    uint8_t type = f.data[0] >> 4;
    if (type == 0) {                                        // single frame
      int plen = f.data[0] & 0x0F;
      if (plen > 7) plen = 7;
      if (f.data[1] == 0x43) { add_pairs(&f.data[1], plen); responders++; }
    } else if (type == 1 && !mf) {                          // first frame of a multi-frame reply
      asm_total = ((f.data[0] & 0x0F) << 8) | f.data[1];
      if (asm_total > (int)sizeof asmb) asm_total = (int)sizeof asmb;
      asm_len = 0;
      for (int i = 2; i < 8 && asm_len < asm_total; i++) asmb[asm_len++] = f.data[i];
      mf = 1; mf_src = f.id; next_sn = 1;
      uint8_t fc[8] = { 0x30, 0x00, 0x00, 0, 0, 0, 0, 0 };  // flow control: clear to send, no block limit, no delay
      can_send(f.id - 8, 0, fc, 8);
    } else if (type == 2 && mf && f.id == mf_src) {          // consecutive frame
      if ((f.data[0] & 0x0F) == (next_sn & 0x0F)) {
        next_sn++;
        for (int i = 1; i < 8 && asm_len < asm_total; i++) asmb[asm_len++] = f.data[i];
        if (asm_len >= asm_total) { add_pairs(asmb, asm_len); responders++; mf = 0; }
      }
    }
  }
  return responders;
}

// One pass over the card CSV, filling in descriptions for the codes we found. Block-read and split on
// newlines ourselves (sd_cat hands back fixed chunks, not whole lines).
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
  if (!can_up())        { ndtc = 0; snprintf(msg, sizeof msg, "CAN is off - start it first (Cn500)"); return -1; }
  if (can_is_silent())  { ndtc = 0; snprintf(msg, sizeof msg, "CAN is listen-only - use Cn<kbps> to send"); return -2; }
  ndtc = 0;
  int resp = collect();
  if (resp < 0)         { snprintf(msg, sizeof msg, "could not transmit the request"); return -3; }
  if (ndtc == 0)        { snprintf(msg, sizeof msg, "no DTCs (or no ECU answered Mode 03)"); return 0; }
  lookup_descs();
  return ndtc;
}
