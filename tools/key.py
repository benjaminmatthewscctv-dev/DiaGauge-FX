import serial, time, sys
from serial.tools import list_ports
port = next((p.device for p in list_ports.comports() if p.vid == 0x2341), None)
s = serial.Serial(); s.port=port; s.baudrate=115200; s.parity=serial.PARITY_NONE; s.stopbits=serial.STOPBITS_ONE
s.timeout=0.1; s.dtr=True; s.rts=False; s.open(); time.sleep(0.2); s.reset_input_buffer()
s.write(sys.argv[1].encode()); wait = float(sys.argv[2]) if len(sys.argv)>2 else 9.5
t0=time.time(); buf=b''
while time.time()-t0 < wait:
    c=s.read(512)
    if c: buf+=c
print(''.join(chr(b) if 32<=b<127 or b in (10,13) else '.' for b in buf).strip()); s.close()
