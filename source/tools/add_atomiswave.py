#!/usr/bin/env python3
"""Puts the Atomiswave sets of atomiswave.h into games.bin (the table the game list reads).

  python3 tools/add_atomiswave.py games.bin atomiswave.h        (changes games.bin in place; running it again changes nothing)

make_gamedb.py calls add_rows() too, so a games.bin made from a new gamelist.txt keeps the Atomiswave sets.
"""
import re, struct, sys, zlib

HW = 'Sammy Atomiswave'

def aw_rows(header):
    rows = {}
    for m in re.finditer(r'AW\("([^"]*)",\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]*)"\)', open(header, encoding='utf-8').read()):
        name, title, parent, genre, year, maker = m.groups()
        # name, full name, parent, year, maker, hardware, status, genre flags, players, family flags, board ROM set, sample set, comment
        rows[name] = '\t'.join([name, title, parent, year, maker, HW, '', genre, '2', '0', '', '', ''])
    return rows

def add_rows(rows, header):
    for k, v in aw_rows(header).items():
        rows.setdefault(k, v)            # (a set FinalBurn Neo itself lists is left as it is)
    return rows

def main():
    dst, header = sys.argv[1], sys.argv[2]
    data = open(dst, 'rb').read()
    raw = zlib.decompress(data[4:]).decode('utf-8')
    rows = {l.split('\t')[0]: l for l in raw.split('\n') if l}
    rows = {k: v for k, v in rows.items() if v.split('\t')[5] != HW}      # (the old Atomiswave rows are made again)
    n = len(rows)
    add_rows(rows, header)
    text = '\n'.join(rows[k] for k in sorted(rows)) + '\n'
    out = text.encode('utf-8')
    open(dst, 'wb').write(struct.pack('<i', len(out)) + zlib.compress(out, 9))
    print(n, 'sets of FinalBurn Neo +', len(rows) - n, 'Atomiswave sets =', len(rows))

if __name__ == '__main__':
    main()
