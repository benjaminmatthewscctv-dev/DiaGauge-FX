#!/usr/bin/env python3
"""GDiag - a local web diagnostics console for the DiaGauge display.

Reaches the display three ways (set on the Connect panel):
  usb:COM17                      the display's own USB CDC, at the bench
  relay:100.127.19.14:47820      the phone's Tailscale IP + Termux socat, mobile
  wifi:gauge-link.local:47820    the Nano's WiFi console, at home

Serves a browser UI (index.html) and a small JSON API. No third-party packages except pyserial (USB only).

  python tools/gdiag/server.py            # then open http://localhost:8130
"""
import json, os, re, socket, sys, threading, time, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DTC_CSV = os.path.join(ROOT, "data", "obd", "dtc_english.csv")
DIAG_DB = os.path.join(ROOT, "data", "diag", "diag_db.json")
SECRETS = os.path.join(ROOT, "..", "AI-Cyberdeck", "giga", "deck_input", "arduino_secrets.h")
AI_CACHE = os.path.join(HERE, "ai_cache.json")
DECKROUTER = os.environ.get("DECKROUTER", "http://192.168.1.238:8100/v1/chat/completions")
ESC = b"\x1b"


def deck_token():
    try:
        m = re.search(r'#define\s+DECK_TOKEN\s+"([^"]+)"', open(SECRETS).read())
        return m.group(1) if m else ""
    except Exception:
        return ""


# ---------------------------------------------------------------- the display console (USB or TCP)
class Console:
    def __init__(self):
        self.lock = threading.Lock()
        self.kind = None        # "serial" | "socket"
        self.ser = None
        self.sock = None
        self.target = ""
        self.last_err = ""

    def close(self):
        with self.lock:
            try:
                if self.ser: self.ser.close()
            except Exception: pass
            try:
                if self.sock: self.sock.close()
            except Exception: pass
            self.ser = self.sock = self.kind = None

    @property
    def open(self):
        return self.kind is not None

    def connect(self, target):
        self.close()
        self.target = target
        try:
            if target.startswith("usb:"):
                import serial
                self.ser = serial.Serial(target[4:], 115200, timeout=1); time.sleep(0.2)
                self.ser.reset_input_buffer(); self.kind = "serial"
            else:
                host, _, port = target.split(":", 1)[1].rpartition(":")
                s = socket.create_connection((host, int(port)), timeout=8); s.settimeout(4)
                s.sendall(("HELLO,%s\n" % deck_token()).encode()); time.sleep(0.5)
                g = s.recv(100).decode("latin-1", "replace").strip()
                if not g.startswith("OK"):
                    s.close(); self.last_err = "bridge said: %s" % (g or "nothing"); return False
                self.sock = s; self.kind = "socket"
            self.last_err = ""
            return True
        except Exception as e:
            self.last_err = "%s: %s" % (type(e).__name__, e)
            return False

    def _apc(self, cmd):
        return ESC + b"_" + cmd.encode() + ESC + b"\\"

    def cmd(self, cmd, wait=2.5, quiet=0.4):
        """Send one APC command, collect the reply until quiet. Returns text (or '' / error)."""
        with self.lock:
            if not self.open:
                return ""
            try:
                if self.kind == "serial":
                    self.ser.reset_input_buffer()
                    self.ser.write(self._apc(cmd)); self.ser.flush()
                    out = b""; t0 = time.time(); last = t0
                    while time.time() - t0 < wait:
                        n = self.ser.read(4096)
                        if n: out += n; last = time.time()
                        elif out and time.time() - last > quiet: break
                    return out.decode("latin-1", "replace").strip()
                else:
                    s = self.sock
                    try:
                        s.setblocking(False)
                        while True: s.recv(8192)
                    except Exception: pass
                    s.setblocking(True); s.settimeout(0.3)
                    s.sendall(self._apc(cmd))
                    out = b""; t0 = time.time(); last = t0
                    while time.time() - t0 < wait:
                        try:
                            d = s.recv(8192)
                            if d: out += d; last = time.time()
                        except socket.timeout:
                            if out and time.time() - last > quiet: break
                        except Exception: break
                    return out.decode("latin-1", "replace").strip()
            except Exception as e:
                self.last_err = str(e); self.close(); return ""


