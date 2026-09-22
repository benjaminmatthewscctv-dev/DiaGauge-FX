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
| **Second screen** | The display becomes its own 800x480 screen running a web browser, so the phone stays free for other apps. The app shows the live picture; tap and drag on it to click and scroll, and type into the page from the phone. Quick links for a clock, YouTube, Google and the deck's dashboard. |
| **Mirror this screen** | Your phone's screen on the display, up to 8 fps. **Fill** (no black bars, edges cropped), **Fit** (everything visible) or **Stretch** - switchable while it runs. On Android 14+ pick "A single app" in the prompt to show just one app. |
| **Choose a photo** | Any photo, EXIF rotation respected, using the same Fill / Fit / Stretch choice. |
| **Show text** | A text card, auto-sized to fill the screen. |
| **Display controls** | The display's own pages, backlight, set its clock from the phone, save settings. |
| **Terminal** | Any firmware command; `?` lists them all. |
| **Updates** | Checks deckhub over Tailscale, downloads, verifies and installs new versions. |

### Why the second screen is a browser, not "any app"

Android does not let an ordinary app launch *other* apps onto a screen it created - an app could otherwise read another app's content
off its own surface. A browser covers most of what you would want on a second screen (video, dashboards, documents, the deck's web UI)
and it is ours to drive. The second screen renders at exactly 800x480, so it always fills the panel with nothing scaled.

## Updates (private, over Tailscale)

The Pi (deckhub) serves releases on your tailnet only - its update server is bound to the Tailscale address and refuses the plain LAN.
The app checks every six hours and from **App > Check for updates**; keep the Tailscale app connected on the phone.

Each download is checked against the SHA-256 in `version.json`, and Android refuses any APK not signed with the installed app's key.
The first update shows Android's install prompt (and asks once to allow Gauge Link to install updates); after the app has installed
itself once, Android 12+ lets later updates through without a prompt.

**Publishing a release** (from this PC): bump `versionCode`/`versionName` in `app/build.gradle.kts`, then

```
bash release.sh "what changed"
```

It builds the signed APK, writes `version.json` with its hash and copies both to `deckhub:~/www/gaugelink/`. The server itself is
`server/gaugelink-updates.service`.

**The signing key** is `C:\Users\Benjamin\.android\gaugelink-release.jks`, its password in `keystore.properties` (both outside git).
Back them up: every release must be signed with this key, and if it is lost the app has to be uninstalled before a new one installs.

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

For a first install, open `http://deckhub:8110/gaugelink/GaugeLink.apk` in the phone's browser with Tailscale connected (or copy the
APK across). After that the app updates itself.

Requires Android 8.0 or newer and a phone that supports USB host (almost all do).

## Layout

- `GaugeLink.kt` - the USB serial link and the display's protocol (commands, frames, acknowledgements). No driver library: the display
  is plain CDC-ACM, so it is two bulk endpoints and two control requests.
- `Frames.kt` - fitting pictures to 800x480, JPEG encoding, text cards.
- `FramePump.kt` - the shared frame loop: one frame in flight, 8 fps cap, back-off on a wedged display, live preview.
- `MirrorService.kt` - screen capture (MediaProjection) as the foreground service Android requires for it.
- `SecondScreenService.kt` - the private 800x480 virtual display, the browser on it, and replayed touches and typing.
- `Updater.kt` - update check, verified download and self-install.
- `MainActivity.kt` - the screen.
