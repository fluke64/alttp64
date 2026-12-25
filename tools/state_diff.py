#!/usr/bin/env python3
"""Compare two harness state dumps (--dump-state, one frame each): WRAM | SRAM | VRAM | OAM | CGRAM, little-endian.
Prints the differing ranges, with variables.h names for work RAM.  state_diff.py A B [ENGINE_DIR]"""
import re, sys
from pathlib import Path
a, b = Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes()
engine = Path(sys.argv[3] if len(sys.argv) > 3 else Path(__file__).resolve().parents[1] / 'engine')
names = {}
for line in (engine / 'src/variables.h').read_bytes().decode('latin-1').splitlines():
    m = re.match(r'#define (\w+) .*\(g_ram\+(0x[0-9A-Fa-f]+)\)', line)
    if m and not m.group(1).startswith('ADDR_'):
        names.setdefault(int(m.group(2), 16), m.group(1))
def name_of(off):
    best = max((k for k in names if k <= off), default=None)
    return f'{names[best]}+{off - best:#x}' if best is not None and off - best < 0x400 else '?'
regions = [('WRAM', 0x20000), ('SRAM', 0x2000), ('VRAM', 0x10000), ('OAM', 0x220), ('CGRAM', 0x200)]
pos = 0
for rname, size in regions:
    ra, rb = a[pos:pos + size], b[pos:pos + size]
    diffs = [i for i in range(size) if ra[i] != rb[i]]
    if diffs:
        runs, start, prev = [], diffs[0], diffs[0]
        for i in diffs[1:] + [None]:
            if i is None or i > prev + 8:
                runs.append((start, prev)); start = i
            if i is not None: prev = i
        print(f'{rname}: {len(diffs)} bytes differ in {len(runs)} ranges')
        for s, e in runs[:12]:
            where = name_of(s) if rname == 'WRAM' else (f'word {s // 2:#x}' if rname == 'VRAM' else '')
            print(f'  {s:#07x}-{e:#07x} {where:28} A {ra[s:min(e + 1, s + 16)].hex(" ")}')
            print(f'  {"":15} {"":28} B {rb[s:min(e + 1, s + 16)].hex(" ")}')
    pos += size
