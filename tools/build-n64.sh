#!/usr/bin/env bash
# Build the console program (platform/n64) and, if local/ has it, give it its game data, on Linux or in WSL:
#
#   tools/build-n64.sh <name> [--replay N] [--path new|old] [--frames K] [--check N] [--show N] [--hashlines] [--drawall] [--drawfrom F]
#                             [--renderer ref|s64] [--dsp rspv|s64|job|split|plan|rsp|ref] [--dspwait] [--vmode N] [--vramcheck]
#                             [--vramwatch 0|1|2] [--tail now|late|overlap] [--pace 0|1] [--early 0|1] [--soundafter 0|1] [--pieces 0|1] [--soundlevel N] [--latepad 0|1] [--widefar 0|1] [--timing] [--trace N] [--tracefrom F] [--spikes US] [--sndlog F]
#                             [--play N] [--walk] [--soundkeep 0|1] [--opt -O2|-Os] [--clean]
#
# Output in build/n64/<name>/ (a name already used is refused: logs and addresses refer to a build's ELF and map):
#   <name>-engine.z64   the engine ROM alone, no game data: it boots to "the game data is missing"
#   <name>.z64          the engine ROM with its payload: the game, or with --replay the replay test; only made with
#                       local/assets/zelda3_assets.dat there (tools/build_assets.sh)
#   <name>.elf, .map    symbols for memory reads and crash addresses; build.log; stamp.txt
#
# The payload is a DragonFS image (zelda3_assets.dat, payload.cfg; for --replay also the replay file under
# saves/ref/ and golden.bin from local/golden/upstream-<path>-rNN.txt). It is built from local/ and lands only in
# build/: both are ignored.
#
# Objects are kept per optimisation level under ~/alttp64-build/n64/ (building on /mnt/c is slow); --clean starts
# that folder over (needed after a change to a Makefile's flags, which make does not track).
set -euo pipefail
usage() { sed -n '2,9p' "$0"; exit 2; }
[ $# -ge 1 ] || usage
NAME="$1"; shift
REPLAY=0; RPATH=new; FRAMES=0; CHECK=1; SHOW=1; HASHLINES=0; DRAWALL=0; DRAWFROM=0; OPT=-O2; CLEAN=0; RENDERER=s64; VMODE=; VRAMCHECK=0; VRAMWATCH=; TAIL=; PACE=; EARLY=; SOUNDAFTER=; PIECES=; SOUNDLEVEL=; LATEPAD=; WIDEFAR=; TRACE=; TRACEFROM=; WALK=; SPIKES=; SNDLOG=; TIMING=0; PLAY=0; SOUNDKEEP=; KEYS=
DSPWAIT=0
DSP=rspv    # the default; --dsp s64 for the CPU DSP
while [ $# -gt 0 ]; do
    case "$1" in
        --replay) REPLAY="$2"; shift 2 ;;
        --play) PLAY="$2"; shift 2 ;;       # the game plays reference replay N, unchecked (game.c)
        --keys) KEYS="$2"; shift 2 ;;       # the game: a script instead of the pad, lines "FROM TO BITS" (game.c)
        --soundkeep) SOUNDKEEP="$2"; shift 2 ;;
        --path) RPATH="$2"; shift 2 ;;
        --frames) FRAMES="$2"; shift 2 ;;
        --check) CHECK="$2"; shift 2 ;;
        --renderer) RENDERER="$2"; shift 2 ;;
        --dsp) DSP="$2"; shift 2 ;;
        --dspwait) DSPWAIT=1; shift ;;
        --vmode) VMODE="$2"; shift 2 ;;
        --vramcheck) VRAMCHECK=1; shift ;;
        --vramwatch) VRAMWATCH="$2"; shift 2 ;;
        --show) SHOW="$2"; shift 2 ;;
        --hashlines) HASHLINES=1; shift ;;
        --timing) TIMING=1; shift ;;
        --drawall) DRAWALL=1; shift ;;
        --drawfrom) DRAWFROM="$2"; shift 2 ;;
        --tail) TAIL="$2"; shift 2 ;;
        --pace) PACE="$2"; shift 2 ;;
        --trace) TRACE="$2"; shift 2 ;;
        --early) EARLY="$2"; shift 2 ;;
        --soundafter) SOUNDAFTER="$2"; shift 2 ;;
        --pieces) PIECES="$2"; shift 2 ;;
        --soundlevel) SOUNDLEVEL="$2"; shift 2 ;;
        --latepad) LATEPAD="$2"; shift 2 ;;
        --widefar) WIDEFAR="$2"; shift 2 ;;
        --tracefrom) TRACEFROM="$2"; shift 2 ;;
        --walk) WALK=1; shift ;;
        --spikes) SPIKES="$2"; shift 2 ;;
        --sndlog) SNDLOG="$2"; shift 2 ;;
        --opt) OPT="$2"; shift 2 ;;
        --clean) CLEAN=1; shift ;;
        *) usage ;;
    esac
