#!/usr/bin/env python3
"""Build the page that makes the N64 file from the player's ROM: web/page.html with its picture (web/lights.js,
web/valley.js) and its letters (web/letters.txt), this project's part (web/project.js, web/convert.js, web/licenses.txt) and
an engine ROM put into it, one HTML file that needs nothing else.

    python tools/build_page.py ENGINE.z64 OUT.html [--version TEXT]

ENGINE.z64 is <name>-engine.z64 from tools/build-n64.sh. It holds no game data, and one that does is refused.
"""
import argparse
import base64
import datetime
import html
import os
import re

WEB = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'web')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('engine')
    ap.add_argument('out')
    ap.add_argument('--version', default=datetime.date.today().isoformat(), help='shown at the foot (default: the date)')
    args = ap.parse_args()

    with open(args.engine, 'rb') as f:
        engine = f.read()
    if engine[:4] != bytes.fromhex('80371240'):
        ap.error(f'{args.engine} is not an N64 ROM (.z64)')
    if any(engine[at:at + 8] == b'S64PAYLD' for at in range(0, len(engine), 0x10000)):
        ap.error(f'{args.engine} holds game data; use the -engine.z64 beside it')

    def web(name):
        with open(os.path.join(WEB, name), encoding='utf-8') as f:
            return f.read()

    scripts = {name: web(name) for name in ('convert.js', 'valley.js', 'lights.js', 'project.js')}
    for script, text in scripts.items():
        if '</script' in text.lower():
            ap.error(f'web/{script} holds "</script", which would end the script early')
    name = re.search(r"name: '([^']+)'", scripts['project.js']).group(1)
    page = web('page.html')
    for mark, text in (('@VERSION@', args.version), ('@ENGINE@', base64.b64encode(engine).decode()),
                       ('@CONVERT@', scripts['convert.js']), ('@LETTERS@', web('letters.txt').split('\n\n', 1)[1]), ('@LIGHTS@', scripts['valley.js'] + '\n' + scripts['lights.js']),
                       ('@PROJECT@', scripts['project.js']), ('@NAME@', name),
                       ('@LICENSES@', html.escape(web('licenses.txt').strip()))):
        if page.count(mark) != 1:
            ap.error(f'web/page.html must hold {mark} once')
        page = page.replace(mark, text)
    with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(page)
    print(f'{args.out}: {os.path.getsize(args.out):,} bytes, engine {len(engine):,} bytes')


if __name__ == '__main__':
    main()
