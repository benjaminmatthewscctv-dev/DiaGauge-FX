import serial, time, sys
from serial.tools import list_ports
port = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
print("bridge:", port)
if not port: sys.exit(1)
def hexs(b): return ' '.join(f'{x:02X}' for x in b)
def asc(b): return ''.join(chr(x) if 32<=x<127 else '.' for x in b)
def openp(baud, parity, swap):
    s = serial.Serial(); s.port=port; s.baudrate=baud; s.parity=parity
    s.stopbits = serial.STOPBITS_TWO if swap else serial.STOPBITS_ONE
    s.timeout=0.2; s.dtr=True; s.rts=False; s.open(); time.sleep(0.35); s.reset_input_buffer(); return s
print("=== A: STM32 bootloader sync, 8E1, both pin orders")
for swap in (False, True):
    s = openp(115200, serial.PARITY_EVEN, swap)
    hits = []
    for i in range(4):
        s.reset_input_buffer(); s.write(b'\x7f'); time.sleep(0.4); r = s.read(8); hits.append(hexs(r) or '-'); 
        if r and r[0] in (0x79, 0x1F): break
        time.sleep(0.2)
    print(f"  pins {'SWAPPED' if swap else 'normal '}: {hits}")
    s.close()
print("=== B: passive sniff, 8N1, both pin orders, 3 s each")
for swap in (False, True):
    for baud in (115200, 9600, 57600, 38400, 230400, 460800, 921600, 19200):
        s = openp(baud, serial.PARITY_NONE, swap); t0=time.time(); buf=b''
        while time.time()-t0 < 3.0:
            c = s.read(4096)
            if c: buf += c
        s.close()
        pr = sum(1 for x in buf if 32<=x<127 or x in (10,13))
        tag = f"  {'SWAP' if swap else 'norm'} {baud:>7}: {len(buf):5d} bytes, {pr:5d} printable"
        print(tag + ("   " + asc(buf[:160]) if buf else ""))