done
case "$RPATH" in new|old) ;; *) echo "--path must be new or old"; exit 2 ;; esac

REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$REPO/build/n64/$NAME"
OBJ="$HOME/alttp64-build/n64/${OPT#-}"
if [ -e "$OUT" ]; then echo "build name $NAME is taken ($OUT): pick a new one"; exit 3; fi
ASSETS="$REPO/local/assets/zelda3_assets.dat"
if [ ! -f "$ASSETS" ] && [ "$REPLAY$PLAY" != 00 ]; then
    echo "a recorded run needs $ASSETS (tools/build_assets.sh)"; exit 2
fi

export N64_INST="${N64_INST:-/opt/libdragon}"
export PATH="$N64_INST/bin:$PATH"
[ "$CLEAN" = 1 ] && rm -rf "$OBJ"
mkdir -p "$OBJ" "$OUT"
STAMP="$(date +%s)"
rm -f "$OBJ/platform/n64/main.o"            # the stamp is compiled into main.o only
if ! make -j"$(nproc)" -C "$OBJ" -f "$REPO/platform/n64/Makefile" ROM="$NAME" STAMP="$STAMP" OPT="$OPT" \
        > "$OUT/build.log" 2>&1; then
    grep -E 'error|Error' "$OUT/build.log" | head -40 || tail -40 "$OUT/build.log"
    echo "BUILD FAILED: $OUT/build.log"
    exit 1
fi
cp "$OBJ/$NAME.z64" "$OUT/$NAME-engine.z64"
cp "$OBJ/$NAME.elf" "$OBJ/$NAME.map" "$OUT/"
echo "stamp=$STAMP opt=$OPT" > "$OUT/stamp.txt"
grep -E 'warning' "$OUT/build.log" | head -20 || true

if [ ! -f "$ASSETS" ]; then
    echo "built $OUT/$NAME-engine.z64 (the engine alone, no game data) stamp=$STAMP"
    exit 0
fi

