// KWP2000 (ISO 14230) services for the 2008-era Chrysler bus. See kwp.h. Built on uds.c's ISO-TP transport (uds_xfer) and
// module selection (uds_select) - no separate transport. Read-only: identity, enhanced live data, session control.
#include "kwp.h"
#include "uds.h"
#include <stdio.h>
#include <string.h>

int kwp_read_ecu_id(uint8_t id, uint8_t *out, int max) {
  uint8_t req[2] = { 0x1A, id };
  return uds_xfer(req, 2, out, max, 1500);
}

int kwp_read_local(uint8_t lid, uint8_t *out, int max) {
  uint8_t req[2] = { 0x21, lid };
  return uds_xfer(req, 2, out, max, 1500);
}

int kwp_session(uint8_t sub) {
  uint8_t req[2] = { 0x10, sub }, rs[8];
  int r = uds_xfer(req, 2, rs, sizeof rs, 1500);
  return r < 0 ? r : 0;
}

int kwp_ascii(const uint8_t *d, int n, char *out, size_t on) {
  size_t k = 0;
  for (int i = 0; i < n && k + 1 < on; i++)
    if (d[i] >= 0x20 && d[i] < 0x7F) out[k++] = (char)d[i];
  if (on) out[k] = 0;
  return (int)k;
}

void kwp_hexdump(const uint8_t *d, int n, void (*say)(const char *)) {
  char line[96];
  for (int off = 0; off < n; off += 24) {
    int p = snprintf(line, sizeof line, "  ");
    for (int i = off; i < off + 24 && i < n; i++) p += snprintf(line + p, sizeof line - p, "%02X ", d[i]);
    snprintf(line + p, sizeof line - p, "\r\n");
    say(line);
  }
}

int kwp_identify(char *part, size_t pn, char *vin, size_t vn) {
  uint8_t rs[64];
  if (part && pn) {
    part[0] = 0;
    int r = kwp_read_ecu_id(0x87, rs, sizeof rs);     // 0x87 = part number on these modules
    if (r > 2) kwp_ascii(rs + 2, r - 2, part, pn);
  }
  if (vin && vn) {
    vin[0] = 0;
    int r = kwp_read_ecu_id(0x90, rs, sizeof rs);      // 0x90 = VIN
    if (r > 2) kwp_ascii(rs + 2, r - 2, vin, vn);
  }
  return 0;
}
