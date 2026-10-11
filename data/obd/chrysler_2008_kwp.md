# 2008 Chrysler Sebring — KWP2000 diagnostic map

VIN `1C3LC45K98N128584`, 2.4 L. CAN‑C 500 kbps, 11‑bit, OBD pins 6/14. The modules predate UDS (ISO 14229); they speak
**KWP2000 (ISO 14230)**. Confirmed on the car (read‑only). Drive it with firmware 1.13's `Ck` commands (`Cue <req>` to select first),
or raw `Cux`.

## Modules on CAN‑C
| Name | Req | Resp | Part # (1A 87) | Notes |
|---|---|---|---|---|
| PCM (engine) | 7E0 | 7E8 | `05187254AD` | full KWP: 1A, 21, 10 85/92 |
| TCM (transmission) | 7E1 | 7E9 | `05187248AD` | subset: 1A 87/90, 10 92 |
| module 784 (chassis, likely ABS/ESP) | 784 | 785 | `68005340AD` | 1A 87/90, 21 01/1A, 10 92 |
| (7E2, 7DF functional) | | | | 7DF = broadcast; 7E2 overlaps 785/7E9 |

## Services that answer (SID → positive = SID+0x40)
- **0x1A ReadEcuIdentification** → 5A. ids: `80` full block, `87` part number, `90` VIN, `96` software/cal, `9B` build.
- **0x21 ReadDataByLocalIdentifier** → 61. Enhanced live data blocks: `01`, `08`, `1A` seen on the PCM.
- **0x10 StartDiagnosticSession** → 50. Subfunctions: `85` (default diagnostic) and `92` both accepted; `C0` needs "conditions
  correct" (a higher‑privilege session — likely security‑gated).
- UDS equivalents (`10 03`, `22 Fxxx`) are **rejected** — don't use them on this car.

## Identity blocks (decoded, PCM 7E0)
- `1A 87` → part number **`05187254AD`** (preceded by 10 binary bytes: `02 08 02 11 FF 33 31 07 02 00` = hw/diag version fields).
- `1A 90` → VIN **`1C3LC45K98N128584`**.
- `1A 96` → **`05187254AD`** (software/calibration part, zero‑padded).
- `1A 9B` → `01 01 01 04 07 12 B1 23 45 67` — version `01 01 01`, then a build/date field `04 07 12` and serial `B1 23 45 67` (tentative).
- `1A 80` → 191‑byte superset: `[10 binary hdr] 05187254AD <VIN> …` (supplier/date/software fields follow; capture full block to map).

## Enhanced live data (PCM 7E0) — the live block is `21 1E`
The PCM answers many `21 xx` local IDs. Most are **static** config/calibration, including `21 01/02` (do NOT use them for live
data). The dynamic engineering block is **`21 1E`** (97 data bytes after the `61 1E` echo). The `21 07–0E` family (26 bytes,
`02 00 54 XX …`) also moves but is secondary. Method proven 2026-10-11: capture the block with RPM sampled immediately before and
after, keep only steady‑RPM samples (skew‑free), correlate each byte/16‑bit pair against the OBD value, then confirm live.

**Confirmed field (data offsets, 0‑based, after the `61 1E` echo):**
- **`21 1E` [56:57] big‑endian = engine RPM**, in rpm units directly (≈1:1). r=0.998; live‑verified at steady state
  (2665/2653, 2609/2599, 2515/2483). Transient mismatches are only read‑timing skew.

**Strong candidates still to disambiguate** (they all rose with RPM at wide‑open steady states; separate them by varying
throttle/temperature independently, not just RPM): single bytes `[32]` (2→140 swing) and `[77]` (57→246) look like load/airflow;
`[60]` (149→255); binary flags `[31] [39] [50] [52] [76]` flip 0→1 just off idle (an "off‑idle/closed‑loop" status set). Coolant and
throttle couldn't be separated yet because they barely varied during the RPM sweep.

**Next:** vary coolant (cold→warm) and throttle/load independently and repeat the capture to name those fields; then write the map as
`lid,offset,width,key,name,unit,scale,offset` rows and wire a decoded live view.

## Phase 3 — manufacturer controls (NOT yet implemented; each behind safety rails)
- **0x27 SecurityAccess** (seed/key) — required before any write/actuate. Research the 2008 Chrysler algorithm for these part numbers.
- **0x30 InputOutputControlByLocalIdentifier** — actuator tests (cooling fan, solenoids, the intake short‑runner valve behind P2017).
- **0x31 StartRoutine** — self‑tests, relearns, resets.
- **0x3B WriteDataByLocalIdentifier** — coding/configuration.
Rails for every control: stationary + correct session, per‑action confirmation, read‑before‑write backup, keep‑alive auto‑revert, audit log.
