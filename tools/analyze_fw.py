import re, sys, struct, collections
img = open(sys.argv[1] if len(sys.argv)>1 else "backup/diagauge_fx_flash_2MB.bin","rb").read()
print(f"size {len(img)}  blank-tail starts at ~{len(img.rstrip(b'\xff'))} bytes")
sp, rv = struct.unpack_from("<II", img, 0); print(f"vector: SP={sp:08X} Reset={rv:08X}")
strs = re.findall(rb"[\x20-\x7e]{6,}", img)
print(f"{len(strs)} printable strings >= 6 chars")
keys = [b"MHD", b"SET", b"DIAGAUGE", b"Gauge", b"EKP", b"FNIS", b"OTM", b"NT35", b"ILI9", b"ST77", b"RM68", b"HX83", b"DSI", b"LTDC", b"LCD", b"panel", b"SDRAM", b"FreeRTOS", b"STM32", b"HAL", b"USART", b"UART", b"CAN", b"OBD", b"update", b"UPDATE", b"firmware", b"FIRMWARE", b".bin", b".BIN", b"bootloader", b"Boot", b"version", b"Version", b"LED", b"boot"]
hits = collections.OrderedDict()
for s_ in strs:
    for k in keys:
        if k in s_: hits.setdefault(s_, k)
print("--- keyword hits:")
seen=set()
for s_,k in hits.items():
    if s_ in seen: continue
    seen.add(s_); print(f"  [{k.decode()}] {s_.decode(errors='replace')[:110]}")
print("--- filename-like strings:")
for s_ in sorted(set(s for s in strs if re.search(rb"\.[A-Za-z0-9]{2,4}$", s))):
    print("  ", s_.decode(errors='replace')[:100])
print("--- longest 30 strings:")
for s_ in sorted(set(strs), key=len, reverse=True)[:30]: print("  ", s_.decode(errors='replace')[:120])
