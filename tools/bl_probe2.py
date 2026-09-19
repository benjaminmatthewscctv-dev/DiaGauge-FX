import serial, time, sys
from serial.tools import list_ports
port = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
print("bridge port:", port, flush=True)
if not port: sys.exit("Nano not found")
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.parity = serial.PARITY_EVEN
s.stopbits = serial.STOPBITS_ONE; s.timeout = 0.5; s.dtr = True; s.rts = False
s.open(); time.sleep(1.0); s.reset_input_buffer()
print("port open and bridge configured. POWER-CYCLE THE GAUGE NOW (jumper on). Polling for up to 90 s...", flush=True)
def hexs(b): return ' '.join(f'{x:02X}' for x in b)
def rd(n, t=1.5):
    s.timeout = t; return s.read(n)
ACK, NACK = 0x79, 0x1F
t0 = time.time(); got = None
while time.time() - t0 < 90:
    s.reset_input_buffer(); s.write(b'\x7f'); r = rd(1, 0.5)
    if r and r[0] in (ACK, NACK): got = r[0]; print(f"[{time.time()-t0:5.1f}s] sync reply {hexs(r)}", flush=True); break
    if r: print(f"[{time.time()-t0:5.1f}s] stray {hexs(r)}", flush=True)
    time.sleep(0.5)
if got is None: sys.exit("no bootloader response in 90 s")
def cmd(c):
    s.reset_input_buffer(); s.write(bytes([c, c ^ 0xFF])); return rd(1)
r = cmd(0x00); print("GET ack:", hexs(r), flush=True)
if r == b'\x79':
    n = rd(1)[0]; ver = rd(1)[0]; cmds = rd(n); ack = rd(1)
    print(f"  bootloader version {ver>>4}.{ver&0xF}, commands: {hexs(cmds)}", flush=True)
r = cmd(0x01); print("GET_VER ack:", hexs(r), flush=True)
if r == b'\x79':
    ver = rd(1)[0]; o1 = rd(1)[0]; o2 = rd(1)[0]; ack = rd(1)
    print(f"  version {ver>>4}.{ver&0xF}, option bytes {o1:02X} {o2:02X}", flush=True)
r = cmd(0x02); print("GET_ID ack:", hexs(r), flush=True)
if r == b'\x79':
    n = rd(1)[0]; pid = rd(n+1); ack = rd(1)
    print(f"  chip id: {hexs(pid)}  (04 51 = STM32F76x/F77x)", flush=True)
r = cmd(0x11); print("READ_MEM ack:", hexs(r), flush=True)
if r == b'\x79':
    ab = (0x08000000).to_bytes(4,'big'); s.write(ab + bytes([ab[0]^ab[1]^ab[2]^ab[3]])); r2 = rd(1); print("  addr ack:", hexs(r2), flush=True)
    if r2 == b'\x79':
        s.write(bytes([15, 15 ^ 0xFF])); r3 = rd(1); data = rd(16); print("  len ack:", hexs(r3), "first 16 bytes of flash:", hexs(data), flush=True)
        print("  => FLASH IS READABLE: no readout protection. A full backup is possible.", flush=True)
    else:
        print("  => address rejected: READOUT PROTECTED (level 1). Flash cannot be read; it can be erased and rewritten after unprotect.", flush=True)
else:
    print("  => READ MEMORY refused: readout protection level 1 is active. Erase-and-rewrite still possible via unprotect.", flush=True)
s.close()
