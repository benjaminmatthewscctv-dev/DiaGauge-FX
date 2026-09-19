"""One held-open ROM-bootloader session for the DiaGauge FX through the Nano bridge.
Opens the port ONCE at 115200 8E1 (never closes it between steps, so the bridge never rebuilds the UART
mid-session), waits for a power-cycle, then: sync, GET, GET_ID, GET_VERSION, read option bytes, read flash start,
write-unprotect if sectors are protected (then re-sync after the reset the bootloader performs), erase the sectors
an image spans, write, verify, GO.
Usage: python bl_session.py [firmware.bin] [--no-go] [--force-unprotect]
"""
import sys, time, serial
from serial.tools import list_ports

args = sys.argv[1:]
binfile = next((a for a in args if not a.startswith("--")), None)
NO_GO = "--no-go" in args; FORCE_UNPROT = "--force-unprotect" in args
ADDR = 0x08000000
SECTORS = [(0x08000000,0x8000),(0x08008000,0x8000),(0x08010000,0x8000),(0x08018000,0x8000),(0x08020000,0x20000)] + [(0x08040000+i*0x40000,0x40000) for i in range(7)]

port = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.parity = serial.PARITY_EVEN; s.stopbits = serial.STOPBITS_ONE
s.timeout = 0.5; s.dtr = True; s.rts = False; s.open(); time.sleep(1.0); s.reset_input_buffer()
def log(*a): print(*a, flush=True)
def rd(n, t=2.0): s.timeout = t; return s.read(n)
def cmd(c): s.reset_input_buffer(); s.write(bytes([c, c ^ 0xFF])); return rd(1)
def addr_frame(a): ab = a.to_bytes(4, "big"); s.write(ab + bytes([ab[0]^ab[1]^ab[2]^ab[3]])); return rd(1)

def sync(maxwait, hint):
    t0 = time.time()
    while time.time() - t0 < maxwait:
        s.reset_input_buffer(); s.write(bytes([0x7F])); r = rd(1, 0.5)
        if r and r[0] in (0x79, 0x1F): log(f"synced after {time.time()-t0:.1f}s ({r.hex()})"); return True
        if 3 < time.time() - t0 < 4: log(hint)
        time.sleep(0.4)
    return False

log("port held open at 8E1")
if not sync(300, "NO REPLY YET - power-cycle the gauge now (BOOT0 jumper on)"): sys.exit("no bootloader")

r = cmd(0x00); log("GET:", r.hex())
if r == b"\x79": n = rd(1)[0]; v = rd(1)[0]; cmds = rd(n); rd(1); log(f"  bootloader {v>>4}.{v&15}, commands {cmds.hex()}")
r = cmd(0x02); log("GET_ID:", r.hex())
if r == b"\x79": n = rd(1)[0]; pid = rd(n+1); rd(1); log("  chip id", pid.hex())
r = cmd(0x01); log("GET_VERSION:", r.hex())
if r == b"\x79": v = rd(1)[0]; o1 = rd(1)[0]; o2 = rd(1)[0]; rd(1); log(f"  version {v>>4}.{v&15}, option bytes {o1:02X} {o2:02X}")

def read_mem(a, n):
    if cmd(0x11) != b"\x79": return None
    if addr_frame(a) != b"\x79": return None
    s.write(bytes([n-1, (n-1) ^ 0xFF]));
    if rd(1) != b"\x79": return None
    return rd(n, 3.0)

ob = read_mem(0x1FFF0000, 32)
protected = []
if ob is None: log("option bytes: READ refused -> readout protection is probably active")
else:
    w0 = int.from_bytes(ob[0:4], "little"); wrp = int.from_bytes(ob[8:12], "little")
    protected = [i for i in range(12) if not (wrp >> i) & 1]
    log(f"option bytes: {ob.hex()}"); log(f"  RDP 0x{(w0>>8)&0xFF:02X} (AA = level 0)  user 0x{w0&0xFF:02X}  nWRP 0x{wrp:08X}  write-protected sectors: {protected}")
fl = read_mem(0x08000000, 16)
log("flash @08000000:", fl.hex() if fl else "READ refused", "(our firmware starts 00000820 b9640008 ...)")

