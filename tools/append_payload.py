#!/usr/bin/env python3
"""Append game data to an engine ROM (snes64/n64/payload.h describes the layout).

    append_payload.py ENGINE.z64 BLOB KIND -o OUT.z64 [--kind-version N]

The engine ROM holds no game data; the output is the engine ROM, zeros to the next 64 KB boundary, a 64-byte
header, the blob, zeros to a multiple of 512. The output must not exist yet: a build is never overwritten.

The reader (payload.c) looks at the first 64 KB boundary after the last file in the ROM's libdragon table of
contents and the 15 after it; this tool checks the blob lands in that window.
"""
import argparse
import os
import struct
import sys
import zlib

SLOT = 0x10000
SLOTS = 16


def toc_end(rom):
    """End (ROM offset) of the last file listed in libdragon's TOC, as payload.c computes it."""
    for i in range(1024):
        at = 0x1000 + i * 16
        if rom[at:at + 4] == b'TOC0':
            _magic, _cookie, toc_size, entry_size, entries = struct.unpack('>IIIHH', rom[at:at + 16])
            end = at + toc_size
            for k in range(entries):
                e = at + 16 + k * entry_size
                off, size = struct.unpack('>II', rom[e:e + 8])
                end = max(end, off + size)
            return end
    return None


class PayloadError(Exception):
    pass


def append(rom, blob, kind, kind_version=1):
    """The engine ROM `rom` (bytes) with `blob` appended as payload `kind`: (the ROM, a line saying what was done).
    Raises PayloadError when the engine ROM cannot take it. Shared with tools/make_cartridge.py."""
    kind_b = kind.encode('ascii')
    if not kind_b or len(kind_b) > 24:
        raise PayloadError('kind: 1 to 24 ASCII characters')
    if rom[:4] != b'\x80\x37\x12\x40':
        raise PayloadError('not a big-endian (.z64) N64 ROM')
    end = toc_end(rom)
    if end is None:
        raise PayloadError('no libdragon table of contents (TOC0): not an engine ROM')
    first = (end + SLOT - 1) & ~(SLOT - 1)
    place = (len(rom) + SLOT - 1) & ~(SLOT - 1)
    if not first <= place < first + SLOTS * SLOT:
        raise PayloadError(f'the blob would land at {place:#x}, outside the reader\'s window {first:#x}+{SLOTS} x 64 KB')
    if b'S64PAYLD' in rom[first:]:
        raise PayloadError('it already carries a payload (use the engine ROM, without game data)')
    head = b'S64PAYLD' + struct.pack('>IIII', 1, 64, len(blob), zlib.crc32(blob) & 0xFFFFFFFF)
    head += kind_b.ljust(24, b'\0') + struct.pack('>I', kind_version)
    head += struct.pack('>I', zlib.crc32(head) & 0xFFFFFFFF) + bytes(8)
    assert len(head) == 64
    out = bytearray(rom)
    out += bytes(place - len(out))
    out += head + blob
    out += bytes((-len(out)) % 512)
    what = (f'engine {len(rom):#x} bytes (TOC ends {end:#x}), {kind!r} v{kind_version} at {place:#x}, '
            f'{len(blob)} bytes, crc32 {zlib.crc32(blob) & 0xFFFFFFFF:08X}, ROM {len(out):#x} bytes')
    return bytes(out), what


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('engine')
    ap.add_argument('blob')
    ap.add_argument('kind')
    ap.add_argument('-o', '--out', required=True)
    ap.add_argument('--kind-version', type=int, default=1)
    a = ap.parse_args()

    if os.path.exists(a.out):
        sys.exit(f'{a.out} exists: pick a new name')
    try:
        out, what = append(open(a.engine, 'rb').read(), open(a.blob, 'rb').read(), a.kind, a.kind_version)
    except PayloadError as e:
        sys.exit(f'{a.engine}: {e}')
    with open(a.out, 'xb') as f:
        f.write(out)
    print(f'{a.out}: {what}')


if __name__ == '__main__':
    main()
