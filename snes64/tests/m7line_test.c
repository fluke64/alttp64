/*
 * Mode 7 lines (snes64/render/builder.c m7_line) against the per-pixel loop they replace, on random lines of every
 * kind the reference allows: any matrix (rotated or not), scroll and centre, M7SEL flips, outside clipped or not,
 * fill or not, any line number, over a random map and random tiles. The loop below is zelda3's whole-line
 * PpuDrawBackground_mode7 arithmetic as the builder had it before the unrotated paths.
 * Then m7_fast against m7_scaled, whose short path it is: the same op for every line it takes.
 *
 * Built and run on the PC (WSL):
 *   gcc -O2 -I snes64/render snes64/tests/m7line_test.c snes64/render/{plane,sprites,tiles,window,schedule}.c -o /tmp/m7line_test
 *   /tmp/m7line_test [lines]
 */
#include <stdio.h>
#include <stdlib.h>
#include "../render/builder.c"

static uint64_t sRng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) {
    sRng ^= sRng << 13;
    sRng ^= sRng >> 7;
    sRng ^= sRng << 17;
    return (uint32_t)(sRng >> 16);
}

/* The reference loop: one pixel at a time, two lookups. w columns from ox left of the SNES's screen, oy rows above it. */
static void ref_line(const s64_builder_t *bl, const s64_line_t *l, int line, int w, int ox, int oy, uint8_t *out) {
    line -= oy;
    int hs = s64_m7_13bit(l->m7hofs), vs = s64_m7_13bit(l->m7vofs);
    int xc = s64_m7_13bit((uint16_t)l->m7[4]), yc = s64_m7_13bit((uint16_t)l->m7[5]);
    int ch = hs - xc, cv = vs - yc;
    ch = (ch & 0x2000) ? (ch | ~1023) : (ch & 1023);
    cv = (cv & 0x2000) ? (cv | ~1023) : (cv & 1023);
    int a = l->m7[0], b = l->m7[1], c = l->m7[2], d = l->m7[3];
    uint32_t ry = (l->m7sel & 2) ? 255 - line : line;
    uint32_t sx = ((uint32_t)(a * ch) & ~63u) + (((uint32_t)b * ry) & ~63u) + ((uint32_t)(b * cv) & ~63u) +
                  (uint32_t)(xc * 256);
    uint32_t sy = ((uint32_t)(c * ch) & ~63u) + (((uint32_t)d * ry) & ~63u) + ((uint32_t)(d * cv) & ~63u) +
                  (uint32_t)(yc * 256);
    uint32_t outside = (l->m7sel & 0x80) ? 0x3ffffu : 0xffffffffu;
    bool fill = (l->m7sel & 0x40) != 0, xflip = (l->m7sel & 1) != 0;
    for (int x = 0; x < w; x++) {
        uint32_t rx = (uint32_t)(xflip ? 255 - (x - ox) : x - ox);
        uint32_t xpos = sx + (uint32_t)a * rx, ypos = sy + (uint32_t)c * rx;
        int tile;
        if ((xpos | ypos) > outside) {
            if (!fill) {
                out[x] = 0;
                continue;
            }
            tile = 0;
        } else {
            tile = bl->m7map[((ypos >> 11) & 0x7f) * 128 + ((xpos >> 11) & 0x7f)];
        }
        out[x] = bl->m7chr[tile * 64 + ((ypos >> 8) & 7) * 8 + ((xpos >> 8) & 7)];
    }
}

static int16_t pick16(void) {
    switch (rnd() % 6) {
    case 0: return (int16_t)rnd();                          /* anything */
    case 1: return (int16_t)(rnd() % 2048 - 1024);          /* small */
    case 2: return (int16_t)(256 + rnd() % 64 - 32);        /* about 1 */
    case 3: return (int16_t)(rnd() % 1024);                 /* the map's perspective: 0-4 */
    case 4: return 0;
    default: return (int16_t)(rnd() % 3 == 0 ? 0x7fff : rnd() % 3 == 0 ? -0x8000 : 1);
    }
}

