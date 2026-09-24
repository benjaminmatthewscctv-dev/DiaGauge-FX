# Recover the stock firmware's GPIO map: finds HAL_GPIO_Init, decodes every call's port/pins/mode/pull/AF, and lists
# peripheral init structs (LTDC, FMC, USARTs, CAN, SDMMC). Run from the repo root: python tools/pinmap.py  (needs capstone)
import struct, collections, sys
from capstone import *
from capstone.arm import *
img = open("backup/diagauge_fx_flash_2MB.bin","rb").read()
BASE = 0x08000000
end = len(img.rstrip(b'\xff')) + 64
code = img[:end]
md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS); md.detail = True; md.skipdata = True
insns = list(md.disasm(code, BASE))
print(f"disassembled {len(insns)} instructions up to {BASE+end:08X}", file=sys.stderr)
byaddr = {i.address: k for k, i in enumerate(insns)}
def lit(addr):
    off = addr - BASE
    return struct.unpack_from("<I", img, off)[0] if 0 <= off < len(img)-3 else None
# ---- find BL targets
bl_targets = collections.Counter()
for i in insns:
    if i.id in (ARM_INS_BL,) and i.operands and i.operands[0].type == ARM_OP_IMM:
        bl_targets[i.operands[0].imm] += 1
# ---- score candidates for HAL_GPIO_Init
def score_gpio_init(t):
    k = byaddr.get(t)
    if k is None: return 0
    sc = 0; disps = collections.Counter()
    for i in insns[k:k+260]:
        if i.id == ARM_INS_POP and any(o.type==ARM_OP_REG and o.reg==ARM_REG_PC for o in i.operands): break
        for o in i.operands:
            if o.type == ARM_OP_MEM: disps[o.mem.disp] += 1
        if i.id == ARM_INS_LDR and i.operands[1].type==ARM_OP_MEM and i.operands[1].mem.base==ARM_REG_PC:
            v = lit((i.address & ~3) + 4 + i.operands[1].mem.disp)
            if v == 0x40013800: sc += 5
    for d,w in ((0x20,3),(0x24,3),(0x0C,1),(0x08,1),(0x04,1),(0x10,1)):
        if disps[d]: sc += w
    return sc
cands = sorted(((score_gpio_init(t), t, n) for t, n in bl_targets.items() if n >= 20), reverse=True)[:12]
def port_callers(t):
    n = 0
    for k, i in enumerate(insns):
        if i.id == ARM_INS_BL and i.operands and i.operands[0].type==ARM_OP_IMM and i.operands[0].imm == t:
            for j in insns[max(0,k-8):k]:
                if j.id == 0: continue
                if j.id == ARM_INS_LDR and len(j.operands)==2 and j.operands[0].reg==ARM_REG_R0 and j.operands[1].type==ARM_OP_MEM and j.operands[1].mem.base==ARM_REG_PC:
                    v = lit((j.address & ~3) + 4 + j.operands[1].mem.disp)
                    if v in range(0x40020000, 0x40022C00, 0x400): n += 1; break
    return n
