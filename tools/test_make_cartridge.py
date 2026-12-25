#!/usr/bin/env python3
"""Checks for tools/make_cartridge.py that need no ROM.

    python tools/test_make_cartridge.py [--mkdfs PATH]

  - files that are not the ROM are refused, with a message saying why: wrong size, wrong contents (with and without
    a copier header), a zip of them, a folder of them, a folder with nothing of the right size
  - its DragonFS image is byte for byte mkdfs's, for a few sets of files with odd sizes and odd name lengths, when
    libdragon's mkdfs is found ($N64_INST/bin/mkdfs, or --mkdfs); skipped otherwise
"""
import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_cartridge as mc  # noqa: E402


def refused(arg, want):
    try:
        mc.find_rom(arg)
    except mc.CartridgeError as e:
        if want not in str(e):
            return f'{arg}: refused, but the message lacks {want!r}: {e}'
        return None
    return f'{arg}: accepted'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--mkdfs', default=os.path.join(os.environ.get('N64_INST', '/opt/libdragon'), 'bin', 'mkdfs'))
    a = ap.parse_args()
    rng = random.Random(1)
    fails = []
    with tempfile.TemporaryDirectory(prefix='alttp64-cart-test-') as t:
        def write(name, data):
            p = os.path.join(t, name)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'wb') as f:
                f.write(data)
            return p

        big = rng.randbytes(mc.ROM_SIZE)
        cases = [
            (write('random.sfc', big), 'not the USA release'),
            (write('headered.smc', bytes(mc.COPIER_HEADER) + big), 'not the USA release'),
            (write('short.sfc', big[:1000]), 'bytes; A Link to the Past (USA) is'),
            (os.path.join(t, 'nothere.sfc'), 'no such file or folder'),
        ]
        z = os.path.join(t, 'zipped', 'game.zip')
        os.makedirs(os.path.dirname(z))
        with zipfile.ZipFile(z, 'w') as zf:
            zf.writestr('game.sfc', big)
            zf.writestr('readme.txt', b'hello')
        cases.append((z, 'not the USA release'))
        cases.append((os.path.dirname(z), 'not the USA release'))
        write('empty/notes.txt', b'nothing here')
        cases.append((os.path.join(t, 'empty'), 'no file of the right size'))
        for arg, want in cases:
            f = refused(arg, want)
            if f:
                fails.append(f)
        print(f'refusals: {len(cases) - len(fails)} of {len(cases)} as expected')

        if os.path.isfile(a.mkdfs):
            sets = [
                {'zelda3_assets.dat': rng.randbytes(68389), 'payload.cfg': b'mode=game\n'},
                {'a.bin': b'abc', 'bb': b'1234', 'ccc.dat': rng.randbytes(777), 'Zz': b'x'},
                {'one': b''},
            ]
            same = 0
            for k, files in enumerate(sets):
                d = os.path.join(t, f'dfs{k}')
                os.makedirs(d)
                for name, data in files.items():
                    write(f'dfs{k}/{name}', data)
                img = os.path.join(t, f'dfs{k}.dfs')
                subprocess.run([a.mkdfs, img, d], check=True, stdout=subprocess.DEVNULL)
                if open(img, 'rb').read() == mc.dragonfs(files):
                    same += 1
                else:
                    fails.append(f'DragonFS set {k}: differs from mkdfs')
            print(f'DragonFS images identical to mkdfs: {same} of {len(sets)}')
        else:
            print(f'DragonFS check skipped: no mkdfs at {a.mkdfs}')
    for f in fails:
        print('FAIL', f)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
