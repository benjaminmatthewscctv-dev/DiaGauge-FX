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

## Enhanced live data (PCM 7E0, 21 01) — DECODE IN PROGRESS
Captured key‑on/engine‑off; bytes after `61 01`:
```
03 20 17 00 00 54 0D 00 01 01 43 63 58 49 80 90 3B 1D 01 5D 63 19 B8 00 2D …  (84 bytes total, truncated by the console line buffer)
```
Naming the fields needs **correlation**: capture the full block at known states (engine off, warm idle, revving) and line each byte
up against the generic OBD values we already read (RPM, coolant, IAT, throttle, load, O2). Do NOT guess byte meanings — confirm each.

**Method to finish this map:**
1. Firmware: chunk `Ckr` output so the full 84‑byte block prints (the line buffer truncates it today).
2. Engine running: capture `21 01`/`21 08`/`21 1A` alongside a Mode‑01 snapshot (`Cv`) a few times while varying RPM/throttle.
3. Match moving bytes to the OBD values; fixed bytes are config/flags. Record as `lid,offset,width,key,name,unit,scale,offset` rows.

## Phase 3 — manufacturer controls (NOT yet implemented; each behind safety rails)
- **0x27 SecurityAccess** (seed/key) — required before any write/actuate. Research the 2008 Chrysler algorithm for these part numbers.
- **0x30 InputOutputControlByLocalIdentifier** — actuator tests (cooling fan, solenoids, the intake short‑runner valve behind P2017).
- **0x31 StartRoutine** — self‑tests, relearns, resets.
- **0x3B WriteDataByLocalIdentifier** — coding/configuration.
Rails for every control: stationary + correct session, per‑action confirmation, read‑before‑write backup, keep‑alive auto‑revert, audit log.
