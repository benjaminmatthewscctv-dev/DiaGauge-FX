# Gauge Link - drive the DiaGauge display from a phone or tablet

An Android app that plugs straight into the salvaged display. No deck, no network, no PC: the phone becomes the display's USB host,
powers it over the cable, and talks to it with the same commands `tools/deck.py` and deckd use.

## Connecting

1. Connect the display's **USB-C** port to the phone with a **USB-C OTG cable** (C-to-C works on most current phones).
2. Android offers to open Gauge Link. Accept - opening it that way grants USB permission in the same step.
3. The dot turns green and the display's vitals appear.

The display can only have one host at a time, so unplug it from the UNO Q / Pi first.

## What it does

| | |
|---|---|
| **Mirror this screen** | Your phone's screen on the display, up to 8 fps. "Turn sideways" rotates a portrait phone so it fills more of the landscape panel. |
| **Choose a photo** | Any photo, fitted to 800x480 (EXIF rotation respected). |
| **Show text** | A text card, auto-sized to fill the screen. |
| **Display controls** | The display's own pages (Dash, Terminal, Images, Clock, CAN, Canvas, About), backlight, set its clock from the phone, save settings. |
| **Terminal** | Any firmware command; `?` lists them all. Replies are shown underneath. |

## Built in from what we learned on the hardware

- **8 fps is a hard limit.** Past it the display's JPEG decoder stops acknowledging frames and it wedges until power-cycled - it has no
  reset line. The app never sends a frame before the previous one is acknowledged and caps the rate at 8. If it wedges anyway, the app
  stops hammering it and tells you to power-cycle it.
- **Brightness on phone power.** The panel drops itself off USB near full brightness; a phone supplies less than a powered hub. The app
  sets a safe backlight (3 of 7) when it connects, and warns above 4. Turn that off under Display controls if you are on a powered hub.
- **The display only talks after DTR.** It stays silent until the host raises the serial control lines, so the app does that first.

## Building

Android Studio, or from the command line with its bundled Java:

```
cd android
set JAVA_HOME=C:\Program Files\Android\Android Studio\jbr
gradlew assembleDebug
```

The APK is `app/build/outputs/apk/debug/app-debug.apk`. Install it with `adb install -r app-debug.apk`, or copy it to the phone and
open it (Android asks once to allow installs from that source).

Requires Android 8.0 or newer and a phone that supports USB host (almost all do).

## Layout

- `GaugeLink.kt` - the USB serial link and the display's protocol (commands, frames, acknowledgements). No driver library: the display
  is plain CDC-ACM, so it is two bulk endpoints and two control requests.
- `Frames.kt` - fitting pictures to 800x480, JPEG encoding, text cards.
- `MirrorService.kt` - screen capture (MediaProjection) as the foreground service Android requires for it.
- `MainActivity.kt` - the screen.
