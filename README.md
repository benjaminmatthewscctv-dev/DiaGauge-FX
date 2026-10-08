# DiaGauge FX → cyberdeck display

A salvaged Estronix DiaGauge FX automotive gauge (board `DIAGAUGE_FX_MP01 Ver R2`, STM32F769NIH6, 32 MB SDRAM,
800x480 RGB panel) running our own firmware as a serial terminal / display head. Bring-up completed 2026-09-18.

## Folder
- `backup/` — full 2 MB dump of the factory firmware + option bytes (sha256 9cc1c41f…). Restore with `tools/bl_flash.py backup/diagauge_fx_flash_2MB.bin`.
- `fw/` — PlatformIO project (platform `ststm32`, board `disco_f769ni`, framework `stm32cube`). `pio run` builds `fw/.pio/build/diagauge/firmware.bin`.
  - `src/board.h` recovered pinout and display/SDRAM parameters · `src/display.c` LTDC, backlight PWM, panel power ·
    `src/sdram.c` FMC SDRAM · `src/console.c` terminal renderer · `src/font12x24.h` generated font · `src/main.c`
- `tools/` — `bl_flash.py` (flash via ROM bootloader), `bl_dump.py`, `bl_probe2.py`, `uart_bridge/` (Nano ESP32 bridge sketch),
  `gen_font.py`, `term.py` (send text / escapes / maintenance commands to the panel).
- `PINOUT.md` — every recovered pin, with roles.

## Hardware hookup
Arduino Nano ESP32 running `tools/uart_bridge` as a USB↔UART bridge (the gauge's own USB is on the OTG_HS port, which the
ROM bootloader cannot serve, so DFU is impossible; SWD is disabled by the stock firmware but the ROM UART bootloader works).

| Nano ESP32 | Gauge J1 (square pad = pin 1, right-hand end) |
|---|---|
| GND | J1-2 GND |
| D0 / RX0 | J1-4 STM32 TX (USART1 PA9) |
| D1 / TX0 | J1-5 STM32 RX (USART1 PA10) |
| — | J1-1 3.3 V (never connect) |
| jumper J1-3 ↔ J1-1 | BOOT0 high → ROM bootloader on next power-up |

Gauge powered from its own mini-USB. SW1 pads = reset.

## Flashing
1. Jumper J1-3 to J1-1. Start `python tools/bl_session.py fw/.pio/build/diagauge/firmware.bin` — ONE held-open session: it opens the port first, waits up to 5 min, then syncs, identifies, reads option bytes, lifts readout/write protection if set (readout-unprotect mass-erases the chip, which is fine), erases, writes, verifies and jumps. Never close and reopen the port mid-session: each open makes the bridge rebuild its UART and the stray byte desynchronises the bootloader's command parser. `bl_flash_legacy.py` is the older per-step tool; avoid it.
2. Unplug/replug the gauge USB. The script syncs the bootloader, erases only the sectors the image spans, writes, verifies, and jumps.
3. Remove the jumper to have the firmware boot by itself on power-up.
Never let a tool toggle DTR/RTS on the Nano port (it reboots the Nano into ROM download mode; recover with
`esptool --chip esp32s3 --port COMx --before no_reset --after hard_reset chip_id`).

