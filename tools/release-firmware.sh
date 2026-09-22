#!/usr/bin/env bash
# Publishes display firmware to deckhub, where Gauge Link finds it ("Display firmware" card, or automatically when enabled).
#
#   bash tools/release-firmware.sh "what changed"
#
# 1. bump FW_VERSION and FW_VERSION_CODE in fw/src/version.h - the app only offers a build with a higher code than the display reports
# 2. run this: it builds the firmware, checks it the way the display will, hashes it, writes version.json and copies both to deckhub
set -euo pipefail
cd "$(dirname "$0")/.."

NOTES="${1:-}"
HOST="${DECKHUB_SSH:-techup-dev0@192.168.1.238}"           # the Pi on the LAN; phones reach it over Tailscale

(cd fw && pio run -s)
BIN=fw/.pio/build/diagauge/firmware.bin
NAME=$(sed -n 's/^#define FW_VERSION  *"\(.*\)"/\1/p' fw/src/version.h)
CODE=$(sed -n 's/^#define FW_VERSION_CODE  *\([0-9]*\)/\1/p' fw/src/version.h)
[ -n "$NAME" ] && [ -n "$CODE" ] || { echo "could not read FW_VERSION / FW_VERSION_CODE from fw/src/version.h"; exit 1; }
FILE="DiaGauge-$NAME.bin"

mkdir -p release/firmware
cp "$BIN" "release/firmware/$FILE"
python - "release/firmware/$FILE" "$CODE" "$NAME" "$NOTES" > release/firmware/version.json <<'PY'
import hashlib, json, os, struct, sys, zlib
path, code, name, notes = sys.argv[1:5]
img = open(path, "rb").read()
# the same checks as iap_check on the display (and FirmwareImage.problem in the app): never publish what the display would refuse
sp, reset = struct.unpack_from("<II", img, 0)
MAX = 1024 * 1024
assert 1024 <= len(img) <= MAX, "image size %d outside 1 KB..1 MB" % len(img)
assert 0x20000000 <= sp <= 0x20080000, "stack pointer 0x%08X is not in RAM" % sp
assert 0x08000000 <= reset < 0x08000000 + MAX and reset & 1, "reset vector 0x%08X is not a thumb address in flash" % reset
print(json.dumps({"versionCode": int(code), "versionName": name, "bin": os.path.basename(path),
                  "sha256": hashlib.sha256(img).hexdigest(), "crc32": "%08X" % (zlib.crc32(img) & 0xffffffff),
                  "size": len(img), "notes": notes}, indent=1))
PY

ssh -o BatchMode=yes "$HOST" 'mkdir -p ~/www/firmware'
scp -q -o BatchMode=yes "release/firmware/$FILE" release/firmware/version.json "$HOST":www/firmware/
echo "published display firmware $NAME (build $CODE) to deckhub"
cat release/firmware/version.json
