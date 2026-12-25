#!/usr/bin/env bash
# List the symbols engine/ uses that neither engine/ nor platform/n64 defines, so they resolve into libdragon or
# newlib (run in WSL after a build):
#   tools/n64_symcheck.sh [objdir]        default ~/alttp64-build/n64/O2
# Each name is printed with the archive member that defines it in the linked ELF's map. C library names are
# expected; anything else is a name the engine shares with libdragon by accident (as dma_read, dma_write and
# cart_init did: platform/n64/Makefile renames those) and needs a look.
set -euo pipefail
OBJ="${1:-$HOME/alttp64-build/n64/O2}"
NM=/opt/libdragon/bin/mips64-elf-nm
MAP="$(ls -t "$OBJ"/*.map | head -1)"
TMP="$(mktemp -d)"
find "$OBJ/engine" -name '*.o' -print0 | xargs -0 "$NM" -u --format=just-symbols | sort -u > "$TMP/undef"
find "$OBJ/engine" "$OBJ/platform" -name '*.o' -print0 | xargs -0 "$NM" --defined-only --format=just-symbols | sort -u > "$TMP/def"
comm -23 "$TMP/undef" "$TMP/def" > "$TMP/outside"
# The map's "Archive member included to satisfy reference by file (symbol)" section names the member and symbol.
while read -r sym; do
    member="$(grep -B1 -E "\(${sym}\)\$" "$MAP" | head -1 | sed -E 's#.*/lib/##; s# .*##' || true)"
    printf '%-32s %s\n' "$sym" "${member:-?}"
done < "$TMP/outside"
rm -rf "$TMP"
