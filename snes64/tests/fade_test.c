/*
 * The master brightness after drawing (snes64/render/fade.h), on the PC:
 *   1. the reference's table (zelda3 snes/ppu.c, PpuBeginDrawing: brightnessMult[i] = ((i << 3) | (i >> 2)) *
 *      brightness / 15) against s64_fade8, every channel value and level;
 *   2. the RSP's arithmetic (rsp_fade.S: v = (c * 33) >> 2, o = (v * 4370 * L) >> 16 below 15, v at 15, o >> 3 for
 *      5 bits) against s64_fade8, every channel value and level, and the multiplier's fit in an unsigned lane;
 *   3. s64_fade_line on random lines, all four layouts, against s64_fade8 a pixel at a time, and the layouts'
 *      sizes (nothing written past the line).
 * A bug planted in s64_fade_line (-DPLANT=1..4) must be caught.
 *
 *   gcc -O2 -I snes64/render snes64/tests/fade_test.c snes64/render/fade.c -o /tmp/fade_test && /tmp/fade_test
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "fade.h"

#ifdef PLANT
/* The planted bugs, in a copy of s64_fade_line. */
static void fade_line_planted(const uint16_t *src, void *dst, int width, int level, int flags) {
    uint16_t *d16 = dst;
    uint32_t *d32 = dst;
    int step = (flags & S64_FADE_TWICE) ? 2 : 1;
    for (int x = 0; x < width; x++) {
        uint16_t p = src[x];
        int r = s64_fade8(p >> 11, level), g = s64_fade8((p >> 6) & 31, level), b = s64_fade8((p >> 1) & 31, level);
#if PLANT == 1
        g = ((((p >> 6) & 31) << 3) * level) / 15;                 /* the widening's c >> 2 dropped */
#elif PLANT == 2
        { int t = r; r = b; b = t; }                               /* channels swapped */
#elif PLANT == 3
        if (x == width - 1) continue;                              /* the last pixel skipped */
#endif
        if (flags & S64_FADE_32) {
            uint32_t q = (uint32_t)r << 24 | (uint32_t)g << 16 | (uint32_t)b << 8 | 0xFF;
            for (int k = 0; k < step; k++)
                d32[x * step + k] = q;
        } else {
#if PLANT == 4
            uint16_t q = level == 15 ? p : (uint16_t)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1);   /* 15: as it is */
#else
            uint16_t q = (uint16_t)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1);
#endif
            for (int k = 0; k < step; k++)
                d16[x * step + k] = q;
        }
    }
}
#define FADE_LINE fade_line_planted
#else
#define FADE_LINE s64_fade_line
#endif

static uint64_t sRng = 0x243F6A8885A308D3ull;
static uint32_t rnd(void) {
    sRng ^= sRng << 13;
    sRng ^= sRng >> 7;
    sRng ^= sRng << 17;
    return (uint32_t)(sRng >> 16);
}

int main(void) {
    int bad = 0;
    /* 1 and 2: every channel value at every level */
    for (int level = 0; level <= 15; level++) {
        uint8_t mult[32];
        for (int i = 0; i < 32; i++)
            mult[i] = (uint8_t)(((i << 3) | (i >> 2)) * level / 15);
        if (4370u * (unsigned)level > 0xFFFFu && level < 15) {
            printf("multiplier for level %d does not fit 16 bits\n", level);
            bad++;
        }
        for (int c = 0; c < 32; c++) {
            int want = mult[c];
            if (s64_fade8(c, level) != want) {
                printf("s64_fade8(%d, %d) = %d, the reference's table %d\n", c, level, s64_fade8(c, level), want);
                bad++;
            }
            int v = (c * 33) >> 2;
            if (v != ((c << 3) | (c >> 2))) {
                printf("widening of %d: %d\n", c, v);
                bad++;
            }
            int o = level == 15 ? v : (int)(((uint32_t)v * (4370u * (uint32_t)level)) >> 16);
            if (o != want || (o >> 3) != (want >> 3)) {
                printf("RSP arithmetic, c %d level %d: %d, want %d\n", c, level, o, want);
                bad++;
            }
            /* the 16-bit path: the widening from the channel in place, then 5 bits in one multiply */
            uint32_t m5 = (65536u * (uint32_t)level + 119u) / 120u;
            int vr = (int)((((uint32_t)c << 11) * 264u) >> 16), vg = (int)((((uint32_t)c << 6) * 8448u) >> 16);
            int vb = (int)((((uint32_t)c << 1) * 33u) >> 3);
            int o5 = (int)(((uint32_t)v * m5) >> 16);
            if (vr != v || vg != v || vb != v || m5 > 0xFFFFu || o5 != (want >> 3)) {
                printf("RSP 16-bit path, c %d level %d: widened %d %d %d, 5 bits %d (multiplier %u), want %d\n",
                       c, level, vr, vg, vb, o5, m5, want >> 3);
                bad++;
            }
        }
    }
    /* 3: random lines, all layouts */
    enum { W = 256 };
    static uint16_t src[W];
    static uint32_t out[2 * W + 8], want[2 * W + 8];
    int lines = 0;
    for (int t = 0; t < 20000; t++) {
        int level = (int)(rnd() % 16), flags = (int)(rnd() % 4), width = (rnd() % 4) ? W : 8 * (1 + (int)(rnd() % 32));
        for (int x = 0; x < width; x++)
            src[x] = (uint16_t)rnd();
        memset(out, 0xA5, sizeof(out));
        memset(want, 0xA5, sizeof(want));
        FADE_LINE(src, out, width, level, flags);
        int step = (flags & S64_FADE_TWICE) ? 2 : 1;
        for (int x = 0; x < width; x++) {
            uint16_t p = src[x];
            int r = s64_fade8(p >> 11, level), g = s64_fade8((p >> 6) & 31, level), b = s64_fade8((p >> 1) & 31, level);
            for (int k = 0; k < step; k++) {
                if (flags & S64_FADE_32) {
                    want[x * step + k] = (uint32_t)r << 24 | (uint32_t)g << 16 | (uint32_t)b << 8 | 0xFF;
                } else {
                    uint16_t q = (uint16_t)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1);
                    ((uint16_t *)want)[x * step + k] = q;
                }
            }
        }
        if (memcmp(out, want, sizeof(out))) {
            if (bad < 10)
                printf("line %d (level %d, flags %d, width %d) differs\n", t, level, flags, width);
            bad++;
        }
        lines++;
    }
    printf("fade_test: %d lines, %s (%d failures)\n", lines, bad ? "FAILED" : "all identical", bad);
    return bad != 0;
}