## Terminal protocol (USART1 on J1, 115200 8N1)
66 columns × 20 rows, 12×24 font. Handles CR LF BS TAB FF; `ESC c` reset; `ESC[H`/`ESC[r;cH` cursor, `ESC[2J` clear,
`ESC[K` clear line, `ESC[A-D` moves, `ESC[s`/`ESC[u` save/restore, `ESC[m` colours 30-37/90-97 fg, 40-47/100-107 bg, 1 bold, 7 inverse, 0 reset.
Maintenance commands ride inside `ESC _ <cmd> ESC \`: `b<0-9>` backlight (capped 70 % on USB power), `h<idx>`/`l<idx>` hold an output
high/low, `p`/`P` PA4, `s` SDRAM test, `c` colour bars, `T<1-5>` test patterns (checker, lines, ramps, gradient, bars),
`I` raw image (then 800x480x3 bytes B,G,R straight into the framebuffer), `B<1|2|4|9>` switch USART1 to 115200/230400/460800/921600,
`v<hex>` LTDC polarity combo, `f<0-9>` pixel clock 12+4n MHz, `S` receive statistics. Receive is interrupt-driven into a 64 KB ring.

Examples: `python tools/term.py --image photo.jpg --fast` (resizes to 800x480, pushes at 921600, drops back) · `python tools/term.py --pattern 3` · `python tools/term.py --demo` · `python tools/term.py "\e[1;92mhello\e[0m\r\n"` · `python tools/term.py --apc b4`

## Full suite firmware (m9, flashed 2026-09-18)
Everything mapped on the board is now a feature (RAM 18 %, flash 4.8 %). Verified on the hardware the same evening: SD mount (Pi boot card, FAT32, long
names), QSPI 4-byte reads, ADC vitals, CAN1 bring-up, canvas drawing, binary download, button page cycling, RTC on the LSE crystal surviving power cycles
(needed the F7's RTC APB clock bit, see PINOUT), native USB CDC as COM17 (0483:5740) driving the same command set, and USB mass-storage mode
(`M`) mounting the microSD on Windows as a removable drive with the gauge acting as the card reader (`Mc` returns to serial). Mode switches and boot force a
real detach (PHY off + D+/D- driven low 300 ms) because Windows ignored the OTG soft-disconnect alone.
Flash updates with `python tools/bl_session.py fw/.pio/build/diagauge/firmware.bin` exactly as before.

**Pages** (MAIN button PD4 short press cycles; hold = page action; PC0/PC1 = previous/next item; PC3 = action):
dashboard (vitals, storage, links, inputs, 1 Hz) · terminal (the VT100 console, now 66x19 under a 24 px status bar) ·
images (24-bit BMPs from `/images` on the microSD, hold = next, optional slideshow) · clock (RTC, big digits, 12/24 h) ·
CAN monitor (last 15 frames, rate, errors) · canvas (host draws here) · about (pinout + command list).
Idle dimming after 120 s (configurable), any button/serial/touch input wakes it. Settings persist in the last 4 KB of the QSPI flash
(backlight, start page, dim, CAN, USB mode, image folder) and survive power cycles; hold MAIN at boot to ignore them.

**Storage**: FatFs R0.13 with exFAT (the 64 GB card) on SDMMC2, 1-bit bus, hot-plug on PG11. QSPI NOR driver in 4-byte address mode reaches all 64 MB;
`q` backs the whole chip up to `/qspi_backup.bin` on the card. **USB-C**: CDC serial console by default (0483:5740, no driver) or, on `M`, a
mass-storage device exposing the microSD (0483:5720) so BMPs can be dropped on it from the PC; `Mc` returns to serial; `Mb1` + `x` makes drive mode the boot default.
**CAN1** (PA11/PA12): listen-only at 500 kbps by default so it is safe on a live vehicle bus; `Cn500` enables transmit. **RTC** on the LSE crystal, set from the host.

**Host API** (`ESC _ <cmd> ESC \`, on J1, USART3 or USB CDC; `?` lists everything): `G<n>`/`g`/`gg` pages · `b<0-7>` backlight · `d<sec>` idle dim ·
`k<YYYYMMDDhhmmss>`/`K` clock · `m` vitals · `S` link stats · `x` save settings · `Z` defaults · `L<dir>` list · `R<file>` cat · `F<file>` binary download
(`file <n>\n` + bytes) · `U<file> <n>` upload n raw bytes · `V<file>` view BMP · `Y<file>` screenshot to SD · `Q<hexaddr> <n>` QSPI dump · `q[file]` QSPI backup ·
`N<dir>` image folder · `C<kbps>` CAN listen-only, `Cn<kbps>` normal, `Cs` stats, `Cx <id> <hex..>` send, `C0` off · canvas drawing `Dc <rgb>`, `Dr x y w h <rgb>`,
`Do` outline, `Dl x1 y1 x2 y2 <rgb>`, `Dt x y scale <rgb> text`, `DT x y scale <fg> <bg> text`, `Db x y w h pct <rgb>` · `M`/`Mc`/`Mb<0|1>` USB mode ·
`I` raw image · `T1-5` patterns · `e` explorer · `B<1|2|4|9>` baud · plus the older pin/touch probes (`h l p P s v f W u t X z i r`).

`tools/deck.py` wraps all of it: `deck.py clock`, `deck.py put photo.jpg /images/a.bmp --fast` (converts with Pillow), `deck.py get /screenshot.bmp out.bmp`,
`deck.py page clock`, `deck.py can 500`, `deck.py usb msc`, `deck.py draw "Dc 000000" "Dt 20 40 3 80ff80 hello"`. It finds the gauge's own USB port first, then the Nano bridge.

Source map: `gfx.c` DMA2D fills/blits, scalable text, BMP viewer, screenshot · `storage.c` SD + FatFs glue (`fatfs/`), QSPI, settings · `vitals.c` ADC + RTC ·
`canbus.c` · `input.c` debounced buttons · `ui.c` status bar + pages · `usb_device.c` CDC/MSC switching, `usbd_storage_if.c` · `main.c` command handler and main loop.
Untested on hardware (nothing in this list has run on the board yet): the SD 12 MHz clock, exFAT mount, QSPI 4-byte commands, MSC mode, CAN, DMA2D, buttons A/B/C.

## m10: self-update over USB, video, second monitor (2026-09-18 evening, verified on hardware)
- **Self-update, no jumper**: `python tools/deck.py flash fw/.pio/build/diagauge/firmware.bin` sends the image over USB (or J1), the gauge checks
  length/CRC/vectors, programs itself from a routine linked into flash sector 5 (`fw/STM32F769_iap.ld` reserves it; the app lives in sectors 0-4,
  256 KB), verifies, resets and reappears on COM17 about ten seconds later. Keep the BOOT0 jumper **off** during an update or the reset lands in the
  ROM bootloader. If an update ever bricks the app, the J1 bootloader route still works. Three lessons cost a lot of jumper cycles: writing the flash
  unlock keys when the flash is already unlocked (as the ROM bootloader's GO leaves it) bus-faults, so check the LOCK bit first; every helper the
  programmer calls must be inlined; and each word written to flash needs a `__DSB()` or the next word is issued while the previous is still
  programming (only the first two words landed). The programmer's own code in sector 5 only changes with a J1 flash.
- **Video and second monitor**: `deck.py stream screen` mirrors the PC screen, `deck.py stream clip.mp4` plays any video the PC can decode,
  `deck.py convert clip.mp4 clip.avi` makes an 800x480 MJPEG AVI that plays from the card with `deck.py play /videos/clip.avi` (hold MAIN to stop).
  Pipeline: baseline JPEG frames, decoded by the F769's hardware codec fed by DMA into two row buffers in internal RAM, a hand-written 4:2:0 to RGB
  converter (the F769's DMA2D has no YCbCr input), 16-line strips copied into the back framebuffer by DMA2D, page flip at vertical blank. Gauge cost
  about 42 ms per 800x480 frame (24 fps ceiling); USB delivers about 485 KB/s, so frame size decides: video content (20-25 KB frames) streams at
  24 fps, a text-heavy desktop (45 KB frames) at 10 fps; `--q` trades quality for bytes. The `S` stats line reports LTDC FIFO underruns (non-zero
  shows as horizontal shake) and `p` prints a per-frame time breakdown.
- **Caches** are on (I-cache, D-cache with the SDRAM window write-through). Static RAM use must stay below the 128 KB DTCM: a build with 164 KB crashed
  at boot for reasons not yet understood, so the serial and USB rings are 16 KB each.
- **Chip quirk (appeared late on 2026-09-18)**: this particular MCU hangs on a set/way clean-and-invalidate of the data cache issued while that cache is
  disabled (which is what CMSIS `SCB_DisableDCache` does internally). The firmware never flushes before enabling the cache, and the updater flushes while
  the cache is on and then simply clears the enable bit. If a build ever boots silently (no banner on J1, no green LED, no USB) while the ROM bootloader
  still answers, suspect this first: the boot prints progress letters A to H on J1, and `bl_session.py` shows six seconds of boot output after its jump.
- The green LED on PD5 is active-low; it lights at boot as the "firmware running" indicator.
- **Standalone verified 2026-09-18 late**: with nothing on J1 (Nano bridge removed), the gauge boots on its own, enumerates on USB-C within a few
  seconds, and takes self-updates. The bridge is only needed for the J1 recovery route.
- Front-button wiggle for the touch hunt: `Wc<idx>[secs]` toggles one output candidate 1 s high / 1 s low (PA4 and PC6 refused).

## Gauge link: a Nano ESP32 built in on J1 (WiFi, programmer, recovery)

`link/gauge_link` runs on an Arduino Nano ESP32 wired permanently to J1. It gives the display WiFi, and it is a programmer that
can always put firmware back, even when the display's own firmware (or its USB) is broken.

**Wiring** (GPIO numbers in brackets; the sketch is built with GPIO numbering)

| Nano | Display | Why |
|---|---|---|
| GND | J1-2 | common ground |
| D5 (GPIO8) | J1-4, display TX | UART in |
| D4 (GPIO7) | J1-5, display RX | UART out |
| D2 (GPIO5) | J1-3, BOOT0 (1 k in series) | puts the STM32 in its ROM bootloader |
| D3 (GPIO6) | SW1's NRST pad (the one that is not ground) | resets the STM32 (only ever pulled low) |
| VIN | display 5 V through a Schottky diode (1N5817/SS14, band towards the Nano) | power |

J1-1 (the display's 3.3 V) stays unconnected - its regulator is not meant for WiFi transmit peaks. D0/D1 are avoided because the
ESP32 prints its boot log on D1. The Nano's datasheet asks for 6-21 V on VIN; its MP2322 converter runs from the ~4.7 V this
gives (Arduino quotes >90 % efficiency at 4.5 V), but measure the display's 5 V against J1-2 first and use a pad that reads 4.8 V or
more. The diode keeps a PC on the Nano's USB-C from feeding the display, and the display from feeding the PC.

**WiFi follows the display's USB port.** Firmware 1.1 reports on J1 every 3 s whether a program on its USB host has the serial port
open (DTR raised: the Gauge Link app, deckd, deck.py). While one does, the link turns WiFi off (or power save:
`gauge_link.py wifi sleep`). A charger, a power bank, or a PC with nothing open leaves WiFi on. If the display stops reporting for
12 s (older firmware, or it is stuck) the link keeps WiFi on, so it can still be reached to fix it. The app lowers DTR when it lets
go of the display.

**Over WiFi** (`gauge-link.local`, the deck's networks and token from the shared `arduino_secrets.h`):

```
python tools/gauge_link.py status
python tools/gauge_link.py flash fw/.pio/build/diagauge/firmware.bin     # self-update; bootloader if it cannot
python tools/gauge_link.py recover                                       # write the kept known-good image back
python tools/deck.py --port link:gauge-link.local info                   # any deck.py command over WiFi
```

`DECK_TOKEN` must be set in the environment. Every firmware the display is confirmed running after an update through the link is
kept on the Nano (with the one before it); if an update leaves the display silent for a minute, the kept one is written back
through the ROM bootloader automatically.

**Over the Nano's USB-C** it is the J1 serial bridge the loose Nano used to be, so `deck.py`, `term.py` and `bl_session.py` work
as before - and opening it with even parity (what `bl_session.py` does) now raises BOOT0 and resets the display into its
bootloader by itself: no jumper, no power-cycling.

**Build / update the link:** `bash tools/build_link.sh COMx` the first time (USB), then
`python tools/gauge_link.py link-update link/gauge_link/build/gauge_link.ino.bin` over WiFi. The RGB LED: green = WiFi up,
blue = WiFi off because a USB program has the display, red = flashing or a bootloader session.

## Dashboard themes and tiles (firmware 1.4/1.5, 2026-09-24/25)
The dashboard is a grid of tiles, 2x2 or 3x2, drawn in one of eight colour themes. Every page follows the theme. The DeckD phone
app (2.1+) has a **Dashboard designer** screen that drives all of this over USB or deckhub; below is the command surface it uses.

- **Themes:** deck (default: phosphor green on black), slate (the original look), amber, neon, forest, ocean, paper (light),
  custom. On the dashboard the **C button steps through them**; hold MAIN to save. From a host: `ESC _ ot<name|n> ESC \` or
  `deck.py theme neon`.
- **State in one line:** `og` (`deck.py dash`) reports theme, layout, tiles, the live and custom palettes, the option lists and the
  note, so a designer can load what the display is showing.
- **Host dial reset:** `ov<n> clear` (`deck.py value 1 clear`) puts a dial back to "waiting for host".
- **Layout:** `ol4` (2x2, 388 px tiles) or `ol6` (3x2, 256 px tiles); `deck.py layout 6`.
- **Tiles:** `os<slot 1-6> <tile>`; `deck.py tile 4 host1`. Types: `system storage links inputs clock temp volts host1 host2 host3
  host4 note uptime`. `temp`, `volts` and `host1-4` are 270-degree dials; `note` shows host text; `clock` and `uptime` are large.
- **Host dials:** `ov<1-4> <value> [max] [label words][|unit]`, e.g. `deck.py value 1 12.3 80 "GPS fix 9 sats|mph"` (1.6: the label
  may contain spaces; a `|` splits off the unit). Values live in RAM only. deckhub's gauge-display `tiles` mode feeds host1 with the
  UNO Q's GPS and the note tile with the deck's connection info (see AI-Cyberdeck/pi/gauge-display).
- **Note tile:** `on<text>` with `|` for a new line; `deck.py note "line one|line two"`.
- **Custom palette:** `oc<slot> <rrggbb>` sets one of `bg panel head line text dim accent warn bad info white` and switches to the
  custom theme; `oc` alone lists the current values. `deck.py color accent 00ffaa`.
- `x` (or hold MAIN on the dashboard) saves theme, layout, tiles and the custom palette to QSPI. Settings are now version 2: a
  gauge coming from 1.3 starts on defaults once and needs one save.
- Checking a layout without looking at the panel: `deck.py shot /a.bmp`, wait ~8 s, `deck.py get /a.bmp a.bmp`. In Git Bash set
  `MSYS_NO_PATHCONV=1` so card paths are not rewritten into Windows paths.

## Incident log
- 2026-09-18: a broken jumper wire on the return path made a flash abort after the erase opcode was sent; the bootloader then consumed later traffic as parameters and ended up with readout protection level 1 (all reads/erases NACKed while GET still worked). Fixed with the bootloader's readout-unprotect (0x92): mass erase, RDP back to 0xAA, reflash. Lesson: replace suspect jumper wires, keep one held-open session per flash, and loopback-test the bridge (open with 7 data bits = internal loopback, 5 data bits = status report) before blaming firmware.

## Board facts worth remembering
- HSE 25 MHz, core at 200 MHz. Panel: LTDC RGB888, pixel clock 24 MHz, all sync polarities active-low, timings in `board.h`.
- All LTDC pins are AF14 except **PI11 (G6) which is AF9** — with AF14 there, green wraps every 64 levels and grey turns pink.
- Verified 2026-09-18 with 1-px checkerboard, 1-px line pairs, 256-step ramps and a full-frame photo: every pixel addressable, 24-bit colour clean.
- Panel only lights when PA8 PA15 PC6 PC7 PC12 PC13 PD2 PD3 PD12 PD13 PE4 are driven high (done at boot). PA4 is a power-rail enable:
  pulsing it resets the board. Backlight (TIM14_CH1, PA7) above ~70 % browns the board out on USB power.
- Green LED PD5. Buttons PC0–PC3 (EXTI). I2C1 PB8/PB9 probably touch. SD on SDMMC2, QSPI flash on bank 1, CAN1 PA11/PA12, USB HS PB14/PB15.
