"""Host-side companion for the DiaGauge FX cyberdeck firmware (m9 full suite).
Talks to the gauge over the Nano bridge on J1 or over its native USB CDC port; every action is an
ESC _ <cmd> ESC \\ command, so it also works from any terminal program.

  python deck.py help                         list the firmware's commands
  python deck.py clock                        set the gauge RTC from this PC's clock
  python deck.py page dash|term|images|clock|can|canvas|about
  python deck.py ls [/dir]                    list the microSD
  python deck.py cat /file.txt                print a text file
  python deck.py mkdir /images                create a folder on the card
  python deck.py get /screenshot.bmp out.bmp  download a file (binary)
  python deck.py put photo.jpg /images/a.bmp  convert (Pillow) to 24-bit BMP and upload   [--fast = 921600]
  python deck.py put any.bin /data/any.bin    upload a file as-is                          [--fast]
  python deck.py view /images/a.bmp           show a BMP from the card
  python deck.py shot [/name.bmp]             screenshot to the card
  python deck.py draw "Dc 000000" "Dt 20 40 3 80ff80 hello"   raw canvas commands
  python deck.py can 500 | can off | can stats | can send 123 de ad be ef
  python deck.py usb msc|cdc                  switch the gauge's USB-C between drive and serial
  python deck.py vitals | stats | save | explore | backlight 4
  python deck.py dash                         print the dashboard state (theme, layout, tiles, palettes) in one line
  python deck.py theme [deck|slate|amber|neon|forest|ocean|paper|custom]   dashboard theme (no name = list)
  python deck.py value 1 clear                put a host dial back to "waiting for host"
  python deck.py layout 4|6                   dashboard grid: 2x2 or 3x2 tiles
  python deck.py tile 3 temp                  put a tile in slot 1-6 (no args = list tiles); system storage links inputs
                                              clock temp volts host1-4 note uptime
  python deck.py value 1 72.5 100 "boost pressure|psi"   drive a host1..host4 dial: value [max] [label words][|unit]
  python deck.py note "line one|line two"     text for the note tile
  python deck.py color accent 00ffaa          set one custom-palette colour (bg panel head line text dim accent warn bad info white)
  (then deck.py save keeps theme, layout and tiles across power cycles)
  python deck.py raw "<cmd>"                  any other command, e.g. raw "N/pics"
  python deck.py flash fw/.pio/build/diagauge/firmware.bin   self-update over USB/serial, no jumper needed
  python deck.py stream screen [--fps=15 --q=60]              second monitor: mirror this PC's screen (letterboxed to 800x480)
  python deck.py stream clip.mp4 [--fps=N --q=70 --loop]      play any video file from the PC through the gauge
  python deck.py convert clip.mp4 clip.avi [--q=70]           make an 800x480 MJPEG AVI for the card (then put it in /videos)
  python deck.py play /videos/clip.avi | stop                 playback from the card
Options: --port COMx  --baud 115200  --fast (switch the link to 921600 for transfers)
         --port link:gauge-link.local   over WiFi through the gauge link inside the display (needs DECK_TOKEN in the environment)
"""
import sys, os, time, struct, datetime, serial
from serial.tools import list_ports

ESC = "\x1b"
args, opts = [], {}
_argv = sys.argv[1:]
while _argv:
    a = _argv.pop(0)
    if a.startswith("--"):
        k, _, v = a[2:].partition("=")
        if not v and k in ("port", "baud") and _argv: v = _argv.pop(0)   # --port COM14 or --port=COM14
        opts[k] = v or True
    else: args.append(a)

def find_port():
    if "port" in opts: return opts["port"]
    ports = list(list_ports.comports())
    p = next((p.device for p in ports if p.vid == 0x0483 and p.pid == 0x5740), None)   # gauge native USB CDC
    if p: return p
    p = next((p.device for p in ports if p.vid == 0x2341), None)                        # Nano bridge on J1
    if p: return p
    sys.exit("no gauge USB port or Nano bridge found (use --port COMx)")