# ---------------------------------------------------------------- the diagnostic knowledge base
class KB:
    def __init__(self):
        self.generic = {}       # code -> short description (from dtc_english.csv)
        self.curated = {}       # code -> rich record (diag_db.json)
        self.ai = {}
        self.load()

    def load(self):
        try:
            for line in open(DTC_CSV, encoding="utf-8", errors="replace"):
                parts = line.rstrip("\n").split(",", 1)
                if len(parts) == 2 and re.match(r"^[PBCU][0-9A-F]{4}$", parts[0].strip().upper()):
                    self.generic[parts[0].strip().upper()] = parts[1].strip().strip('"')
        except Exception as e:
            print("dtc csv:", e)
        try:
            self.curated = json.load(open(DIAG_DB, encoding="utf-8")).get("codes", {})
        except Exception as e:
            print("diag db:", e)
        try:
            self.ai = json.load(open(AI_CACHE)) if os.path.exists(AI_CACHE) else {}
        except Exception:
            self.ai = {}

    def search(self, q):
        q = q.strip().upper()
        out = []
        if re.match(r"^[PBCU][0-9A-F]{0,4}$", q):          # code prefix
            for c, d in self.generic.items():
                if c.startswith(q):
                    out.append({"code": c, "title": self.title(c), "curated": c in self.curated})
        else:                                               # text in description
            ql = q.lower()
            for c, d in self.generic.items():
                if ql in d.lower():
                    out.append({"code": c, "title": self.title(c), "curated": c in self.curated})
        out.sort(key=lambda r: (not r["curated"], r["code"]))
        return out[:80]

    def title(self, code):
        cur = self.curated.get(code)
        return (cur or {}).get("title") or self.generic.get(code) or "Unknown code"

    def detail(self, code, want_ai=True):
        code = code.strip().upper()
        rec = {"code": code, "title": self.title(code), "generic": self.generic.get(code, "")}
        cur = self.curated.get(code)
        if cur:
            rec.update({k: cur[k] for k in ("system", "severity", "drivability", "causes", "repair", "tests", "notes") if k in cur})
            rec["source"] = "curated"
        elif want_ai:
            g = self.ai_guide(code)
            if g: rec.update(g); rec["source"] = "ai"
            else: rec["source"] = "generic"
        else:
            rec["source"] = "generic"
        return rec

    def ai_guide(self, code):
        if code in self.ai:
            return self.ai[code]
        desc = self.generic.get(code, "")
        prompt = ("You are an automotive diagnostic assistant for a 2008 Chrysler Sebring 2.4L. "
                  "For OBD code %s (%s) give JSON only: {\"causes\":[...3-5...],\"repair\":[...3-6 steps...],"
                  "\"severity\":\"minor|moderate|severe\",\"drivability\":\"one sentence\"}. No prose outside JSON." % (code, desc))
        try:
            body = json.dumps({"model": "default", "messages": [{"role": "user", "content": prompt}],
                               "max_tokens": 500, "temperature": 0.2}).encode()
            req = urllib.request.Request(DECKROUTER, data=body, headers={"Content-Type": "application/json"})
            with urllib.request.urlopen(req, timeout=60) as r:
                txt = json.loads(r.read())["choices"][0]["message"]["content"]
            m = re.search(r"\{.*\}", txt, re.S)
            g = json.loads(m.group(0)) if m else None
            if g:
                self.ai[code] = g
                json.dump(self.ai, open(AI_CACHE, "w"))
            return g
        except Exception as e:
            print("ai:", e); return None


CON = Console()
KNOW = KB()


def parse_codes(reply):
    """Pull DTC codes out of a Cd / Cd7 / Cda reply."""
    return [c.upper() for c in re.findall(r"\b([PBCU][0-9A-F]{4})\b", reply or "")]


# ---------------------------------------------------------------- HTTP
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass

    def _send(self, obj, ctype="application/json"):
        data = obj if isinstance(obj, (bytes, bytearray)) else json.dumps(obj).encode()
        self.send_response(200); self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data))); self.end_headers()
        self.wfile.write(data)

    def _body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return json.loads(self.rfile.read(n) or b"{}")

    def do_GET(self):
        p = self.path.split("?")[0]
        q = dict(re.findall(r"([^=&?]+)=([^&]*)", self.path.split("?", 1)[1])) if "?" in self.path else {}
        if p == "/" or p == "/index.html":
            return self._send(open(os.path.join(HERE, "index.html"), "rb").read(), "text/html; charset=utf-8")
        if p == "/api/status":
            return self._send({"open": CON.open, "target": CON.target, "err": CON.last_err,
                               "codes_loaded": len(KNOW.generic), "curated": len(KNOW.curated)})
        if p == "/api/search":
            return self._send({"results": KNOW.search(urllib.parse.unquote(q.get("q", "")))})
        if p == "/api/code":
            return self._send(KNOW.detail(q.get("code", ""), want_ai=q.get("ai", "1") != "0"))
        if p == "/api/codes":
            if not CON.open: return self._send({"err": "not connected"})
            CON.cmd("Cn500", 1.2)
            out = {}
            for key, cmd in (("stored", "Cd"), ("pending", "Cd7"), ("permanent", "Cda")):
                codes = parse_codes(CON.cmd(cmd, 4.0))
                out[key] = [{"code": c, "title": KNOW.title(c), "curated": c in KNOW.curated} for c in codes]
            return self._send(out)
        if p == "/api/live":
            if not CON.open: return self._send({"err": "not connected"})
            CON.cmd("Cn500", 1.0); CON.cmd("Cl", 1.0); time.sleep(1.5)
            return self._send({"raw": CON.cmd("Cv", 2.0)})
        return self._send({"err": "unknown"})

    def do_POST(self):
        p = self.path.split("?")[0]
        b = self._body()
        if p == "/api/connect":
            ok = CON.connect(b.get("target", "").strip())
            return self._send({"open": ok, "target": CON.target, "err": CON.last_err})
        if p == "/api/disconnect":
            CON.close(); return self._send({"open": False})
        if p == "/api/cmd":
            return self._send({"reply": CON.cmd(b.get("cmd", ""), float(b.get("wait", 2.5)))})
        return self._send({"err": "unknown"})


import urllib.parse  # noqa: E402

if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8130
    print("GDiag on http://localhost:%d  (%d codes, %d curated)" % (port, len(KNOW.generic), len(KNOW.curated)))
    ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
