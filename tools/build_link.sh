#!/usr/bin/env bash
# Build (and with a port argument, upload over USB) the gauge link: the Nano ESP32 inside the display.
#   usage: tools/build_link.sh [COMx]
# WiFi networks and DECK_TOKEN come from the deck's shared secrets file (AI-Cyberdeck/giga/deck_input/arduino_secrets.h),
# so the link joins the same networks and accepts the same token as every other deck device. After the first USB upload,
# update it over WiFi:  python tools/gauge_link.py link-update link/gauge_link/build/gauge_link.ino.bin
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SECRETS_DIR="${DECK_SECRETS_DIR:-$ROOT/../AI-Cyberdeck/giga/deck_input}"
[ -f "$SECRETS_DIR/arduino_secrets.h" ] || { echo "no arduino_secrets.h in $SECRETS_DIR (set DECK_SECRETS_DIR)"; exit 1; }
SECRETS="$(cd "$SECRETS_DIR" && pwd -W 2>/dev/null || pwd)"
FQBN="esp32:esp32:nano_nora:PinNumbers=byGPIONumber"
arduino-cli compile --fqbn "$FQBN" --build-property "compiler.cpp.extra_flags=-I$SECRETS" \
  --output-dir "$ROOT/link/gauge_link/build" ${1:+-u -p $1} "$ROOT/link/gauge_link"
