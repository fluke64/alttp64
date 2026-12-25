#!/usr/bin/env python3
"""List the call sites whose callee shares VR4300 instruction-cache lines with the code around the call.

The VR4300's instruction cache is 16 KB, direct-mapped, 32-byte lines: two pieces of code whose addresses agree
modulo 16 KB evict each other. A callee that overlaps the loop it is called from is fetched again on every call and
evicts its caller on the way. This lists, for every direct call (jal) in the ELF, whether the callee, or what it calls in turn down to --depth (tail calls by j
included), meets the caller's code within --window bytes of the call site, which stands in for the loop around it.

    python tools/icache-conflicts.py build/n64/<name>/<name>.elf [--only REGEX] [--window 384] [--depth 3]

Needs the libdragon toolchain in WSL (objdump, nm). --only keeps call sites whose caller or callee matches REGEX.
"""
import argparse
import re
import subprocess
import sys

CACHE = 16 * 1024
LINE = 32
TOOLS = "/opt/libdragon/bin/mips64-elf-"


def run(tool, *args):
    if sys.platform == "win32":
        cmd = ["wsl", "-d", "Ubuntu-24.04", "-e", TOOLS + tool, *args]
    else:
        cmd = [TOOLS + tool, *args]
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", check=True).stdout


def wsl_path(p):
    if sys.platform != "win32":
        return p
    p = p.replace("\\", "/")
    m = re.match(r"([A-Za-z]):/(.*)", p)
    return f"/mnt/{m.group(1).lower()}/{m.group(2)}" if m else p


def lines_of(start, size):
    """The cache line indexes a range of code occupies."""
    first, last = start // LINE, (start + max(size, 1) - 1) // LINE
    return {i % (CACHE // LINE) for i in range(first, last + 1)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("--only", help="regex on caller or callee name")
    ap.add_argument("--window", type=int, default=384, help="bytes each side of the call site taken as its loop")
    ap.add_argument("--depth", type=int, default=3, help="calls followed below the callee")
    a = ap.parse_args()
    elf = wsl_path(a.elf)

    funcs = {}
    for ln in run("nm", "-S", "-n", elf).splitlines():
        f = ln.split()
        if len(f) == 4 and f[2] in "tTwW":
            funcs[f[3]] = (int(f[0], 16) & 0xFFFFFFFF, int(f[1], 16))
    starts = sorted((v[0], v[1], k) for k, v in funcs.items())

    def owner(addr):
        lo, hi = 0, len(starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            s, n, name = starts[mid]
            if addr < s:
                hi = mid - 1
            elif addr >= s + n:
                lo = mid + 1
            else:
                return name
        return None

    only = re.compile(a.only) if a.only else None
    sites = []                  # (caller, site, callee) for jal
    calls = {}                  # function -> the functions it calls (jal, or j to another function's start)
    for ln in run("objdump", "-d", "--no-show-raw-insn", elf).splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+(jal|j)\s+[0-9a-f]+ <([^>+]+)>", ln)
        if not m:
            continue
        site, op, callee = int(m.group(1), 16), m.group(2), m.group(3)
        caller = owner(site)
        if caller is None or callee not in funcs or callee == caller:
            continue
        calls.setdefault(caller, set()).add(callee)
        if op == "jal":
            sites.append((caller, site, callee))

    def below(f, depth):
        """f and what it calls down to depth."""
        seen, edge = {f}, [f]
        for _ in range(depth):
            edge = [g for e in edge for g in calls.get(e, ()) if g not in seen]
            seen.update(edge)
        return seen

    rows = []
    for caller, site, callee in sites:
        tree = below(callee, a.depth) - {caller}
        if only and not (only.search(caller) or any(only.search(t) for t in tree)):
            continue
        cs, cn = funcs[caller]
        lo = max(cs, site - a.window)
        hi = min(cs + cn, site + a.window)
        near = lines_of(lo, hi - lo)
        for t in sorted(tree):
            shared = near & lines_of(*funcs[t])
            if shared:
                rows.append((caller, site, callee, t, len(shared)))

    rows.sort(key=lambda r: (-r[4], r[0]))
    for caller, site, callee, t, n in rows:
        ts = funcs[t][0]
        via = "" if t == callee else f" via {callee}"
        print(f"{caller:30s} at {site:08x} (cache {site % CACHE:04x})  reaches {t:28s} "
              f"(cache {ts % CACHE:04x}, {funcs[t][1]} B){via}: {n} lines shared")
    print(f"{len(rows)} call sites", file=sys.stderr)


if __name__ == "__main__":
    main()
