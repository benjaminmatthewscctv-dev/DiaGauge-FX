# Bench plan — connect & test the display + Nano, fix the mirror lines

The display (STM32F769) and the Nano ESP32 bridge are in the car. This is the plan for the next bench session: the firmware
builds we'll flash, how to flash each, and how to prove each one. Nothing here is flashed yet — it's staged and marked
**VERIFY ON BENCH**.

Two problems drive it:
1. **USB‑C can't enumerate when OBD is powered first** — a USB‑C VBUS/power‑role conflict (not a firmware pin clash; USB is OTG_HS on
   PB14/PB15, CAN is PA11/PA12, they don't overlap). Workaround today: plug the phone **before** OBD. Real fix: stop using the USB‑C
   port for the phone at all — reach the display through the Nano (BLE now, WiFi after the Nano reflash).
2. **Horizontal lines while mirroring** — LTDC FIFO underruns from SDRAM bus contention (decode writes vs. LTDC reads). Harmless,
   scales with frame rate. Fix is a display‑firmware change, measured against the display's own `S` underrun counter.

App side already shipped in **Gauge Link 1.9** (build 12): routes USB / Deckhub / **Display WiFi (Nano TCP 47820)** / **Bluetooth
(Nano NUS)**. The builds below make the hardware match.

---

## Build 1 — Nano `gauge_link` v0.3: first flash (BLE + car WiFi)

**The Nano is currently running the plain `uart_bridge.ino`** (USB‑serial only — no Bluetooth name advertises, confirmed by a phone
scan). So this is a **first flash of `gauge_link.ino`**, which is the gate for BOTH the Bluetooth and Display‑WiFi routes. It can only
be done over the Nano's **own USB port** from a PC — nothing can reprogram the Nano through the phone or the display.

**Goal:** the Nano advertises BLE "Gauge Link" and reaches the display over WiFi in the car with no router. Unlocks both new routes
in Gauge Link 1.9 while OBD stays plugged in.

**Changes to `link/gauge_link/gauge_link.ino`:**
- **Option B (STA):** add your phone's hotspot to `WIFI_NETWORKS` in the shared `arduino_secrets.h` — append `, {"<hotspot ssid>",
  "<hotspot pass>"}`. *(You edit this; secrets never go through me or into git.)* The Nano already cycles `WIFI_NETWORKS` in
  `wifiPolicy()`, so this alone makes it join the hotspot.
- **Option A (AP fallback):** when no known network joins within ~20 s, bring up its own `WIFI_AP_STA` SoftAP (`DiaGauge`,
  WPA2) while still retrying STA. In the car with no hotspot, the phone joins `DiaGauge` directly; the bridge is then at
  `192.168.4.1:47820` (mDNS may not resolve over SoftAP — use the IP in the app's "Bridge address" field).
- Keep BLE advertising up alongside WiFi (it already stays on when WiFi is off).

**Flash:** USB — `bash tools/build_link.sh COMxx` (Nano's own USB port). After the first USB flash, later ones go over WiFi:
`python tools/gauge_link.py link-update link/gauge_link/build/gauge_link.ino.bin`.

**Test:**
1. Bench WiFi: Nano joins home WiFi (already in `WIFI_NETWORKS`) → app → **Display WiFi**, address `gauge-link.local` → Connect →
   `H` identity comes back → mirror a frame, confirm it lands.
2. Car sim: turn the phone hotspot on, confirm the Nano joins it (serial log or `gauge_link.py` status), app connects by the Nano's
   hotspot IP.
3. AP fallback: with no known network, confirm `DiaGauge` appears, join it, app connects to `192.168.4.1`.

**Rollback:** the Nano keeps the last‑known‑good image; `tools/build_link.sh` reflashes v0.2 over USB.

---

## Build 2 — Display fw 1.13: LTDC underrun (mirror lines) fix

**Goal:** no horizontal lines while mirroring; `S` reports `ltdc underruns 0` under a sustained cast.

**Measure first (no flash):** with the display on USB at the bench, mirror a busy scene and read `S` repeatedly. Note the underrun
rate vs. mirror fps and vs. pixel clock (`f` command). That tells us which lever is enough.

**Candidate levers, cheapest first:**
- **A — lower pixel clock.** 24 MHz → 20 MHz drops LTDC reads from ~69 to ~58 MB/s (refresh 60→50 Hz). Runtime‑tunable with `f`
  today; bake the winning value into `board.h` if it clears underruns without visible flicker.
- **B — more blanking.** Raise `LCD_ACC_HBP` / `LCD_TOTAL_W` so the LTDC FIFO prefetches more per line. Small geometry risk
  (centering); revert if the image shifts.
- **F — RGB565 mirror layer.** Halves LTDC read bandwidth (~46 MB/s) and almost certainly kills underruns; costs color depth on
  video (acceptable for a cast). Bigger change: the decode path writes 565 and the layer format switches for mirror. Do this only
  if A+B aren't enough.

**Flash:** over USB from the bench — `python scratch flash_display.py COMxx release/firmware/DiaGauge-1.13.bin` (the proven direct
`w`‑command path), or publish with `tools/release-firmware.sh` and pull via Gauge Link.

**Test:** mirror 60 s, `S` → underruns stay 0; eyeball a flag/gradient scene for banding; confirm the gauge pages still look right.

**Rollback:** reflash 1.12 (`release/firmware/DiaGauge-1.12.bin`), it's byte‑known on deckhub.

---

## Build 3 (optional) — Nano `uart_bridge`: the flashing/recovery cable

No change needed — `uart_bridge/uart_bridge.ino` already bridges a PC's USB to the display's J1 (and raises BOOT0 on 8E1 for the STM32
ROM bootloader). Keep it as the recovery path if a display self‑update ever fails. Listed here so it's not forgotten. (Note: this is
what the Nano has on it right now, which is why Build 1 is a first flash of `gauge_link.ino`.)

---

## Build 4 (optional, app) — Gauge Link: "Update bridge" over WiFi

Once the Nano runs `gauge_link.ino`, it has an HTTP update API (port 80, `X-Deck-Token`). `tools/gauge_link.py link-update` uses it
today. Add a button in the app that POSTs a new Nano image to it over WiFi, so Nano updates no longer need a PC — the way the app
already updates the display. First flash still has to be USB; this is for every flash after.

---

## Connection test matrix (all four app routes)

| Route | Path | Needs | Proves |
|---|---|---|---|
| USB cable | phone USB‑C → display CDC | plug phone before OBD | baseline, mirroring, firmware flashing |
| Deckhub (WiFi) | phone → Pi → display USB | Pi wired to display | the Pi's second‑screen takeover |
| **Display WiFi** | phone → Nano TCP 47820 → J1 | Build 1 flashed | **OBD + mirror with USB‑C free** |
| **Bluetooth** | phone → Nano NUS → J1 | Nano on v0.2+ (already) | **OBD + control with zero setup, today** |

**End‑to‑end car goal:** OBD plugged in, phone on Bluetooth (or Display WiFi), Car/OBD + Modules cards live, USB‑C untouched.

---

## Order of operations on the bench
1. Display on USB → **measure** LTDC underruns, pick the lever → build & flash **fw 1.13** → confirm `S` = 0.
2. Nano on USB → add hotspot to `WIFI_NETWORKS`, build **v0.3** (AP fallback) → flash → confirm bench‑WiFi + AP routes.
3. Full rig: OBD + phone over Bluetooth, then Display WiFi → run the matrix above.
4. Publish fw 1.13 + (if changed) the app to deckhub; commit the firmware source.