def open_port(baud):
    port = find_port()
    if port.startswith("link:"):                                  # the gauge link's console bridge over WiFi: --port link:gauge-link.local
        s = serial.serial_for_url("socket://%s:47820" % (port[5:] or "gauge-link.local"), timeout=3)
        s.write(("HELLO,%s\n" % os.environ.get("DECK_TOKEN", "")).encode())
        hello = s.readline().decode("latin-1").strip()
        if not hello.startswith("OK"): sys.exit("gauge link refused: " + (hello or "no answer"))
        s.timeout = 0.1; s.is_usb = True                          # TCP flow control paces it, and the link follows B commands itself
        return s
    s = serial.Serial(); s.port = port; s.baudrate = baud; s.timeout = 0.1
    s.dtr = True; s.rts = False; s.open(); time.sleep(0.2); s.reset_input_buffer()
    s.is_usb = any(p.device == s.port and p.vid == 0x0483 for p in list_ports.comports())   # gauge's own USB: no UART pacing needed
    return s

def apc(s, cmd):
    s.write((ESC + "_" + cmd + ESC + "\\").encode("latin-1"))

def drain(s, wait=0.6, quiet=False):
    t0 = time.time(); out = b""
    while time.time() - t0 < wait:
        r = s.read(4096)
        if r: out += r; t0 = time.time() - (wait - 0.25)
    txt = out.decode("latin-1")
    if not quiet and txt.strip(): print(txt.strip())
    return txt

