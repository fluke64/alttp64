"""Read a frame trace (snes64/n64/frametrace.h: the "@R" and "@V" lines of a console or ares log) and say, for each
frame that missed its retrace, which stage was last.

    python tools/frame-trace.py <log> [--show N]

A frame is late when it goes up more than one retrace after the frame before it. Its deadline is the retrace one
after the frame before went up; the cause is read off the stage that crossed it:
  cpu      drawn in time but shown only when the loop came back to it (after the next frame's logic and build)
  build    its layers handed to the RDP after the deadline
  tailq    its tail (colour math, fade pass, doubling) queued too late to end in time
  layers   the RSP passed the fence after the deadline: the RDP's layers, or the RSP's work before the fence
  rsp      the RSP's colour math or fade pass ended after it
  rdp-end  the doubling (or the SYNC_FULL after the passes) ended after it
  show     it was finished in time but shown after the deadline
"""
import re
import statistics
import sys

STAGES = ['draw', 'queued', 'tailq', 'layers', 'passes', 'drawn', 'finwait', 'finished', 'shown', 'up']
CPU = ['logic', 'ppu', 'built', 'waited', 'decoded', 'fb']      # the CPU's marks before the hand-over (newer dumps)


def parse(path):
    frames, vi = [], []
    with open(path, encoding='utf-8', errors='replace', newline='') as f:
        for line in f:
            i = line.find('@R ')
            if i >= 0:
                parts = line[i + 3:].split()
                if len(parts) < 12 or not parts[0].isdigit():
                    continue
                n, top = int(parts[0]), int(parts[1])
                bar = parts.index('|') if '|' in parts else len(parts)
                names = (CPU if bar - 2 == len(CPU) + len(STAGES) else []) + STAGES
                rel = [None if p == '-' else int(p) for p in parts[2:bar]]
                fr = {'n': n, 'top': top}
                for s in CPU:
                    fr[s] = None
                for s, v in zip(names, rel):
                    fr[s] = None if v is None else top + v      # absolute us from the window's first top
                fr['dpbusy'] = int(parts[bar + 1]) if bar + 1 < len(parts) else 0
                frames.append(fr)
                continue
            i = line.find('@V')
            if i >= 0:
                vi += [int(p) for p in line[i + 2:].split() if p.isdigit()]
    return frames, vi


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    show = int(sys.argv[sys.argv.index('--show') + 1]) if '--show' in sys.argv else 12
    frames, vi = parse(sys.argv[1])
    if not frames:
        sys.exit('no @R lines')
    period = statistics.median(b - a for a, b in zip(vi, vi[1:])) if len(vi) > 1 else 16715
    up = [f for f in frames if f['up'] is not None]
    lags = sorted(f['up'] - f['top'] for f in up)
    late, causes = [], {}
    for prev, f in zip(up, up[1:]):
        gap = round((f['up'] - prev['up']) / period)
        if gap <= 1:
            f['late'] = 0
            continue
        f['late'] = gap - 1
        dl = prev['up'] + period - 1500        # shown by then: up at the deadline retrace (1.5 ms margin)
        g = lambda s: f[s] if f[s] is not None else -1
        tail = g('drawn') - g('layers') if g('layers') >= 0 else 0      # the tail's own time: passes and doubling
        if g('shown') > g('drawn') + 1000 and g('shown') > dl:
            cause = 'cpu'           # drawn, but shown only when the loop came back to it
        elif g('queued') > dl:
            cause = 'build'         # its layers handed over after the deadline
        elif g('tailq') >= 0 and g('tailq') + tail > dl:
            cause = 'tailq'         # its tail queued too late to end in time (late: behind the next frame's sound)
        elif g('layers') > dl:
            cause = 'layers'
        elif g('passes') > dl:
            cause = 'rsp'
        elif g('drawn') > dl:
            cause = 'rdp-end'
        else:
            cause = 'show'
        f['cause'] = cause
        causes[cause] = causes.get(cause, 0) + f['late']
        late.append(f)
    missed = sum(f['late'] for f in late)
    print(f"{sys.argv[1]}: frames {frames[0]['n']}..{frames[-1]['n']}, {len(up)} put up, retrace {period / 1000:.2f} ms")
    print(f"  pad to picture: median {lags[len(lags) // 2] / 1000:.1f} ms, worst {lags[-1] / 1000:.1f}")
    print(f"  retraces missed {missed} ({missed / max(1, len(up)) * 100:.2f}% of frames), by the stage last: "
          + ', '.join(f'{k} {v}' for k, v in sorted(causes.items(), key=lambda kv: -kv[1])))

    def span(f, a, b):
        return None if f[a] is None or f[b] is None else f[b] - f[a]

    def avg(fs, a, b):
        v = [span(f, a, b) for f in fs if span(f, a, b) is not None]
        return f"{statistics.mean(v) / 1000:5.2f}" if v else "    -"
    ok = [f for f in up if not f.get('late')]
    print('  stage spans, ms (on time / late):')
    if any(f.get('logic') is not None for f in up):
        for a, b, what in [('top', 'logic', 'logic'), ('logic', 'ppu', 'PPU pass and line capture'),
                           ('ppu', 'built', 'build (sync, sprites, bands)'), ('built', 'waited', 'wait: the layers before'),
                           ('waited', 'decoded', 'cells after the wait'), ('decoded', 'fb', 'wait: a framebuffer'),
                           ('fb', 'draw', 'fb to draw')]:
            print(f"    {what:34} {avg(ok, a, b)} / {avg(late, a, b)}")
    for a, b, what in [('top', 'draw', 'logic, sound, build (top to draw)'), ('draw', 'queued', 'the draw call'),
                       ('queued', 'layers', 'queued to layers drawn'), ('layers', 'passes', 'the RSP passes'),
                       ('passes', 'drawn', 'passes to drawn (doubling)'), ('layers', 'drawn', 'layers to drawn'),
                       ('top', 'finwait', 'top to the finish wait'), ('finwait', 'finished', 'the finish wait'),
                       ('finished', 'shown', 'finished to shown'), ('top', 'up', 'top to up')]:
        print(f"    {what:34} {avg(ok, a, b)} / {avg(late, a, b)}")
    print(f'  the first {show} late frames (ms from the frame\'s top; deadline: the retrace it should have gone up at):')
    print('    frame  missed cause     ' + ' '.join(f'{s:>7}' for s in STAGES) + '  deadline')
    byn = {f['n']: f for f in up}
    for f in late[:show]:
        prev = byn.get(f['n'] - 1)
        dl = (prev['up'] + period - f['top']) / 1000 if prev else 0
        cells = ' '.join(f"{(f[s] - f['top']) / 1000:7.2f}" if f[s] is not None else '      -' for s in STAGES)
        print(f"    {f['n']:6} {f['late']:6} {f['cause']:9} {cells}  {dl:7.2f}")


main()
