# SPDX-License-Identifier: GPL-2.0-or-later
# dis.py <dll> <symsfile> <name-or-rva> [maxinsn]  - disassemble a function, annotating calls with symbol names
import sys, struct, capstone, re
dll, symf, key = sys.argv[1], sys.argv[2], sys.argv[3]
maxn = int(sys.argv[4]) if len(sys.argv) > 4 else 200
data = open(dll, 'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe+6)[0]
opt = struct.unpack_from('<H', data, pe+20)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + i*40
    name = data[o:o+8].rstrip(b'\0').decode()
    vsz, va, rsz, raw = struct.unpack_from('<IIII', data, o+8)
    secs.append((name, va, vsz, raw, rsz))
def r2o(rva):
    for n, va, vsz, raw, rsz in secs:
        if va <= rva < va + max(vsz, rsz): return raw + rva - va
syms = {}; byname = {}
for line in open(symf, encoding='utf-16' if open(symf,'rb').read(2) in (b'\xff\xfe',) else 'utf-8', errors='replace'):
    p = line.split(None, 2)
    if len(p) < 3: continue
    try: a = int(p[0], 16)
    except: continue
    nm = p[2].strip()
    syms.setdefault(a, nm); byname.setdefault(nm, a)
if re.fullmatch(r'[0-9a-fA-F]+', key): start = int(key, 16)
else:
    cands = [n for n in byname if n == key] or [n for n in byname if key in n]
    if len(cands) != 1: print('\n'.join(cands[:30])); sys.exit(1 if not cands else 2)
    start = byname[cands[0]]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = False
off = r2o(start)
print(f'== {syms.get(start, hex(start))} @ {start:#x}')
n = 0
for ins in md.disasm(data[off:off+maxn*15], start):
    s = f'{ins.address:08x}  {ins.mnemonic:8} {ins.op_str}'
    m = re.search(r'0x([0-9a-f]+)', ins.op_str)
    if m:
        t = int(m.group(1), 16)
        if 'rip' in ins.op_str:
            mm = re.search(r'rip ([+-]) 0x([0-9a-f]+)', ins.op_str)
            if mm: t = ins.address + ins.size + (int(mm.group(2),16) * (1 if mm.group(1)=='+' else -1))
        if t in syms: s += f'   ; {syms[t]}'
    print(s); n += 1
    if n >= maxn or (ins.mnemonic in ('ret','int3') and n > 3 and maxn >= 9999): break
