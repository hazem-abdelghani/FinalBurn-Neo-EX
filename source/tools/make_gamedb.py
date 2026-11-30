#!/usr/bin/env python3
"""Turns FinalBurn Neo's gamelist.txt (github.com/libretro/FBNeo) into games.bin, the table the game list reads.

  python3 tools/make_gamedb.py gamelist.txt games.bin [drvinfo.tsv]

games.bin is a 4-byte little-endian length followed by the zlib-compressed table: one line per set,
sorted by name, fields separated by TAB: name, full name, parent, year, manufacturer, hardware, status, and (from drvinfo.tsv, made by
make_drvinfo.py from the core) genre flags (hex), players, family flags (hex), board ROM set, sample set, comment.
"""
import os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import add_atomiswave

def main():
    src, dst = sys.argv[1], sys.argv[2]
    info = {}
    if len(sys.argv) > 3:
        for l in open(sys.argv[3], encoding='utf-8', errors='replace'):
            p = l.rstrip('\n').split('\t')
            if len(p) >= 7: info[p[0]] = p[1:7]
    rows = {}
    for line in open(src, encoding='utf-8', errors='replace'):
        if not line.startswith('| '):
            continue
        c = [x.strip() for x in line.rstrip('\n').split('|')[1:-1]]
        if len(c) < 7 or c[0] in ('name', ''):
            continue
        name, status, title, parent, year, maker, hw = c[:7]
        clean = lambda s: s.replace('\\\'', "'").replace('\t', ' ')      # (the list writes an apostrophe as \' in a C string: Mr. Do's Castle)
        extra = info.get(name.lower(), ['0', '0', '0', '', '', ''])
        rows[name.lower()] = '\t'.join([name.lower(), clean(title), parent.lower(), year, clean(maker), clean(hw), status.replace(' ', '')] + extra)
    add_atomiswave.add_rows(rows, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'atomiswave.h'))      # the Atomiswave sets (the Flycast core runs them)
    text = '\n'.join(rows[k] for k in sorted(rows)) + '\n'
    raw = text.encode('utf-8')
    open(dst, 'wb').write(struct.pack('<i', len(raw)) + zlib.compress(raw, 9))
    print(len(rows), 'sets,', len(raw), 'bytes,', len(zlib.compress(raw, 9)), 'compressed')

main()
