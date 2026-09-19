import serial, time, sys, random, os
from serial.tools import list_ports
port = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.parity = serial.PARITY_EVEN
s.stopbits = serial.STOPBITS_ONE; s.timeout = 0.5; s.dtr = True; s.rts = False
s.open(); time.sleep(0.5); s.reset_input_buffer()
def rd(n, t=2.0):
    s.timeout = t; b = s.read(n); return b
def sync():
    s.reset_input_buffer(); s.write(b'\x7f'); r = rd(1, 0.5); return bool(r) and r[0] in (0x79, 0x1F)
t0 = time.time(); ok = False
while time.time() - t0 < 120:
    if sync(): ok = True; print(f"synced after {time.time()-t0:.1f}s", flush=True); break
    if 4 < time.time() - t0 < 5: print("NO REPLY YET - please POWER-CYCLE THE GAUGE now (jumper on); still polling...", flush=True)
    time.sleep(0.5)
if not ok: sys.exit("bootloader not responding after 120 s")
def read_mem(addr, n):
    for attempt in range(3):
        s.reset_input_buffer(); s.write(bytes([0x11, 0xEE]))
        if rd(1) != b'\x79': continue
        ab = addr.to_bytes(4,'big'); s.write(ab + bytes([ab[0]^ab[1]^ab[2]^ab[3]]))
        if rd(1) != b'\x79': continue
        s.write(bytes([n-1, (n-1) ^ 0xFF]))
        if rd(1) != b'\x79': continue
        data = rd(n, 3.0)
        if len(data) == n: return data
    raise RuntimeError(f"read failed at {addr:08X}")
os.makedirs("backup", exist_ok=True)
# option bytes (16 bytes at 0x1FFF0000) and OTP/ID area for the record
ob = read_mem(0x1FFF0000, 32); open("backup/option_bytes.bin","wb").write(ob)
print("option bytes @1FFF0000:", ' '.join(f'{x:02X}' for x in ob), flush=True)
uid = read_mem(0x1FF0F420, 12); print("unique id:", uid.hex(), flush=True)
fsz = read_mem(0x1FF0F442, 2); print("flash size (KB):", int.from_bytes(fsz,'little'), flush=True)
FLASH, SIZE, CH = 0x08000000, 0x200000, 256
t0 = time.time()
with open("backup/diagauge_fx_flash_2MB.bin","wb") as f:
    for off in range(0, SIZE, CH):
        f.write(read_mem(FLASH+off, CH))
        if off % 0x20000 == 0: print(f"  {off//1024:5d} KB  {time.time()-t0:5.0f}s", flush=True)
print(f"dump complete in {time.time()-t0:.0f}s", flush=True)
# verify 24 random chunks
img = open("backup/diagauge_fx_flash_2MB.bin","rb").read(); bad = 0
for off in random.sample(range(0, SIZE, CH), 24):
    if read_mem(FLASH+off, CH) != img[off:off+CH]: bad += 1; print("  MISMATCH at", hex(FLASH+off), flush=True)
print("verify:", "OK" if bad == 0 else f"{bad} mismatches", flush=True)
import hashlib; print("sha256:", hashlib.sha256(img).hexdigest(), flush=True)
ff = sum(1 for _ in range(0, SIZE, 4096) if img[_:_+4096] == b'\xff'*4096); print(f"blank 4K pages: {ff} of {SIZE//4096}", flush=True)
s.close()
