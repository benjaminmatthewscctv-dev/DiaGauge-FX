#!/usr/bin/env python3
"""gauge_link.py - talk to the gauge link (the Nano ESP32 inside the display) over WiFi.

  status                     what the link sees: WiFi, whether a USB host has the display, the display's version, kept images
  flash <firmware.bin>       update the display (its own self-update; the ROM bootloader if it cannot)
  flash-bootloader <bin>     write it through the ROM bootloader directly (the display does not need to be running)
  recover [--previous]       write the kept known-good image (or the one before it) back through the bootloader
  keep <firmware.bin>        store a file as the known-good image without flashing it
  reset                      reset the display
  wifi off|sleep             what the link's WiFi does while a program on the display's USB host has the port open
  link-update <link.bin>     update the link board itself

Options: --host <name or ip> (env GAUGE_LINK, default gauge-link.local)   --token <deck token> (env DECK_TOKEN)
Long jobs are followed until they finish. The console bridge (TCP 47820) is used by deck.py --port link:<host>.
"""
import json, os, sys, time, urllib.request, urllib.error

args = sys.argv[1:]
def opt(name, env, default=None):
    if "--" + name in args:
        i = args.index("--" + name); v = args[i + 1]; del args[i:i + 2]; return v
    return os.environ.get(env, default)
HOST = opt("host", "GAUGE_LINK", "gauge-link.local")
TOKEN = opt("token", "DECK_TOKEN", "")
PREVIOUS = "--previous" in args
args = [a for a in args if a != "--previous"]

def call(method, path, body=None, timeout=30):
    req = urllib.request.Request("http://%s%s" % (HOST, path), data=body, method=method,
                                 headers={"X-Deck-Token": TOKEN, "Content-Type": "application/octet-stream"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r: return r.status, json.load(r)
    except urllib.error.HTTPError as e:
        try: return e.code, json.load(e)
        except ValueError: return e.code, {"message": str(e)}

def status():
    return call("GET", "/status")[1]

def follow():
    """prints the job's progress until the link is idle again"""
    last = ""
    time.sleep(1.0)
    while True:
        try: s = status()
        except (OSError, ValueError): time.sleep(2); continue          # the link is busy with the UART, or WiFi blipped
        j = s.get("job", {}); line = j.get("state", "")
        if j.get("percent", -1) >= 0: line += "  %d%%" % j["percent"]
        if line != last: print(line, flush=True); last = line
        if not j.get("running"): return s
        time.sleep(1.5)

def need_token():
    if not TOKEN: sys.exit("set DECK_TOKEN (the deck token from arduino_secrets.h) or pass --token")

def main():
    if not args: print(__doc__); return
    cmd = args[0]
    if cmd == "status":
        s = status()
        print("link %s   WiFi %s %s (%s dBm)" % (s["link"], s["wifi"]["ssid"], s["wifi"]["ip"], s["wifi"]["rssi"]))
        print("USB host has the display's port: %s   (WiFi then: %s)" % ("yes" if s["usb_host_has_port"] else "no", s["wifi"]["when_usb_host"]))
        d = s["display"]; print("display: %s" % ("%s (build %s)" % (d["version"], d["code"]) if d["version"] else "version not known yet"))
        for k in ("known_good", "previous"):
            g = s.get(k); print("%-11s %s" % (k.replace("_", "-") + ":", "%s (build %s, %d bytes)" % (g["version"], g["code"], g["size"]) if g else "none"))
        print("job: %s" % s["job"]["state"])
        print("\n".join("  " + l for l in s.get("log", [])[-10:]))
    elif cmd in ("flash", "flash-bootloader", "keep", "link-update"):
        need_token()
        if len(args) < 2: sys.exit("which file?")
        data = open(args[1], "rb").read()
        path = {"flash": "/display/flash", "flash-bootloader": "/display/flash-bootloader", "keep": "/display/known-good", "link-update": "/link/update"}[cmd]
        print("sending %d bytes to %s ..." % (len(data), HOST), flush=True)
        code, r = call("POST", path, data, timeout=120)
        print(r.get("message", r))
        if code == 202: follow()
        elif code >= 300: sys.exit(1)
    elif cmd == "recover":
        need_token()
        code, r = call("POST", "/display/recover-previous" if PREVIOUS else "/display/recover"); print(r.get("message", r))
        if code == 202: follow()
    elif cmd == "reset":
        need_token(); code, r = call("POST", "/display/reset"); print(r.get("message", r))
        if code == 202: follow()
    elif cmd == "wifi":
        need_token()
        if len(args) < 2 or args[1] not in ("off", "sleep"): sys.exit("wifi off|sleep")
        print(call("POST", "/wifi?when_usb=" + args[1])[1].get("message"))
    else:
        print(__doc__); sys.exit(1)

if __name__ == "__main__": main()
