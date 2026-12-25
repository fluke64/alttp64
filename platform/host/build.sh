#!/bin/bash
# Build the harness in WSL. Arguments go to make, e.g.: build.sh VARIANT=engine, build.sh SAN=1, build.sh CENSUS=1,
# build.sh VARIANT=engine BE=1. Compiler command lines are left out of the output; warnings and errors stay.
set -e
cd "$(dirname "$0")"
make -j"$(nproc)" "$@" 2>&1 | grep -v -E '^(gcc|\S*mips64-elf-gcc|mips-linux-gnu-as) ' || true
test "${PIPESTATUS[0]}" -eq 0
