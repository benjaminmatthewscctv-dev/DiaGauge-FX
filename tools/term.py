"""Send text / escape sequences / images to the DiaGauge FX terminal over the Nano bridge.
Usage:
  python term.py "hello\\r\\n"                 # escapes \\r \\n \\t \\e (ESC) are expanded
  python term.py --apc b4                      # maintenance command wrapped as ESC _ b4 ESC \\
  python term.py --demo                        # colour / scroll / cursor demo
  python term.py --pattern 1                   # built-in test pattern 1 checker, 2 lines, 3 ramps, 4 gradient, 5 bars
  python term.py --image photo.jpg [--fast]    # push a photo (resized to 800x480) into the framebuffer; --fast uses 921600
  python term.py --baud 921600 ...             # open the port at this baud (firmware must already be there)
  python term.py --setbaud 9|4|2|1             # ask the firmware to switch to 921600 / 460800 / 230400 / 115200
"""
import sys, time, serial
from serial.tools import list_ports

ESC = "\x1b"
BAUDS = {"9": 921600, "4": 460800, "2": 230400, "1": 115200}

def port():
    p = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
    if not p: sys.exit("Nano bridge not found")
    return p

def open_port(baud=115200):
    s = serial.Serial(); s.port = port(); s.baudrate = baud; s.parity = serial.PARITY_NONE
    s.stopbits = serial.STOPBITS_ONE; s.timeout = 0.05; s.dtr = True; s.rts = False; s.open()
    time.sleep(0.25); s.reset_input_buffer(); return s

def send(s, text, chunk=32, gap=0.004):
    data = text.encode("latin-1") if isinstance(text, str) else text
    for i in range(0, len(data), chunk):
        s.write(data[i:i+chunk]); time.sleep(gap)

def send_paced(s, data, baud, chunk=2048):
    # keep the bridge's buffers from overflowing: never exceed the UART's own throughput
    per_chunk = chunk * 10.0 / baud
    t0 = time.time()
    for i in range(0, len(data), chunk):
        s.write(data[i:i+chunk])
        target = t0 + (i // chunk + 1) * per_chunk
        d = target - time.time()
        if d > 0: time.sleep(d)

def expand(t):
    return t.replace("\\e", ESC).replace("\\r", "\r").replace("\\n", "\n").replace("\\t", "\t")

def apc(s, cmd): send(s, ESC + "_" + cmd + ESC + "\\")

def reply(s, wait=0.5):
    time.sleep(wait); r = s.read(4000)
    if r: print(''.join(chr(b) if 32 <= b < 127 or b in (10, 13) else '.' for b in r).strip())

def demo(s):
    send(s, ESC + "c")
    send(s, ESC + "[1;92m DiaGauge FX " + ESC + "[0m" + ESC + "[90m// cyberdeck terminal demo" + ESC + "[0m\r\n\r\n")
    names = ["black","red","green","yellow","blue","magenta","cyan","white"]
    for i, n in enumerate(names):
        send(s, ESC + f"[{30+i}m{n:8s}" + ESC + f"[{90+i}m{'bright':7s}" + ESC + f"[0;{40+i}m  " + ESC + "[0m  ")
        if i % 2 == 1: send(s, "\r\n")
    send(s, "\r\n" + ESC + "[36m> " + ESC + "[0mscrolling 30 lines...\r\n")
    for i in range(30):
        send(s, f"{i:3d}  " + ESC + f"[{31 + i % 7}m" + "#" * (10 + (i * 7) % 40) + ESC + "[0m\r\n"); time.sleep(0.05)
    send(s, ESC + "[s" + ESC + "[1;50H" + ESC + "[1;93m[status: ok]" + ESC + "[0m" + ESC + "[u")
    send(s, ESC + "[36m> " + ESC + "[0m")

def image_bytes(path):
    from PIL import Image, ImageOps
    im = Image.open(path); im = ImageOps.exif_transpose(im)
    im = ImageOps.fit(im.convert("RGB"), (800, 480), Image.LANCZOS)
    r, g, b = im.split()
    return Image.merge("RGB", (b, g, r)).tobytes()   # framebuffer byte order is B,G,R

if __name__ == "__main__":
    args = sys.argv[1:]
    baud = 115200
    if "--baud" in args: i = args.index("--baud"); baud = int(args[i+1]); del args[i:i+2]
    fast = "--fast" in args
    if fast: args.remove("--fast")
    s = open_port(baud)
    if not args: sys.exit(__doc__)
    if args[0] == "--demo": demo(s); reply(s)
    elif args[0] == "--apc": apc(s, args[1]); reply(s)
    elif args[0] == "--pattern": apc(s, "T" + args[1]); reply(s)
    elif args[0] == "--setbaud":
        apc(s, "B" + args[1]); reply(s, 0.3); s.close(); time.sleep(0.3)
        s = open_port(BAUDS[args[1]]); apc(s, "S"); reply(s); print("now at", BAUDS[args[1]])
    elif args[0] == "--image":
        data = image_bytes(args[1]); print("image", len(data), "bytes")
        if fast and baud != 921600:
            apc(s, "B9"); reply(s, 0.3); s.close(); time.sleep(0.3); s = open_port(921600); baud = 921600
        apc(s, "I"); reply(s, 0.3)
        t0 = time.time(); send_paced(s, data, baud); dt = time.time() - t0
        print(f"sent in {dt:.1f} s ({len(data)/dt/1024:.0f} KB/s)"); reply(s, 1.5)
        if fast:
            apc(s, "B1"); reply(s, 0.3); s.close(); time.sleep(0.3); s = open_port(115200); apc(s, "S"); reply(s); print("back at 115200")
    else: send(s, expand(" ".join(args))); reply(s)
    s.close()