cands = [(port_callers(t), s, t, n) for s,t,n in cands]
cands.sort(reverse=True)
print("HAL_GPIO_Init candidates (port-callers, score, addr, callers):", [(pc, s, hex(t), n) for pc,s,t,n in cands[:5]], file=sys.stderr)
GPIO_INIT = cands[0][2]
# ---- forward walk with constant tracking
PORTS = {0x40020000+0x400*i: "ABCDEFGHIJK"[i] for i in range(11)}
calls = []; mem = {}   # mem: absolute addr -> const
regs = {}; sp_mem = {}
def rv(r): return regs.get(r)
for idx, i in enumerate(insns):
    if i.id == 0: continue
    if i.id == ARM_INS_PUSH: regs = {}; sp_mem = {}; continue
    ops = i.operands
    try:
        if i.id in (ARM_INS_MOV, ARM_INS_MOVS, ARM_INS_MOVW) and len(ops)==2:
            regs[ops[0].reg] = ops[1].imm if ops[1].type==ARM_OP_IMM else rv(ops[1].reg)
        elif i.id == ARM_INS_MOVT and len(ops)==2 and ops[1].type==ARM_OP_IMM:
            base = rv(ops[0].reg) or 0; regs[ops[0].reg] = (base & 0xFFFF) | (ops[1].imm << 16)
        elif i.id == ARM_INS_ORR and len(ops)==3 and ops[2].type==ARM_OP_IMM and rv(ops[1].reg) is not None:
            regs[ops[0].reg] = rv(ops[1].reg) | ops[2].imm
        elif i.id == ARM_INS_ADD and len(ops)==3 and ops[1].type==ARM_OP_REG and ops[1].reg==ARM_REG_SP and ops[2].type==ARM_OP_IMM:
            regs[ops[0].reg] = ("sp", ops[2].imm)
        elif i.id == ARM_INS_ADD and len(ops)==3 and ops[2].type==ARM_OP_IMM and isinstance(rv(ops[1].reg), int):
            regs[ops[0].reg] = rv(ops[1].reg) + ops[2].imm
        elif i.id == ARM_INS_ADD and len(ops)==3 and ops[2].type==ARM_OP_IMM and isinstance(rv(ops[1].reg), tuple):
            regs[ops[0].reg] = ("sp", rv(ops[1].reg)[1] + ops[2].imm)
        elif i.id == ARM_INS_ADD and len(ops)==2 and ops[1].type==ARM_OP_IMM and isinstance(rv(ops[0].reg), tuple):
            regs[ops[0].reg] = ("sp", rv(ops[0].reg)[1] + ops[1].imm)
        elif i.id == ARM_INS_SUB and len(ops)==3 and ops[2].type==ARM_OP_IMM and isinstance(rv(ops[1].reg), int):
            regs[ops[0].reg] = rv(ops[1].reg) - ops[2].imm
        elif i.id == ARM_INS_LDR and len(ops)==2 and ops[1].type==ARM_OP_MEM:
            m = ops[1].mem
            if m.base == ARM_REG_PC: regs[ops[0].reg] = lit((i.address & ~3) + 4 + m.disp)
            elif m.base == ARM_REG_SP: regs[ops[0].reg] = sp_mem.get(m.disp)
            elif isinstance(rv(m.base), int): regs[ops[0].reg] = mem.get(rv(m.base)+m.disp)
            elif isinstance(rv(m.base), tuple): regs[ops[0].reg] = sp_mem.get(rv(m.base)[1]+m.disp)
            else: regs[ops[0].reg] = None
        elif i.id in (ARM_INS_STR,) and len(ops)==2 and ops[1].type==ARM_OP_MEM:
            m = ops[1].mem; v = rv(ops[0].reg)
            if m.base == ARM_REG_SP: sp_mem[m.disp] = v
            elif isinstance(rv(m.base), tuple): sp_mem[rv(m.base)[1]+m.disp] = v
            elif isinstance(rv(m.base), int) and 0x20000000 <= rv(m.base) < 0x20080000: mem[rv(m.base)+m.disp] = v
        elif i.id == ARM_INS_STRD and len(ops)==3 and ops[2].type==ARM_OP_MEM:
            m = ops[2].mem
            for k,(r) in enumerate((ops[0].reg, ops[1].reg)):
                v = rv(r)
                if m.base == ARM_REG_SP: sp_mem[m.disp+4*k] = v
                elif isinstance(rv(m.base), tuple): sp_mem[rv(m.base)[1]+m.disp+4*k] = v
                elif isinstance(rv(m.base), int) and 0x20000000 <= rv(m.base) < 0x20080000: mem[rv(m.base)+m.disp+4*k] = v
        elif i.id == ARM_INS_STM or i.id == ARM_INS_STMDB:
            pass
        elif i.id == ARM_INS_BL and ops and ops[0].type==ARM_OP_IMM:
            if ops[0].imm == GPIO_INIT:
                port = rv(ARM_REG_R0); s = rv(ARM_REG_R1)
                def fld(k):
                    if isinstance(s, tuple): return sp_mem.get(s[1]+k)
                    if isinstance(s, int): return mem.get(s+k)
                    return None
                calls.append((i.address, port, fld(0), fld(4), fld(8), fld(12), fld(16)))
            # after any call, caller-saved regs unknown
            for r in (ARM_REG_R0,ARM_REG_R1,ARM_REG_R2,ARM_REG_R3,ARM_REG_R12): regs.pop(r, None)
        elif i.id in (ARM_INS_BLX,):
            for r in (ARM_REG_R0,ARM_REG_R1,ARM_REG_R2,ARM_REG_R3,ARM_REG_R12): regs.pop(r, None)
        elif ops and ops[0].type==ARM_OP_REG and i.id not in (ARM_INS_CMP, ARM_INS_TST, ARM_INS_STR, ARM_INS_STRB, ARM_INS_STRH, ARM_INS_STRD, ARM_INS_B, ARM_INS_CBZ, ARM_INS_CBNZ, ARM_INS_IT):
            # unknown writer to first operand
            if i.id not in (ARM_INS_MOV, ARM_INS_MOVS, ARM_INS_MOVW, ARM_INS_MOVT, ARM_INS_ORR, ARM_INS_ADD, ARM_INS_SUB, ARM_INS_LDR):
                regs.pop(ops[0].reg, None)
    except Exception as e:
        pass
