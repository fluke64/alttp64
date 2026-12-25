#!/bin/bash
# Build and run platform/host/dsp_fuzz.c (the shared DSP against zelda3's on random register streams), on x86 and,
# with "be", on big-endian MIPS under qemu. Run in WSL:
#   dsp_fuzz.sh [TRIALS] [SEED] [be]
set -e
cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
OUT="$HOME/alttp64-build/host/dsp-fuzz"; mkdir -p "$OUT"
SRCS=("$ROOT/engine/snes/dsp.c" "$ROOT/snes64/audio/s64dsp.c" "$ROOT/platform/dsp_convert.c" dsp_fuzz.c)
INC=(-I "$ROOT/engine" -I "$ROOT/platform" -I shim)
gcc -O2 -g -std=gnu17 -w "${INC[@]}" "${SRCS[@]}" -o "$OUT/dsp_fuzz"
"$OUT/dsp_fuzz" "${1:-2000}" "${2:-1}"
if [ "${3:-}" = be ]; then
  N64_INST="${N64_INST:-/opt/libdragon}"
  CC="$N64_INST/bin/mips64-elf-gcc"
  ARCH=(-EB -mabi=32 -march=mips2 -mtune=vr4300 -mno-abicalls -fno-pic -G0 -std=gnu17
        -nostdinc -isystem "$("$CC" -print-file-name=include)" -isystem /usr/mips-linux-gnu/include)
  objs=()
  for s in "${SRCS[@]}"; do
    o="$OUT/be-$(basename "${s%.c}")"
    "$CC" -S -O2 -w "${ARCH[@]}" "${INC[@]}" "$s" -o "$o.s"
    mips-linux-gnu-as -EB -mabi=32 -march=mips2 -mno-shared "$o.s" -o "$o.o"
    objs+=("$o.o")
  done
  mips-linux-gnu-gcc -static "${objs[@]}" -o "$OUT/dsp_fuzz-be" 2>&1 | grep -v 'linking abicalls files with non-abicalls' || true
  qemu-mips "$OUT/dsp_fuzz-be" "${1:-2000}" "${2:-1}"
fi
