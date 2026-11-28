#!/usr/bin/env python3
"""Reads the driver table of a FinalBurn Neo libretro core (the DLL, read only: nothing is run or changed) and writes drvinfo.tsv: for every set the
genre flags, the number of players, the family flags, the board ROM set, the sample set and the comment (the facts FinalBurn Neo's own game
information window shows and that gamelist.txt does not have). make_gamedb.py adds them to games.bin.

  python3 tools/make_drvinfo.py fbneo_libretro.dll gamelist.txt drvinfo.tsv

How: each set has a BurnDriver structure in the DLL's data (pointers to the short name, parent, board ROM, sample set, date, full name, comment,
maker and system, then flags, players, hardware, genre and family as 32-bit numbers). The structures are found by looking for a pointer to a set
name of gamelist.txt whose full-name pointer (40 bytes further) points to the full name of that set. 64-bit DLLs only. Needs numpy."""
import struct, sys
import numpy as np

def main():
    dll, lst, dst = sys.argv[1:4]
    d = open(dll, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    assert d[pe:pe + 4] == b'PE\0\0'
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    opt = pe + 24
    osz = struct.unpack_from('<H', d, pe + 20)[0]
    assert struct.unpack_from('<H', d, opt)[0] == 0x20b, "a 64-bit DLL is needed"
    base = struct.unpack_from('<Q', d, opt + 24)[0]
    img = struct.unpack_from('<I', d, opt + 56)[0]
    secs = []
    for i in range(nsec):
        o = opt + osz + i * 40
        name = d[o:o + 8].rstrip(b'\0')
        vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
        secs.append((name, va, vs, ro, rs))

    def off(va):
        r = va - base
        for n, v, vs, ro, rs in secs:
            if v <= r < v + max(vs, rs):
                return ro + (r - v)
        return None

    def cstr(va, maxl=300):
        if not va:
            return b''
        o = off(va)
        if o is None:
            return None
        e = d.find(b'\0', o, o + maxl)
        return d[o:e] if e > 0 else None

    names = {}
    for l in open(lst, errors='replace'):
        if l.startswith('| ') and not l.startswith('| name'):
            p = [x.strip() for x in l.split('|')[1:-1]]
            if len(p) >= 7:
                names[p[0]] = p
    found = {}
    for n, v, vs, ro, rs in secs:
        if n in (b'.text', b'.reloc', b'.rsrc', b'.idata', b'.pdata', b'.xdata', b'.bss', b'.edata', b'.tls'):
            continue
        arr = np.frombuffer(d, dtype='<u8', count=rs // 8, offset=ro)
        for i in np.nonzero((arr >= base) & (arr < base + img))[0]:
            o = ro + int(i) * 8
            if o + 136 > len(d):
                continue
            s = cstr(int(arr[i]), 40)
            if not s:
                continue
            s = s.decode('latin1')
            if s not in names or s in found:
                continue
            ptrs = struct.unpack_from('<9Q', d, o)          # short name, parent, board ROM, sample name, date, full name, comment, maker, system
            fn = cstr(ptrs[5], 200) if ptrs[5] else None
            if not fn or fn.decode('latin1', 'replace').strip() not in (names[s][2].strip(), names[s][2][:len(fn)].strip()):
                continue
            flags, players, hw, genre, family = struct.unpack_from('<5i', d, o + 104)
            g = lambda p: (cstr(p, 300) or b'').decode('latin1', 'replace').replace('\t', ' ').replace('\n', ' ')
            found[s] = (genre & 0xFFFFFFFF, players, family & 0xFFFFFFFF, g(ptrs[2]), g(ptrs[3]), g(ptrs[6]))
    with open(dst, 'w', encoding='utf-8') as f:
        for k in sorted(found):
            gen, pl, fam, board, smp, com = found[k]
            f.write('\t'.join([k, '%x' % gen, str(pl), '%x' % fam, board, smp, com]) + '\n')
    print(len(found), 'of', len(names), 'sets found')

main()
