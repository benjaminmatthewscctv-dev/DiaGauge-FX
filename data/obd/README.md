# OBD-II DTC database (from the EK1 Pro / DiaGauge FX firmware)

Diagnostic Trouble Code tables lifted from the vendor's OBD database files
(`OBDDB_2_62_20210910.bin` / `Eng_OBDDB_2_62_20210910.bin`, firmware pack V1.45),
decoded by [`tools/extract_obd.py`](../../tools/extract_obd.py).

| file | language | codes |
|---|---|---|
| `dtc_english.csv` | English | 3,820 |
| `dtc_korean.csv` | Korean (the EK1 Pro is a Korean product) | 3,823 |

Columns: `dtc_code` (e.g. `P0420`), `key_hex` (the raw 2-byte SAE J2012 key), `description`.
Breakdown: ~2,576 P (powertrain), 780 U (network), 253 B (body), 211 C (chassis).

The `key_hex` is the standard 2-byte DTC encoding also seen on the wire in an OBD-II
**Mode $03** (stored DTCs) response: bits 15-14 pick the letter (`00`=P `01`=C `10`=B `11`=U),
bits 13-12 the first digit, bits 11-0 the last three hex digits. So a CAN read of stored
codes maps straight into these tables for human-readable fault text — see the CAN monitor
in the firmware (`Cn500`, then a Mode $03 request).

Re-generate with:

```
python tools/extract_obd.py <Eng_OBDDB.bin> <OBDDB.bin> -o data/obd
```

The vendor `.bin` files are not committed (they are the manufacturer's data); only the
decoded standard-code tables are kept here.
