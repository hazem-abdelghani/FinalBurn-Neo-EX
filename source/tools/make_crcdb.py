#!/usr/bin/env python3
"""Turns FinalBurn Neo's arcade .dat (github.com/libretro/FBNeo, dats/) into crcs.bin, the table that says which files a set needs.

  python3 tools/make_crcdb.py "FinalBurn Neo (ClrMame Pro XML, Arcade only).dat" crcs.bin

crcs.bin: a 4-byte little-endian length, then the zlib-compressed table. The table is a count of sets (u32), then for each set, sorted by name:
name\\0 cloneof\\0 romof\\0 then a u16 count, that many u32 CRC-32 values and then the file name (zero-terminated) of each of them in the same order; the CRC-32 values are (every file of the set with a checksum: the files it shares with its parent
and its BIOS set are listed too, so a set is complete when every one of them is found in its own zip or in the zips of its parent or BIOS sets).
"""
import re, struct, sys, zlib

def main():
    t = open(sys.argv[1], encoding='utf-8', errors='replace').read()
    sets = {}
    for m in re.finditer(r'<game name="([^"]+)"([^>]*)>(.*?)</game>', t, re.S):
        name, attrs, body = m.group(1).lower(), m.group(2), m.group(3)
        co = re.search(r'cloneof="([^"]+)"', attrs)
        ro = re.search(r'romof="([^"]+)"', attrs)
        files = {}
        for r in re.finditer(r'<rom name="([^"]+)"[^>]*?crc="([0-9a-fA-F]{8})"', body):
            c = int(r.group(2), 16)
            if c and c not in files: files[c] = r.group(1)
        crcs = sorted(files)
        sets[name] = (co.group(1).lower() if co else '', ro.group(1).lower() if ro else '', crcs, [files[c] for c in crcs])
    out = bytearray(struct.pack('<I', len(sets)))
    for name in sorted(sets):
        co, ro, crcs, fnames = sets[name]
        out += name.encode() + b'\0' + co.encode() + b'\0' + ro.encode() + b'\0'
        out += struct.pack('<H', len(crcs)) + struct.pack('<%dI' % len(crcs), *crcs)
        for fn in fnames: out += fn.encode() + b'\0'            # the file name of each checksum, in the same order
    comp = zlib.compress(bytes(out), 9)
    open(sys.argv[2], 'wb').write(struct.pack('<i', len(out)) + comp)
    print(len(sets), 'sets,', len(out), 'bytes,', len(comp), 'compressed')

main()