MODES = {0:"IN",1:"OUT_PP",0x11:"OUT_OD",2:"AF_PP",0x12:"AF_OD",3:"ANALOG"}
print(f"\n=== {len(calls)} HAL_GPIO_Init calls decoded")
rows = []
for addr, port, pin, mode, pull, speed, af in calls:
    pn = PORTS.get(port, f"{port:#x}" if isinstance(port,int) else "?")
    pins = [b for b in range(16) if isinstance(pin,int) and pin>>b & 1] if isinstance(pin,int) else "?"
    m = MODES.get(mode, f"{mode:#x}" if isinstance(mode,int) else "?") if mode is not None else "?"
    rows.append((pn, pins, m, pull, speed, af, addr))
rows.sort(key=lambda r: (str(r[0]), str(r[5])))
import json; json.dump([dict(port=r[0], pins=r[1], mode=r[2], pull=r[3], speed=r[4], af=r[5], site=r[6]) for r in rows], open("pinmap.json","w"), indent=1)
json.dump({f"{a:08X}": [mem.get(a+4*k) for k in range(0,16)] for a,v in mem.items() if v in (0x40016800,0xA0000140,0x40011000,0x40004400,0x40004800,0x40011C00,0x40006400)}, open("periph_structs.json","w"), indent=1)
for pn, pins, m, pull, speed, af, addr in rows:
    afs = f"AF{af}" if isinstance(af,int) and m.startswith("AF") else ("-" if not m.startswith("AF") else "AF?")
    print(f"  {addr:08X}  P{pn:<2} pins={str(pins):<32} mode={m:<7} pull={pull} speed={speed} {afs}")
# ---- LTDC / FMC structs in RAM
print("\n=== RAM structs whose first word is a peripheral instance")
for a, v in sorted(mem.items()):
    if v in (0x40016800, 0xA0000140, 0x4002B000, 0x40011000, 0x40004400, 0x40004800, 0x40011C00, 0x40006400):
        name = {0x40016800:"LTDC",0xA0000140:"FMC_SDRAM",0x4002B000:"DMA2D",0x40011000:"USART1",0x40004400:"USART2",0x40004800:"USART3",0x40011C00:"SDMMC2",0x40006400:"CAN1"}[v]
        fields = [mem.get(a+4*k) for k in range(1,16)]
        print(f"  {a:08X} {name}: " + ' '.join(str(f) for f in fields))