/* Lines as the maps have them, and near misses: what m7_fast answers, m7_scaled does. */
static long fast_test(s64_builder_t *bl, long lines) {
    static uint8_t plane[S64_M7_MARGIN + 1024 * S64_M7_STRIDE + 64] __attribute__((aligned(16)));
    long bad = 0, taken = 0, shown = 0, left = 0, right = 0;
    bl->m7p = plane + S64_M7_MARGIN;
    bl->m7_only = true;
    m7_fast_t q = { .ok = true, .ty = -1 };
    s64_line_t l;
    memset(&l, 0, sizeof(l));
    l.m7sel = 0x80;
    for (long k = 0; k < lines; k++) {
        if (rnd() % 64 == 0) {                              /* a band: the scrolls and the centre hold over it, mostly */
            q = (m7_fast_t){ .ok = true, .ty = -1 };
            bool wide = rnd() & 1;
            int w = wide ? 320 : 256, ox = wide ? (int)(rnd() % 9) * 8 : 0, oy = wide ? (int)(rnd() % 17) : 0;
            bl->view = (s64_view_t){ (int16_t)w, 0, (int16_t)w, (int16_t)ox, (int16_t)(ox + 256), 0, 240, (int16_t)ox, (int16_t)oy };
            bl->row = w;
        }
        if (rnd() % 32 == 0) {
            l.m7[4] = (int16_t)(rnd() & 0x1fff);
            l.m7[5] = (int16_t)(rnd() & 0x1fff);
            l.m7hofs = (uint16_t)(rnd() & 0x1fff);
            l.m7vofs = (uint16_t)(rnd() & 0x1fff);
            if (rnd() % 4) {                                /* on the map */
                l.m7[4] &= 0x3ff, l.m7[5] &= 0x3ff;
                l.m7hofs = (uint16_t)((l.m7[4] - 128) & 0x1fff), l.m7vofs = (uint16_t)((l.m7[5] - 112) & 0x1fff);
            }
        }
        l.m7[0] = rnd() % 8 ? (int16_t)(1 + rnd() % 1024) : pick16();
        l.m7[3] = rnd() % 8 ? l.m7[0] : pick16();
        l.m7[1] = rnd() % 64 ? 0 : pick16();
        l.m7[2] = rnd() % 64 ? 0 : pick16();
        int line = 1 + (int)(rnd() % 239), xs[2] = { -1, -1 }, xb[2] = { -1, -1 };
        uint8_t home[320] __attribute__((aligned(16)));
        s64_op_t op[2];
        memset(op, 0, sizeof(op));
        if (!m7_fast(bl, &q, &l, line, &op[0], &xs[0], &xb[0]))
            continue;
        taken++;
        bool ok = m7_scaled(bl, &l, line, home, &op[1], &xs[1], &xb[1]);
        if (ok && xs[0] >= xb[0] && xs[1] >= xb[1])
            continue;
        shown++;
        left += xs[0] > 0;
        right += xb[0] < bl->row;
        /* and the texels it points at are decoded: the map's own */
        const uint8_t *t = op[0].scaled.texels;
        long at = (long)(t - bl->m7p), r = (at + S64_M7_MARGIN) / S64_M7_STRIDE, c0 = at - r * S64_M7_STRIDE;
        bool texels = true;
        for (int i = 0; ok && i < op[0].scaled.w; i++) {
            long c = c0 + i;
            uint8_t v = c < 0 ? 0 : bl->m7chr[bl->m7map[(r >> 3) * 128 + (c >> 3)] * 64 + (r & 7) * 8 + (c & 7)];
            texels &= t[i] == v;
        }
        if (!ok || !texels || xs[0] != xs[1] || xb[0] != xb[1] || memcmp(&op[0], &op[1], sizeof(op[0]))) {
            if (++bad <= 10)
                printf("fast %ld: a %d d %d line %d: %d-%d, %d-%d, w %d %d, s %d %d, texels %d\n", k, l.m7[0], l.m7[3], line, xs[0],
                       xb[0], xs[1], xb[1], op[0].scaled.w, op[1].scaled.w, op[0].scaled.s, op[1].scaled.s, texels);
        }
    }
    printf("m7_fast: %ld lines, %ld taken, %ld shown (%ld with the map's left edge, %ld its right), %ld differ\n", lines, taken, shown,
           left, right, bad);
    return bad;
}

int main(int argc, char **argv) {
    long lines = argc > 1 ? atol(argv[1]) : 2000000;
    static s64_builder_t bl;
    for (int i = 0; i < 128 * 128; i++) bl.m7map[i] = (uint8_t)rnd();
    for (int i = 0; i < 256 * 64; i++) bl.m7chr[i] = (uint8_t)rnd();
    long bad = 0, unrot = 0, clipped = 0, wides = 0;
    for (long k = 0; k < lines; k++) {
        s64_line_t l;
        memset(&l, 0, sizeof(l));
        l.m7[0] = pick16();
        l.m7[1] = rnd() % 3 ? 0 : pick16();
        l.m7[2] = rnd() % 4 ? 0 : pick16();                 /* mostly unrotated, as zelda3 */
        l.m7[3] = pick16();
        l.m7[4] = (int16_t)(rnd() & 0x1fff);
        l.m7[5] = (int16_t)(rnd() & 0x1fff);
        l.m7hofs = (uint16_t)(rnd() & 0x1fff);
        l.m7vofs = (uint16_t)(rnd() & 0x1fff);
        l.m7sel = (uint8_t)((rnd() % 4 ? 0x80 : 0) | (rnd() & 0x43));
        int line = 1 + (int)(rnd() % 239);
        uint8_t want[320], got[320];
        bool wide = rnd() & 1;                              /* the SNES's screen, or the wide view's */
        int w = wide ? 320 : 256, ox = wide ? (int)(rnd() % 65) : 0, oy = wide ? (int)(rnd() % 17) : 0;
        bl.view = (s64_view_t){ (int16_t)w, 0, (int16_t)w, (int16_t)ox, (int16_t)(ox + 256), 0, 240, (int16_t)ox, (int16_t)oy };
        bl.row = w;
        ref_line(&bl, &l, line, w, ox, oy, want);
        memset(got, 0xA5, sizeof(got));
        m7_line(&bl, &l, line, got);
        unrot += l.m7[2] == 0;
        clipped += (l.m7sel & 0x80) != 0;
        wides += wide;
        if (memcmp(want, got, (size_t)w)) {
            int x = 0;
            while (want[x] == got[x]) x++;
            if (++bad <= 10)
                printf("line %ld: a %d b %d c %d d %d sel %02x line %d, %d wide at %d,%d: x %d want %d got %d\n", k, l.m7[0],
                       l.m7[1], l.m7[2], l.m7[3], l.m7sel, line, w, ox, oy, x, want[x], got[x]);
        }
    }
    printf("m7line: %ld lines (%ld unrotated, %ld clipped, %ld of the wide view), %ld differ\n", lines, unrot, clipped, wides, bad);
    bad += fast_test(&bl, lines);
    return bad != 0;
}
