// OBD-II stored-DTC reader for the CAN page.
//
// Sends a Mode 03 ("request stored DTCs") query on the CAN bus, reassembles the ISO-TP (ISO 15765-2)
// response, decodes each 2-byte SAE J2012 code (P/C/B/U) and looks its text up in /obd/dtc_english.csv
// on the microSD - the table is 200 KB of descriptions, far too big for the 256 KB app flash, so it
// lives on the card (put it there with the repo's data/obd/dtc_english.csv). Needs CAN up in NORMAL
// mode, because Mode 03 is an active request the tester transmits (listen-only cannot drive the bus).
#pragma once
#include <stddef.h>

int         obd_scan(void);     // run one Mode 03 read; returns DTC count (>=0) or <0 if CAN is not ready
int         obd_count(void);    // DTCs decoded by the last scan
int         obd_get(int i, const char **code, const char **desc);   // 0 = ok; desc is "" -> a fallback string
const char *obd_message(void);  // one-line status of the last scan, for the UI / serial
void        obd_clear(void);    // forget the last scan (CAN page returns to the raw frame monitor)