if ob is None or "--readout-unprotect" in args:
    log("READOUT UNPROTECT (0x92): mass-erases flash, sets RDP level 0, then the chip resets")
    r = cmd(0x92); log("  ack1:", r.hex() or "none")
    if r != b"\x79": sys.exit("readout unprotect refused")
    r2 = rd(1, 60.0); log("  ack2 (after mass erase):", r2.hex() or "none")
    time.sleep(1.5)
    if not sync(180, "  NO REPLY - power-cycle the gauge now (jumper on)"): sys.exit("lost the bootloader after unprotect")
    ob = read_mem(0x1FFF0000, 32)
    if ob is None: sys.exit("reads still refused after unprotect")
    w0 = int.from_bytes(ob[0:4], "little"); wrp = int.from_bytes(ob[8:12], "little")
    protected = [i for i in range(12) if not (wrp >> i) & 1]
    log(f"  option bytes now {ob.hex()}"); log(f"  RDP 0x{(w0>>8)&0xFF:02X}  nWRP 0x{wrp:08X}  protected sectors {protected}")

if protected or FORCE_UNPROT:
    log("sending WRITE UNPROTECT (0x73)...")
    r = cmd(0x73); log("  ack1:", r.hex())
    r2 = rd(1, 5.0); log("  ack2:", r2.hex() or "none")
    log("  bootloader resets after unprotect; re-syncing (power-cycle the gauge if this stalls)")
    time.sleep(1.0)
    if not sync(120, "  NO REPLY - power-cycle the gauge now"): sys.exit("lost the bootloader after unprotect")
    ob = read_mem(0x1FFF0000, 32)
    if ob: wrp = int.from_bytes(ob[8:12], "little"); log(f"  nWRP now 0x{wrp:08X}, protected: {[i for i in range(12) if not (wrp>>i)&1]}")

if not binfile: log("no image given; session done"); s.close(); sys.exit(0)
img = open(binfile, "rb").read(); pad = img + b"\xFF" * ((-len(img)) % 4)
end = ADDR + len(pad)
ids = [i for i, (b, sz) in enumerate(SECTORS) if b < end and b + sz > ADDR]
log(f"image {len(img)} bytes -> erasing sectors {ids}")
r = cmd(0x44); log("  ERASE cmd ack:", r.hex())
if r != b"\x79": sys.exit("erase refused")
n = len(ids) - 1; payload = n.to_bytes(2, "big"); cs = payload[0] ^ payload[1]
for sid in ids: b = sid.to_bytes(2, "big"); payload += b; cs ^= b[0] ^ b[1]
s.write(payload + bytes([cs])); r = rd(1, 60.0); log("  ERASE done ack:", r.hex())
if r != b"\x79": sys.exit("erase failed")
t0 = time.time()
for off in range(0, len(pad), 256):
    chunk = pad[off:off+256]
    ok = False
    for attempt in range(3):
        if cmd(0x31) != b"\x79": continue
        if addr_frame(ADDR + off) != b"\x79": continue
        cs = len(chunk) - 1
        for b in chunk: cs ^= b
        s.write(bytes([len(chunk)-1]) + chunk + bytes([cs]))
        if rd(1, 3.0) == b"\x79": ok = True; break
    if not ok: sys.exit(f"write failed at {ADDR+off:08X}")
log(f"write done in {time.time()-t0:.0f}s; verifying...")
bad = 0
for off in range(0, len(pad), 256):
    chunk = pad[off:off+256]
    if read_mem(ADDR + off, len(chunk)) != chunk: bad += 1; log("  MISMATCH", hex(ADDR+off))
log("verify:", "OK" if bad == 0 else f"{bad} bad chunks")
if bad == 0 and not NO_GO:
    if cmd(0x21) == b"\x79" and addr_frame(ADDR) == b"\x79": log("GO issued: firmware running")
    # keep listening at 8N1 for a few seconds so the firmware's boot output right after the jump is captured
    try:
        import time as _t
        s.parity = serial.PARITY_NONE; s.timeout = 0.1; _t0 = _t.time(); _seen = b""
        while _t.time() - _t0 < 6: _seen += s.read(500)
        log("boot output after GO: " + (''.join(chr(b) if 32 <= b < 127 or b in (10, 13) else '.' for b in _seen) if _seen else "(none)"))
    except Exception as _e: log("post-GO listen failed: %r" % (_e,))
s.close()
