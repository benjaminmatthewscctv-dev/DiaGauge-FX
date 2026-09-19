"""Flash a raw binary to the STM32F769 on the DiaGauge FX via the ROM bootloader through the Nano bridge.
Usage: python bl_flash.py firmware.bin [--address 0x08000000] [--mass-erase]
Erases only the sectors the image spans (single-bank F76x layout), writes in 256-byte chunks, verifies by read-back.
Open the port first, then power-cycle the gauge with BOOT0 jumpered if the bootloader does not answer.
"""
import serial, time, sys, argparse, hashlib
from serial.tools import list_ports
ap = argparse.ArgumentParser(); ap.add_argument("binfile"); ap.add_argument("--address", type=lambda x:int(x,0), default=0x08000000)
ap.add_argument("--mass-erase", action="store_true"); ap.add_argument("--go", action="store_true", help="jump to the image after flashing")
ap.add_argument("--verify-only", action="store_true", help="skip erase/write, just verify and optionally go")
a = ap.parse_args()
img = open(a.binfile,"rb").read(); print(f"image {len(img)} bytes, sha256 {hashlib.sha256(img).hexdigest()[:16]}...")
port = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
s = serial.Serial(); s.port=port; s.baudrate=115200; s.parity=serial.PARITY_EVEN; s.stopbits=serial.STOPBITS_ONE
s.timeout=0.5; s.dtr=True; s.rts=False; s.open(); time.sleep(0.8); s.reset_input_buffer()
def rd(n,t=2.0): s.timeout=t; return s.read(n)
def sync():
    s.reset_input_buffer(); s.write(b'\x7f'); r=rd(1,0.5); return bool(r) and r[0] in (0x79,0x1F)
t0=time.time(); ok=False
while time.time()-t0 < 300:
    if sync(): ok=True; print(f"bootloader synced after {time.time()-t0:.1f}s", flush=True); break
    if 4 < time.time()-t0 < 5: print("NO REPLY - power-cycle the gauge now (BOOT0 jumper on)", flush=True)
    time.sleep(0.5)
if not ok: sys.exit("no bootloader")
def cmd(c):
    s.reset_input_buffer(); s.write(bytes([c, c^0xFF])); return rd(1)==b'\x79'
def addr_frame(addr):
    ab=addr.to_bytes(4,'big'); s.write(ab+bytes([ab[0]^ab[1]^ab[2]^ab[3]])); return rd(1)==b'\x79'
def read_mem(addr,n):
    for _ in range(3):
        if not cmd(0x11): continue
        if not addr_frame(addr): continue
        s.write(bytes([n-1,(n-1)^0xFF]))
        if rd(1)!=b'\x79': continue
        d=rd(n,3.0)
        if len(d)==n: return d
    raise RuntimeError(f"read failed @{addr:08X}")
def write_mem(addr,data):
    assert len(data)<=256 and len(data)%4==0
    for _ in range(3):
        if not cmd(0x31): continue
        if not addr_frame(addr): continue
        n=len(data)-1; cs=n
        for b in data: cs^=b
        s.write(bytes([n])+data+bytes([cs]))
        if rd(1,3.0)==b'\x79': return
    raise RuntimeError(f"write failed @{addr:08X}")
# single-bank STM32F76x sector map (2 MB, nDBANK=1)
SECTORS=[(0x08000000,0x8000),(0x08008000,0x8000),(0x08010000,0x8000),(0x08018000,0x8000),(0x08020000,0x20000)]+[(0x08040000+i*0x40000,0x40000) for i in range(7)]
def ext_erase(sector_ids=None):
    if not cmd(0x44): raise RuntimeError("erase cmd refused")
    if sector_ids is None:
        s.write(b'\xFF\xFF\x00')
    else:
        n=len(sector_ids)-1; payload=n.to_bytes(2,'big'); cs=payload[0]^payload[1]
        for sid in sector_ids: b=sid.to_bytes(2,'big'); payload+=b; cs^=b[0]^b[1]
        s.write(payload+bytes([cs]))
    r=rd(1,60.0)
    if r!=b'\x79': raise RuntimeError(f"erase not acked: {r.hex()}")
end=a.address+len(img)
pad = img + b'\xFF'*((-len(img))%4)
if a.verify_only: pass
elif a.mass_erase:
    print("mass erase...", flush=True); ext_erase(None)
else:
    ids=[i for i,(base,size) in enumerate(SECTORS) if base<end and base+size>a.address]
    print("erasing sectors", ids, flush=True); ext_erase(ids)
print("erase done", flush=True)
pad = img + b'\xFF'*((-len(img))%4)
t0=time.time()
for off in range(0,len(pad),256):
    write_mem(a.address+off, pad[off:off+256])
    if off % 0x10000 == 0: print(f"  wrote {off//1024} KB", flush=True)
print(f"write done in {time.time()-t0:.0f}s, verifying...", flush=True)
bad=0
for off in range(0,len(pad),256):
    chunk = pad[off:off+256]
    if read_mem(a.address+off,len(chunk))!=chunk: bad+=1; print("  MISMATCH @",hex(a.address+off), flush=True)
print("verify:", "OK" if bad==0 else f"{bad} bad chunks", flush=True)
if a.go and bad==0:
    if cmd(0x21) and addr_frame(a.address): print("GO issued: image running (remove BOOT0 jumper before next power-cycle)")
s.close()
