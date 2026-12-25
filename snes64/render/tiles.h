/*
 * SNES tile rows to CGRAM-index texels, eight at a time (planar to chunky through a table).
 *
 * A row of a 4bpp tile is four bitplane bytes; kSpread[b] spreads one byte to eight bytes, each 0 or 1, the
 * leftmost pixel (bit 7) in the most significant byte. Four lookups, shifted and ORed, give the eight colour
 * numbers (0-15); a mask of the non-zero ones then adds the palette base to those only, so colour 0 stays 0
 * (transparent). kSpreadRev is the same with the pixels in the other order, for horizontal flips.
 *
 * The result is stored as eight bytes in screen order. Rows must be 8-byte aligned.
 */
#ifndef SNES64_RENDER_TILES_H
#define SNES64_RENDER_TILES_H

#include <stdint.h>
#include <string.h>

extern const uint64_t s64_kSpread[256], s64_kSpreadRev[256];

static inline uint64_t s64_repeat8(unsigned v) { return (uint64_t)(v & 0xff) * 0x0101010101010101ull; }

/* Eight texels: planes p0..p3 (p2 = p3 = 0 for 2bpp), base the palette base added to non-zero colours
 * (s64_repeat8(base)). */
static inline uint64_t s64_row8(unsigned p0, unsigned p1, unsigned p2, unsigned p3, uint64_t base8, int hflip) {
    const uint64_t *t = hflip ? s64_kSpreadRev : s64_kSpread;
    uint64_t c = t[p0 & 0xff] | t[p1 & 0xff] << 1 | t[p2 & 0xff] << 2 | t[p3 & 0xff] << 3;
    uint64_t nz = (c | c >> 1 | c >> 2 | c >> 3) & 0x0101010101010101ull;  /* 1 in each non-zero byte */
    uint64_t mask = (nz << 8) - nz;                                         /* 0xFF in each non-zero byte */
    return c | (mask & base8);
}

/* Store eight texels in screen order (most significant byte first). */
static inline void s64_store8(uint8_t *dst, uint64_t v) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    *(uint64_t *)dst = v;
#else
    v = __builtin_bswap64(v);
    memcpy(dst, &v, 8);
#endif
}

#endif
