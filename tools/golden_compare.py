#!/usr/bin/env python3
"""Compare two sets of per-frame hash streams from platform/host/harness.

usage: golden_compare.py DIR PREFIX_A PREFIX_B [--columns state,frame24,frame15,audio]
  Compares DIR/PREFIX_A-rNN.txt with DIR/PREFIX_B-rNN.txt for NN = 01..13, e.g.
  golden_compare.py local/golden upstream-old upstream-new

For each replay and column it prints whether the streams match, and if not the first differing frame and how
many frames differ. Exit status 0 when everything compared matches.
"""
import argparse
import os
import sys

COLS = {'state': 1, 'frame24': 2, 'frame15': 3, 'audio': 4}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dir')
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--columns', default='state,frame24,frame15,audio')
    args = ap.parse_args()
    cols = args.columns.split(',')
    all_ok = True
    print('replay  frames  ' + '  '.join('%-24s' % c for c in cols))
    for n in range(1, 14):
        pa = os.path.join(args.dir, '%s-r%02d.txt' % (args.a, n))
        pb = os.path.join(args.dir, '%s-r%02d.txt' % (args.b, n))
        if not (os.path.exists(pa) and os.path.exists(pb)):
            print('%6d  missing %s' % (n, pa if not os.path.exists(pa) else pb))
            all_ok = False
            continue
        la = open(pa).read().split('\n')
        lb = open(pb).read().split('\n')
        la = [l.split() for l in la if l]
        lb = [l.split() for l in lb if l]
        res = []
        for c in cols:
            i = COLS[c]
            first, count = None, 0
            for fa, fb in zip(la, lb):
                if fa[i] != fb[i]:
                    count += 1
                    if first is None:
                        first = int(fa[0])
            if len(la) != len(lb):
                res.append('LENGTH %d vs %d' % (len(la), len(lb)))
                all_ok = False
            elif first is None:
                res.append('match')
            else:
                res.append('first %d, %d differ' % (first, count))
                all_ok = False
        print('%6d  %6d  ' % (n, len(la)) + '  '.join('%-24s' % r for r in res))
    print('ALL MATCH' if all_ok else 'DIFFERENCES FOUND')
    return 0 if all_ok else 1


if __name__ == '__main__':
    sys.exit(main())
