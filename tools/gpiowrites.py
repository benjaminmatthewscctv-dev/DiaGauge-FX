# List every output-pin write in the stock firmware (HAL_GPIO_WritePin-style calls), grouped by calling function.
# Run from the repo root: python tools/gpiowrites.py  (needs capstone)
import struct, collections, sys, json
from capstone import *
from capstone.arm import *
img = open("backup/diagauge_fx_flash_2MB.bin","rb").read(); BASE=0x08000000
end = len(img.rstrip(b'\xff')) + 64
md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS); md.detail=True; md.skipdata=True
insns = [i for i in md.disasm(img[:end], BASE)]
byaddr = {i.address:k for k,i in enumerate(insns)}
def lit(a):
    o=a-BASE; return struct.unpack_from("<I",img,o)[0] if 0<=o<len(img)-3 else None
PORTS = {0x40020000+0x400*i: "ABCDEFGHIJK"[i] for i in range(11)}
# candidate small functions writing BSRR (+0x18)
targets = collections.Counter()
for i in insns:
    if i.id==ARM_INS_BL and i.operands and i.operands[0].type==ARM_OP_IMM: targets[i.operands[0].imm]+=1
def is_writepin(t):
    k=byaddr.get(t)
    if k is None: return False
    n=0; bsrr=False
    for i in insns[k:k+40]:
        if i.id==0: continue
        n+=1
        for o in i.operands:
            if o.type==ARM_OP_MEM and o.mem.disp==0x18 and i.id==ARM_INS_STR: bsrr=True
        if i.id in (ARM_INS_POP, ARM_INS_BX) : break
    return bsrr and n<40
cands=[(n,t) for t,n in targets.items() if n>=10 and is_writepin(t)]
cands.sort(reverse=True); print("WritePin-like:", [(hex(t),n) for n,t in cands[:4]], file=sys.stderr)
WP = {t for n,t in cands[:2]}
# forward walk
regs={}; hits=[]; func=None
for i in insns:
    if i.id==0: continue
    if i.id==ARM_INS_PUSH: regs={}; func=i.address; continue
    ops=i.operands
    try:
        if i.id in (ARM_INS_MOV,ARM_INS_MOVS,ARM_INS_MOVW) and len(ops)==2: regs[ops[0].reg]= ops[1].imm if ops[1].type==ARM_OP_IMM else regs.get(ops[1].reg)
        elif i.id==ARM_INS_MOVT and ops[1].type==ARM_OP_IMM: regs[ops[0].reg]=((regs.get(ops[0].reg) or 0)&0xFFFF)|(ops[1].imm<<16)
        elif i.id==ARM_INS_LDR and ops[1].type==ARM_OP_MEM and ops[1].mem.base==ARM_REG_PC: regs[ops[0].reg]=lit((i.address&~3)+4+ops[1].mem.disp)
        elif i.id==ARM_INS_LDR: regs[ops[0].reg]=None
        elif i.id==ARM_INS_BL and ops and ops[0].type==ARM_OP_IMM:
            if ops[0].imm in WP:
                p=regs.get(ARM_REG_R0); pin=regs.get(ARM_REG_R1); st=regs.get(ARM_REG_R2)
                if p in PORTS and isinstance(pin,int):
                    pins=[b for b in range(16) if pin>>b&1]
                    hits.append((i.address, func, PORTS[p], pins, st))
            for r in (ARM_REG_R0,ARM_REG_R1,ARM_REG_R2,ARM_REG_R3,ARM_REG_R12): regs.pop(r,None)
        elif ops and ops[0].type==ARM_OP_REG and i.id not in (ARM_INS_CMP,ARM_INS_TST,ARM_INS_STR,ARM_INS_STRB,ARM_INS_STRH,ARM_INS_STRD,ARM_INS_B,ARM_INS_CBZ,ARM_INS_CBNZ,ARM_INS_IT): regs.pop(ops[0].reg,None)
    except Exception: pass
print(f"{len(hits)} GPIO write sites")
byfunc=collections.defaultdict(list)
for site,func,port,pins,st in hits: byfunc[func].append((site,port,pins,st))
for func in sorted(byfunc):
    print(f"-- function {func:08X}: " + "; ".join(f"P{port}{','.join(map(str,pins))}={'H' if st==1 else 'L' if st==0 else '?'}" for site,port,pins,st in byfunc[func]))
json.dump(hits, open("gpio_writes.json","w"))