# ---- the payload ----
P="$OBJ/payload-$NAME"
rm -rf "$P"; mkdir -p "$P"
cp "$ASSETS" "$P/zelda3_assets.dat"
CRC=$(python3 -c 'import sys, zlib; print("%08x" % (zlib.crc32(open(sys.argv[1], "rb").read()) & 0xffffffff))' "$ASSETS")
if [ "$REPLAY" != 0 ]; then
    shopt -s nullglob
    SAV=("$REPO/local/upstream/saves/ref/Chapter $REPLAY - "*.sav)
    [ ${#SAV[@]} = 1 ] || { echo "no reference replay $REPLAY"; exit 2; }
    mkdir -p "$P/saves/ref"
    cp "${SAV[0]}" "$P/saves/ref/"
    python3 "$REPO/tools/pack_golden.py" "$REPO/local/golden/upstream-$RPATH-r$(printf %02d "$REPLAY").txt" "$P/golden.bin"
    MODE=replay
else
    MODE=game
    if [ -n "$KEYS" ]; then cp "$KEYS" "$P/keys.txt"; fi
    if [ "$PLAY" != 0 ]; then
        shopt -s nullglob
        SAV=("$REPO/local/upstream/saves/ref/Chapter $PLAY - "*.sav)
        [ ${#SAV[@]} = 1 ] || { echo "no reference replay $PLAY"; exit 2; }
        mkdir -p "$P/saves/ref"
        cp "${SAV[0]}" "$P/saves/ref/"
    fi
fi
{
    echo "mode=$MODE"
    echo "path=$RPATH"
    echo "assets_crc=$CRC"
    echo "renderer=$RENDERER"
    echo "dsp=$DSP"             # rspv (default): the voices and echo on the RSP; s64: snes64/audio's DSP on the CPU; job: the same, a frame at a time; ref: zelda3's (platform/dsp_glue.c)
    if [ "$DSPWAIT" = 1 ]; then echo "dspwait=1"; fi    # rsp: the CPU waits for the RSP's half at once (stage A)
    if [ -n "$VRAMWATCH" ]; then echo "vramwatch=$VRAMWATCH"; fi    # 0 none, 1 the watch (default), 2 its allocation only
    if [ -n "$TAIL" ]; then echo "tail=$TAIL"; fi    # s64: now, late (default: the tail after the next frame's sound), overlap (the RSP's passes behind the next frame's layers)
    if [ -n "$LATEPAD" ]; then echo "latepad=$LATEPAD"; fi    # 1 (default): the pad read at the next frame's start (one frame less); 0 as zelda3
    if [ -n "$WIDEFAR" ]; then echo "widefar=$WIDEFAR"; fi    # a recorded run in the wide view: 0 enemies wake where they did when it was recorded
    if [ -n "$SOUNDLEVEL" ]; then echo "soundlevel=$SOUNDLEVEL"; fi    # the game: samples queued when a frame's slice is made
    if [ -n "$PIECES" ]; then echo "pieces=$PIECES"; fi    # s64: 1 (default) colour math and the RDP's doubling in pieces of 32 lines
    if [ -n "$SOUNDAFTER" ]; then echo "soundafter=$SOUNDAFTER"; fi    # s64: 1 (default) the sound after the hand-over, the tail behind it
    if [ -n "$EARLY" ]; then echo "early=$EARLY"; fi    # s64: 1 (default) shows a frame from the interrupt that says it is drawn
    if [ -n "$TRACE" ]; then echo "trace=$TRACE"; fi    # s64, the game: trace this many frames (frametrace.h), dumped over the link
    if [ -n "$TRACEFROM" ]; then echo "tracefrom=$TRACEFROM"; fi
    if [ -n "$WALK" ]; then echo "walk=1"; fi    # s64, the game: each frame's movement and what was late (game.c, walk_log)
    if [ -n "$SNDLOG" ]; then echo "sndlog=$SNDLOG"; fi    # replay: from frame F, each frame's sound made and collected (@S lines)
    if [ -n "$SPIKES" ]; then echo "spikes=$SPIKES"; fi    # replay, s64: log each drawn frame whose CPU work passes this many us
    if [ -n "$PACE" ]; then echo "pace=$PACE"; fi    # s64: 1 (default) starts each frame at a retrace, none waiting to go up; 0 lets the loop run on
    if [ "$MODE" = replay ]; then
        echo "replay=$REPLAY"; echo "frames=$FRAMES"; echo "check=$CHECK"; echo "show=$SHOW"; echo "hashlines=$HASHLINES"; echo "timing=$TIMING"
        if [ "$VRAMCHECK" = 1 ]; then echo "vramcheck=1"; fi    # s64: test the video RAM write watch (replay.c)
        if [ "$DRAWALL" = 1 ]; then echo "drawall=1"; fi        # s64: every frame drawn, every CHECKth checked
        if [ "$DRAWFROM" != 0 ]; then echo "drawfrom=$DRAWFROM"; fi  # drawn and checked only from this frame
    fi
    if [ "$PLAY" != 0 ]; then echo "replay=$PLAY"; echo "frames=$FRAMES"; fi
    if [ -n "$KEYS" ]; then echo "keys=1"; fi
    if [ -n "$SOUNDKEEP" ]; then echo "soundkeep=$SOUNDKEEP"; fi    # the game: 1 (default) makes up the sound a slow frame missed
    if [ -n "$VMODE" ]; then
        echo "vmode=$VMODE"      # the display mode to start in (else the options' for the game, the replay test's 0)
    fi
} > "$P/payload.cfg"
mkdfs "$OBJ/payload-$NAME.dfs" "$P" > /dev/null
python3 "$REPO/tools/append_payload.py" "$OUT/$NAME-engine.z64" "$OBJ/payload-$NAME.dfs" zelda3 -o "$OUT/$NAME.z64"
cp "$P/payload.cfg" "$OUT/payload.cfg"
echo "built $OUT/$NAME.z64 ($MODE) stamp=$STAMP"
