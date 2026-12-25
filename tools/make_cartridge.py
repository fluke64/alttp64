#!/usr/bin/env python3
"""Make the cartridge (A Link to the Past on the N64) from your own copy of the game.

    python make_cartridge.py ENGINE.z64 ROM OUT.z64

  ENGINE.z64  the engine ROM: the port without any game data (it boots to "the game data is missing")
  ROM         your "Legend of Zelda, The - A Link to the Past (USA)" ROM: the file (.sfc or .smc, with or without
              a copier header), a .zip holding it, or a folder to look in
  OUT.z64     the cartridge image to write

Nothing of the game is in the engine ROM or in this repository. The game data is made here, on your machine, by
zelda3's own asset tool (engine/assets, from snesrev/zelda3) from your ROM, and appended to the engine ROM in the
layout the engine reads (snes64/n64/payload.h): a DragonFS image holding zelda3_assets.dat and payload.cfg.

Needs Python 3.8 or later. zelda3's asset tool also needs the Pillow and PyYAML packages
(python -m pip install Pillow PyYAML); this script checks for them first.
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import append_payload  # noqa: E402  (tools/append_payload.py: the payload header, shared with the build)

ROM_SHA1 = '6D4F10A8B10E10DBE624CB23CF03B88BB8252973'   # the USA release, as zelda3's asset tool accepts it
ROM_SIZE = 0x100000
COPIER_HEADER = 0x200
PAYLOAD_KIND = 'zelda3'                                  # platform/n64/main.c's PAYLOAD_KIND and PAYLOAD_VERSION
PAYLOAD_VERSION = 1
# The game's settings, as tools/build-n64.sh writes them for a game build with its defaults.
GAME_CONFIG = ['mode=game', 'path=new', 'assets_crc={crc}', 'renderer=s64', 'dsp=rspv']


class CartridgeError(Exception):
    pass


# ---- the ROM ----

def right_size(n):
    return n in (ROM_SIZE, ROM_SIZE + COPIER_HEADER)


def rom_from_bytes(data):
    """The ROM without a copier header if it has the size of one; None if it is not the right size."""
    if len(data) == ROM_SIZE + COPIER_HEADER:
        data = data[COPIER_HEADER:]
    return data if len(data) == ROM_SIZE else None


def check_rom(data, where):
    rom = rom_from_bytes(data)
    if rom is None:
        raise CartridgeError(f'{where}: {len(data):,} bytes; A Link to the Past (USA) is {ROM_SIZE:,} '
                             f'({ROM_SIZE + COPIER_HEADER:,} with a copier header)')
    sha1 = hashlib.sha1(rom).hexdigest().upper()
    if sha1 != ROM_SHA1:
        raise CartridgeError(f'{where}: SHA-1 {sha1}, not the USA release ({ROM_SHA1}). Other releases and '
                             f'translations are not supported, nor patched or hacked ROMs')
    return rom


def candidates_in_zip(path):
    with zipfile.ZipFile(path) as z:
        for info in z.infolist():
            if not info.is_dir() and right_size(info.file_size):
                yield f'{path} : {info.filename}', z.read(info)


def find_rom(arg):
    """Your ROM from a file, a zip or a folder (its files, and zips in it, one level deep): (bytes, where)."""
    if os.path.isdir(arg):
        tried = []
        for name in sorted(os.listdir(arg)):
            path = os.path.join(arg, name)
            if not os.path.isfile(path):
                continue
            size = os.path.getsize(path)
            found = []
            if zipfile.is_zipfile(path):
                found = list(candidates_in_zip(path))
            elif right_size(size):
                found = [(path, open(path, 'rb').read())]
            for where, data in found:
                try:
                    return check_rom(data, where), where
                except CartridgeError as e:
                    tried.append(str(e))
        detail = ''.join(f'\n  {t}' for t in tried) or ' (no file of the right size)'
        raise CartridgeError(f'{arg}: no A Link to the Past (USA) ROM found{detail}')
    if not os.path.isfile(arg):
        raise CartridgeError(f'{arg}: no such file or folder')
    if zipfile.is_zipfile(arg):
        tried = []
        for where, data in candidates_in_zip(arg):
            try:
                return check_rom(data, where), where
            except CartridgeError as e:
                tried.append(str(e))
        detail = ''.join(f'\n  {t}' for t in tried) or ' (no file of the right size in it)'
        raise CartridgeError(f'{arg}: no A Link to the Past (USA) ROM in the zip{detail}')
    return check_rom(open(arg, 'rb').read(), arg), arg


# ---- the game data ----

def check_packages():
    missing = []
    for module, package in (('PIL', 'Pillow'), ('yaml', 'PyYAML')):
        try:
            __import__(module)
        except ImportError:
            missing.append(package)
    if missing:
        raise CartridgeError(f'zelda3\'s asset tool needs {" and ".join(missing)}: '
                             f'{sys.executable} -m pip install {" ".join(missing)}')


def make_assets(rom, tool_dir, work):
    """zelda3_assets.dat from the ROM, by zelda3's asset tool, run on a copy of it in `work` (it writes beside
    itself: the extracted graphics and tables in its own folder, the asset file in the folder above)."""
    if not os.path.isfile(os.path.join(tool_dir, 'restool.py')):
        raise CartridgeError(f'{tool_dir}: zelda3\'s asset tool (restool.py) is not there (--asset-tool)')
    tool = os.path.join(work, 'assets')
    shutil.copytree(tool_dir, tool, ignore=shutil.ignore_patterns('__pycache__', '*.pyc', '*.sfc', '*.smc'))
    other = os.path.join(tool_dir, '..', 'other')       # it also reads ../other/3x5_font.png (zelda3's own font)
    if os.path.isdir(other):
        shutil.copytree(other, os.path.join(work, 'other'))
    rom_path = os.path.join(work, 'zelda3.sfc')
    with open(rom_path, 'wb') as f:
        f.write(rom)
    run = subprocess.run([sys.executable, os.path.join(tool, 'restool.py'), '--extract-from-rom', '-r', rom_path],
                         cwd=tool, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    out = os.path.join(work, 'zelda3_assets.dat')
    if run.returncode != 0 or not os.path.isfile(out):
        tail = '\n'.join(run.stdout.strip().splitlines()[-15:])
        raise CartridgeError(f'zelda3\'s asset tool failed (exit {run.returncode}):\n{tail}')
    return open(out, 'rb').read()


# ---- the DragonFS image (libdragon's mkdfs, tools/mkdfs/mkdfs.c, written here so no libdragon is needed) ----

def dragonfs(files):
    """A DragonFS 2.1 image of `files` (name -> bytes) in one folder, byte for byte as mkdfs makes it."""
    img = bytearray()

    def alloc(size):
        at = len(img)
        img.extend(bytes(size + (size & 1)))
        return at

    def entry(name):                        # struct directory_entry: next, flags, file pointer, then the name
        return alloc(12 + len(name.encode()) + 1)

    root = alloc(12 + len('DragonFS 2.1') + 1)
    img[root + 12:root + 24] = b'DragonFS 2.1'
    struct.pack_into('>I', img, root + 4, 0xFFFFFFFF)            # ROOT_FLAGS
    listed = []
    prev = 0
    for name in sorted(files):              # mkdfs sorts the folder's paths with strcmp
        data, nb = files[name], name.encode()
        e = entry(name)
        img[e + 12:e + 12 + len(nb)] = nb
        at = alloc(len(data))
        img[at:at + len(data)] = data
        struct.pack_into('>II', img, e + 4, len(data) & 0x0FFFFFFF, at)     # FLAGS_FILE << 28 | size, pointer
        if prev:
            struct.pack_into('>I', img, prev, e)
        prev = e
        h = 0
        for c in nb:                        # prime_hash, 31, on the path's bytes as signed chars
            h = (h * 31 + (c - 256 if c >= 128 else c)) & 0xFFFFFFFF
        listed.append((h, name, at, len(data)))
    listed.sort(key=lambda t: t[0])         # the lookup table in hash order
    size = 8 + 16 * len(listed)
    lookup = alloc(size)
    struct.pack_into('>I', img, root, size)                     # the root's next: the lookup table's size
    struct.pack_into('>I', img, root + 8, lookup)               # and its pointer: the table
    paths = alloc(sum(len(n.encode()) + 1 + ((len(n.encode()) + 1) & 1) for _, n, _, _ in listed))
    struct.pack_into('>II', img, lookup, len(listed), paths)
    ofs = 0
    for i, (h, name, at, n) in enumerate(listed):
        nb = name.encode() + b'\0'
        struct.pack_into('>IIII', img, lookup + 8 + 16 * i, h, len(nb) << 20 | ofs, at, n)
        img[paths + ofs:paths + ofs + len(nb)] = nb
        ofs += len(nb) + (len(nb) & 1)
    return bytes(img)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('engine', help='the engine ROM (no game data)')
    ap.add_argument('rom', help='your ROM: a file, a zip, or a folder to look in')
    ap.add_argument('out', help='the cartridge image to write')
    ap.add_argument('--force', action='store_true', help='replace OUT if it exists')
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument('--asset-tool', default=os.path.join(here, '..', 'engine', 'assets'),
                    help='zelda3\'s asset tool folder (default: engine/assets beside this script\'s folder)')
    ap.add_argument('--keep', metavar='DIR', help='also write the game data (zelda3_assets.dat, payload.cfg) here')
    a = ap.parse_args()
    try:
        if sys.version_info < (3, 8):
            raise CartridgeError('Python 3.8 or later is needed')
        if os.path.exists(a.out) and not a.force:
            raise CartridgeError(f'{a.out} exists (--force to replace it)')
        engine = open(a.engine, 'rb').read() if os.path.isfile(a.engine) else None
        if engine is None:
            raise CartridgeError(f'{a.engine}: no such file')
        if engine[:4] != b'\x80\x37\x12\x40' or append_payload.toc_end(engine) is None:
            raise CartridgeError(f'{a.engine}: not an engine ROM (a libdragon .z64 with its table of contents)')
        try:
            append_payload.append(engine, b'', PAYLOAD_KIND, PAYLOAD_VERSION)    # can it take a payload at all?
        except append_payload.PayloadError as e:
            raise CartridgeError(f'{a.engine}: {e}')
        rom, where = find_rom(a.rom)
        print(f'your ROM: {where} (A Link to the Past, USA)')
        check_packages()
        with tempfile.TemporaryDirectory(prefix='alttp64-cart-') as work:
            print('making the game data with zelda3\'s asset tool (a minute or two)...')
            assets = make_assets(rom, os.path.abspath(a.asset_tool), work)
        crc = zlib.crc32(assets) & 0xFFFFFFFF
        cfg = ('\n'.join(GAME_CONFIG).format(crc=f'{crc:08x}') + '\n').encode()
        image = dragonfs({'zelda3_assets.dat': assets, 'payload.cfg': cfg})
        try:
            cart, what = append_payload.append(engine, image, PAYLOAD_KIND, PAYLOAD_VERSION)
        except append_payload.PayloadError as e:
            raise CartridgeError(f'{a.engine}: {e}')
        if a.keep:
            os.makedirs(a.keep, exist_ok=True)
            with open(os.path.join(a.keep, 'zelda3_assets.dat'), 'wb') as f:
                f.write(assets)
            with open(os.path.join(a.keep, 'payload.cfg'), 'wb') as f:
                f.write(cfg)
        with open(a.out, 'wb' if a.force else 'xb') as f:
            f.write(cart)
    except CartridgeError as e:
        sys.exit(f'make_cartridge: {e}')
    print(f'game data: zelda3_assets.dat {len(assets):,} bytes (crc32 {crc:08x})')
    print(f'wrote {a.out}: {what}')
    print('Keep it to yourself: it holds data made from your ROM.')


if __name__ == '__main__':
    main()