def paced_write(s, data, baud, chunk=2048):
    if getattr(s, "is_usb", False): chunk = 8192; per = 0.0      # USB CDC: the firmware NAKs when its buffer is full
    else: per = chunk * 10.0 / baud                               # UART bridge: never exceed the line rate
    t0 = time.time()
    for i in range(0, len(data), chunk):
        s.write(data[i:i + chunk])
        d = t0 + (i // chunk + 1) * per - time.time()
        if d > 0: time.sleep(d)
        if (i // chunk) % 16 == 0: print(f"\r  {i * 100 // max(1, len(data))}%", end="", flush=True)
    print(f"\r  100%  ({len(data)} bytes in {time.time() - t0:.1f} s)")

def with_fast(s, fn):
    base = s.baudrate
    if opts.get("fast") and base != 921600 and not getattr(s, "is_usb", False):
        apc(s, "B9"); drain(s, 0.3, quiet=True); s.baudrate = 921600; time.sleep(0.1); s.reset_input_buffer()
    try: fn()
    finally:
        if s.baudrate != base:
            apc(s, "B1"); drain(s, 0.3, quiet=True); s.baudrate = base; time.sleep(0.1)

def to_bmp(path):
    if path.lower().endswith(".bmp"): return open(path, "rb").read()
    from PIL import Image
    im = Image.open(path).convert("RGB")
    im.thumbnail((800, 480))
    w, h = im.size; stride = (w * 3 + 3) & ~3
    px = im.tobytes("raw", "BGR")
    rows = b"".join(px[y * w * 3:(y + 1) * w * 3] + b"\0" * (stride - w * 3) for y in range(h - 1, -1, -1))
    hdr = b"BM" + struct.pack("<IHHI", 54 + len(rows), 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(rows), 2835, 2835, 0, 0)
    return hdr + rows

def get_file(s, remote, local):
    apc(s, "F" + remote)
    line = b""
    t0 = time.time()
    while not line.endswith(b"\n") and time.time() - t0 < 5: line += s.read(1)
    if not line.startswith(b"file "): sys.exit("no reply: " + repr(line))
    n = int(line.split()[1]); data = b""
    if n == 0: sys.exit("file not found / SD not mounted")
    s.timeout = 2
    while len(data) < n:
        r = s.read(min(65536, n - len(data)))
        if not r: break
        data += r; print(f"\r  {len(data) * 100 // n}%", end="", flush=True)
    print()
    open(local, "wb").write(data); print(f"{len(data)} / {n} bytes -> {local}")

def read_ack(s, timeout=3.0):
    """wait for '.' (ok) or '!...\\n' (error) from the gauge after a J frame"""
    t0 = time.time(); msg = b""
    while time.time() - t0 < timeout:
        b = s.read(1)
        if not b: continue
        if b == b"." and not msg: return True, ""
        msg += b
        if msg.endswith(b"\n"): return False, msg.decode("latin-1").strip("!\r\n")
    return False, "no ack"

def fit_frame(bgr, w=800, h=480):
    import cv2, numpy as np
    fh, fw = bgr.shape[:2]
    scale = min(w / fw, h / fh)
    nw, nh = max(16, int(fw * scale) & ~15), max(16, int(fh * scale) & ~15)   # multiples of 16 keep the hardware decoder happy
    resized = cv2.resize(bgr, (nw, nh), interpolation=cv2.INTER_AREA)
    canvas = np.zeros((h, w, 3), dtype=np.uint8)
    y0, x0 = (h - nh) // 2, (w - nw) // 2
    canvas[y0:y0 + nh, x0:x0 + nw] = resized
    return canvas

def cmd_stream(s, source):
    import cv2, numpy as np
    fps = float(opts.get("fps", 0) or 0); q = int(opts.get("q", 70)); loop = bool(opts.get("loop"))
    if source == "screen":
        from PIL import ImageGrab
        grab = lambda: cv2.cvtColor(np.array(ImageGrab.grab()), cv2.COLOR_RGB2BGR)
        fps = fps or 15
    else:
        cap = cv2.VideoCapture(source)
        if not cap.isOpened(): sys.exit("cannot open " + source)
        src_fps = cap.get(cv2.CAP_PROP_FPS) or 25
        fps = fps or min(src_fps, 30)
        def grab():
            ok, f = cap.read()
            if not ok and loop: cap.set(cv2.CAP_PROP_POS_FRAMES, 0); ok, f = cap.read()
            return f if ok else None
    period = 1.0 / fps; n = 0; t_start = time.time(); nbytes = 0
    print(f"streaming {source} at up to {fps:.0f} fps, JPEG quality {q}. Ctrl-C stops.")
    # producer thread grabs + encodes; the main thread keeps one frame in flight so the gauge decodes while the next arrives
    import threading, queue
    frames_q = queue.Queue(maxsize=2); stop = threading.Event()
    def producer():
        while not stop.is_set():
            t0 = time.time()
            frame = grab()
            if frame is None: frames_q.put(None); return
            ok, jpg = cv2.imencode(".jpg", fit_frame(frame), [cv2.IMWRITE_JPEG_QUALITY, q])
            frames_q.put(jpg.tobytes())
            d = period - (time.time() - t0)
            if d > 0: time.sleep(d)
    threading.Thread(target=producer, daemon=True).start()
    inflight = 0
    try:
        while True:
            data = frames_q.get()
            if data is None: break
            apc(s, "J%d" % len(data)); s.write(data); inflight += 1
            if inflight >= 2:
                good, err = read_ack(s); inflight -= 1
                if not good: print("\ngauge:", err)
            n += 1; nbytes += len(data)
            if n % 10 == 0:
                el = time.time() - t_start
                print(f"\r  {n} frames, {n / el:.1f} fps, {nbytes / el / 1024:.0f} KB/s, last {len(data) // 1024} KB", end="", flush=True)
    except KeyboardInterrupt: pass
    stop.set()
    while inflight > 0: read_ack(s); inflight -= 1
    print(); apc(s, "j"); drain(s, 0.5)

def cmd_convert(src, dst):
    import cv2
    q = int(opts.get("q", 70))
    cap = cv2.VideoCapture(src)
    if not cap.isOpened(): sys.exit("cannot open " + src)
    fps = cap.get(cv2.CAP_PROP_FPS) or 25
    out = cv2.VideoWriter(dst, cv2.VideoWriter_fourcc(*"MJPG"), fps, (800, 480))
    try: out.set(cv2.VIDEOWRITER_PROP_QUALITY, q)
    except Exception: pass
    n = 0
    while True:
        ok, f = cap.read()
        if not ok: break
        out.write(fit_frame(f)); n += 1
        if n % 50 == 0: print(f"\r  {n} frames", end="", flush=True)
    out.release()
    print(f"\r{n} frames -> {dst} ({os.path.getsize(dst) // 1024} KB, {fps:.1f} fps). Copy it to /videos on the card (deck.py put or drive mode).")

def cmd_flash(s, path):
    import zlib
    data = open(path, "rb").read()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    s.write_timeout = 20
    apc(s, "w%d %08X" % (len(data), crc)); reply = drain(s, 0.5, quiet=True).strip(); print(reply, flush=True)
    if "send" not in reply: sys.exit("gauge did not accept the update request")
    try: paced_write(s, data, s.baudrate)
    except serial.SerialTimeoutException: sys.exit("the gauge stopped taking data mid-transfer")
    t0 = time.time(); out = ""
    try:
        while time.time() - t0 < 10 and "programming" not in out and "REJECTED" not in out and "timed out" not in out:
            out += s.read(500).decode("latin-1")
    except Exception as e: out += " [link dropped: %s]" % e
    print(out.strip(), flush=True)
    if "programming" not in out: sys.exit("update not applied")
    try: s.close()
    except Exception: pass
    print("waiting for the gauge to come back...", flush=True)
    time.sleep(5)
    for _ in range(30):
        try:
            s2 = open_port(115200); apc(s2, "S"); r = drain(s2, 1.0, quiet=True).strip()
            if r: print(r, flush=True); return
            s2.close()
        except Exception: pass
        time.sleep(1)
    print("no reply after the update; power-cycle the gauge (it may have come back on a different port)")

def main():
    if not args or args[0] == "help":
        s = open_port(int(opts.get("baud", 115200))); apc(s, "?"); drain(s, 1.0); print(__doc__); return
    cmd = args[0]; baud = int(opts.get("baud", 115200)); s = open_port(baud)
    pages = {"dash": 0, "term": 1, "images": 2, "clock": 3, "can": 4, "canvas": 5, "about": 6}
    if cmd == "clock":
        now = datetime.datetime.now() + datetime.timedelta(seconds=1)
        apc(s, "k" + now.strftime("%Y%m%d%H%M%S")); drain(s)
    elif cmd == "page": apc(s, "G%d" % pages[args[1]]); drain(s)
    elif cmd == "ls": apc(s, "L" + (args[1] if len(args) > 1 else "/")); drain(s, 1.5)
    elif cmd == "cat": apc(s, "R" + args[1]); drain(s, 2.0)
    elif cmd == "get": with_fast(s, lambda: get_file(s, args[1], args[2]))
    elif cmd == "put":
        data = to_bmp(args[1]) if args[2].lower().endswith(".bmp") else open(args[1], "rb").read()
        def go():
            apc(s, "U%s %d" % (args[2], len(data))); reply = drain(s, 0.5, quiet=True).strip(); print(reply)
            if "send" not in reply: sys.exit("upload refused; not sending data (folder missing? try: deck.py mkdir /images)")
            paced_write(s, data, s.baudrate); drain(s, 3.0)
        with_fast(s, go)
    elif cmd == "mkdir": apc(s, "E" + args[1]); drain(s)
    elif cmd == "view": apc(s, "V" + args[1]); drain(s, 2.0)
    elif cmd == "shot": apc(s, "Y" + (args[1] if len(args) > 1 else "/screenshot.bmp")); drain(s, 3.0)
    elif cmd == "draw":
        for d in args[1:]: apc(s, "D" + d.lstrip("D")); time.sleep(0.02)
        drain(s, 0.3)
    elif cmd == "can":
        sub = args[1] if len(args) > 1 else "stats"
        if sub == "off": apc(s, "C0")
        elif sub == "stats": apc(s, "Cs")
        elif sub == "send": apc(s, "Cx " + " ".join(args[2:]))
        elif sub == "normal": apc(s, "Cn" + (args[2] if len(args) > 2 else "500"))
        else: apc(s, "C" + sub)
        drain(s, 1.0)
    elif cmd == "usb": apc(s, "M" if args[1] == "msc" else "Mc"); drain(s, 0.5)
    elif cmd == "vitals": apc(s, "m"); drain(s)
    elif cmd == "stats": apc(s, "S"); drain(s)
    elif cmd == "save": apc(s, "x"); drain(s)
    elif cmd == "explore": apc(s, "e"); drain(s, 12.0)
    elif cmd == "backlight": apc(s, "b" + args[1]); drain(s)
    elif cmd == "dash": apc(s, "og"); drain(s)
    elif cmd == "theme": apc(s, "ot" + (args[1] if len(args) > 1 else "")); drain(s)
    elif cmd == "layout": apc(s, "ol" + args[1]); drain(s)
    elif cmd == "tile": apc(s, "os%s %s" % (args[1], args[2]) if len(args) > 2 else "os"); drain(s)
    elif cmd == "value": apc(s, "ov" + " ".join(args[1:])); drain(s)
    elif cmd == "note": apc(s, "on" + " ".join(args[1:])); drain(s)
    elif cmd == "color": apc(s, "oc%s %s" % (args[1], args[2]) if len(args) > 2 else "oc"); drain(s)
    elif cmd == "raw": apc(s, args[1]); drain(s, 1.0)
    elif cmd == "flash": cmd_flash(s, args[1])
    elif cmd == "stream": cmd_stream(s, args[1])
    elif cmd == "play": apc(s, "P" + args[1]); drain(s, 2.0)
    elif cmd == "stop": apc(s, "p"); drain(s)
    elif cmd == "convert": s.close(); cmd_convert(args[1], args[2])
    else: sys.exit("unknown command; see help")

if __name__ == "__main__": main()
