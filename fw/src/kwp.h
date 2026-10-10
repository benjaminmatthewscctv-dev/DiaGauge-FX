// KWP2000 (ISO 14230) services over ISO-TP, for the 2008-era Chrysler modules that predate UDS (ISO 14229).
//
// The Sebring's PCM/TCM/etc. reject UDS (0x10 03, 0x22 Fxxx) but answer the KWP2000 service set: 0x1A ReadEcuIdentification,
// 0x21 ReadDataByLocalIdentifier (enhanced live data), 0x10 StartDiagnosticSession with Chrysler subfunctions (0x85/0x92).
// This rides the same point-to-point transport and module selection as uds.c - call uds_select() first, then these.
// Read-only here (identity, live data, session). Security access, IO control, routines and writes are Phase 3.
#pragma once
#include <stddef.h>
#include <stdint.h>

// 0x1A <id>: ECU identification block. Common ids: 0x80 full, 0x87 part number, 0x90 VIN, 0x96 software, 0x9B build.
// Returns the response length (out[0]=0x5A, out[1]=id, then data), or <0 as uds_xfer (-3 no reply, -4 negative response).
int kwp_read_ecu_id(uint8_t id, uint8_t *out, int max);

// 0x21 <lid>: ReadDataByLocalIdentifier - the manufacturer live/enhanced data blocks. out[0]=0x61, out[1]=lid, then data.
int kwp_read_local(uint8_t lid, uint8_t *out, int max);

// 0x10 <sub>: StartDiagnosticSession. Chrysler: 0x85 (default diagnostic), 0x92 (extended). Returns 0 ok, <0 as uds_xfer.
int kwp_session(uint8_t sub);

// Convenience: identify the selected module. Fills part number (1A 87) and VIN (1A 90) as strings. Returns 0.
int kwp_identify(char *part, size_t pn, char *vin, size_t vn);

// Copy the printable ASCII run out of a response block (for the identification blocks). Returns the length written.
int kwp_ascii(const uint8_t *d, int n, char *out, size_t on);

// Print a byte block as chunked hex ("  AA BB CC ..." rows of 24) via a say-style callback, so long blocks aren't truncated.
void kwp_hexdump(const uint8_t *d, int n, void (*say)(const char *));
