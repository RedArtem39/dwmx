# SPDX-License-Identifier: GPL-2.0-or-later
# xref.py <dll> <symsfile> <name|rva>  - direct call/jmp sites (E8/E9 rel32) to a function, with the containing function
import sys, struct, re, bisect
dll, symf, key = sys.argv[1:4]
data = open(dll,'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]; nsec = struct.unpack_from('<H', data, pe+6)[0]; opt = struct.unpack_from('<H', data, pe+20)[0]
syms = {}; byname = {}
for line in open(symf, encoding='utf-8', errors='replace'):
    p = line.split(None, 2)
    if len(p) < 3: continue
    try: a = int(p[0],16)
    except: continue
    syms.setdefault(a, p[2].strip()); byname.setdefault(p[2].strip(), a)
addrs = sorted(syms)
tgt = int(key,16) if re.fullmatch(r'[0-9a-fA-F]+', key) else byname[key]
for i in range(nsec):
    o = pe+24+opt+i*40
    if data[o:o+8].rstrip(b'\0') != b'.text': continue
    vsz, va, rsz, raw = struct.unpack_from('<IIII', data, o+8)
    sec = data[raw:raw+rsz]
    for j in range(len(sec)-5):
        if sec[j] in (0xE8, 0xE9):
            rel = struct.unpack_from('<i', sec, j+1)[0]
            src = va + j
            if src + 5 + rel == tgt:
                k = bisect.bisect_right(addrs, src) - 1
                print(f'{src:08x} {"call" if sec[j]==0xE8 else "jmp "} in {syms[addrs[k]]}+{src-addrs[k]:#x}')
