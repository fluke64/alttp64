#!/usr/bin/env python3
"""Pack a golden hash stream from platform/host/harness for the console's replay test (platform/n64/replay.c).

    pack_golden.py local/golden/upstream-new-r01.txt OUT.bin

Input lines: "frame state frame24 frame15 audio bri" (hex hashes, bri one of 0-f or X).
Output: "S64GOLD1", u32 frames, u32 record bytes (40), then per frame u64 state, frame24, frame15, audio, the
brightness character, 7 zero bytes; all big-endian. The output is derived from the game and belongs in local/ or
build/, never in the repository.
"""
import struct
import sys

REC = 40


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    recs = []
    for n, line in enumerate(open(src)):
        f = line.split()
        if int(f[0]) != n:
            sys.exit(f'{src}: line {n + 1} is frame {f[0]}, expected {n}')
        bri = f[5].encode('ascii')
        assert len(bri) == 1
        recs.append(struct.pack('>QQQQ', *(int(x, 16) for x in f[1:5])) + bri + bytes(7))
    with open(out, 'wb') as o:
        o.write(b'S64GOLD1' + struct.pack('>II', len(recs), REC))
        o.writelines(recs)
    print(f'{out}: {len(recs)} frames')


if __name__ == '__main__':
    main()
