/*
 * Mode 7's plane (snes64/render/builder.c, m7p_*) against the reference: random frames of mode 7 lines built by
 * s64_build_frame and s64_build_finish as the console builds them (planes kept, decoding deferred), each line as its
 * ops draw it (S64_OP_SCALED by the PC raster's formula, the lines made on the CPU as their image ops) compared with
 * the reference line over the frame's video RAM. What the 13 replays never do, the test does often:
 *   - steps that are not multiples of 8, so a scaled line starts up to 7 columns early and reads texels beyond its
 *     row's ends (the plane's margins, up to 32; more falls back to the gather);
 *   - writes to mode 7's tile map and tiles between frames, the pages written marked as the console's write watch
 *     marks them (a page rewritten with the values it held among them);
 *   - mode 1 planes taking the slab's units between frames, their texels overwritten, so that the plane is taken
 *     again and must be written afresh, margins included.
 * Lines are unrotated with the outside clipped (the scaled kind), with now and then a flip, a fill, a step of 32
 * texels or more, or a rotation (made on the CPU, compared too).
 *
 * Built and run on the PC (WSL):
 *   gcc -O2 -I snes64/render snes64/tests/m7plane_test.c snes64/render/{plane,sprites,tiles,window,schedule}.c -o /tmp/m7plane_test
 *   /tmp/m7plane_test [frames]
 * A planted bug: -DBUILDER_C='"/path/to/changed/builder.c"' (the copy keeps -I snes64/render for its includes).
 */
#include <stdio.h>
#include <stdlib.h>
#ifndef BUILDER_C
#define BUILDER_C "../render/builder.c"
#endif
#include BUILDER_C

static uint64_t sRng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) {
    sRng ^= sRng << 13;
    sRng ^= sRng >> 7;
    sRng ^= sRng << 17;
    return (uint32_t)(sRng >> 16);
}

static uint16_t sVram[0x8000], sCgram[256], sOam[0x110];
static uint8_t sMap[128 * 128], sChr[256 * 64];   /* mode 7's half of video RAM, split, for the reference */
static s64_frame_t sFrame;

/* The reference: zelda3's whole-line PpuDrawBackground_mode7 arithmetic, a pixel at a time (m7line_test.c). */
static void ref_line(const s64_line_t *l, int line, uint8_t *out) {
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
    for (int x = 0; x < 256; x++) {
        uint32_t rx = xflip ? 255 - x : x;
        uint32_t xpos = sx + (uint32_t)a * rx, ypos = sy + (uint32_t)c * rx;
        int tile;
        if ((xpos | ypos) > outside) {
            if (!fill) {
                out[x] = 0;
                continue;
            }
            tile = 0;
        } else {
            tile = sMap[((ypos >> 11) & 0x7f) * 128 + ((xpos >> 11) & 0x7f)];
        }
        out[x] = sChr[tile * 64 + ((ypos >> 8) & 7) * 8 + ((xpos >> 8) & 7)];
    }
}

/* A step, in 1/256 texel: mostly the map scene's range (0.25-4 texels a pixel), any value in 1/256, both signs. */
static int16_t pick_step(void) {
    int v;
    switch (rnd() % 8) {
    case 0: v = (int)(rnd() % 16384) - 8192; break;     /* anything below 32 texels a pixel */
    case 1: v = (int)(rnd() % 4096) + 8192; break;      /* 32 texels or more: the CPU */
    case 2: v = ((int)(rnd() % 128) + 32) * 8; break;   /* a multiple of 8: no padding */
    default: v = (int)(rnd() % 960) + 64; break;
    }
    return (int16_t)(rnd() & 1 ? -v : v);
}

/* A frame's lines: the map in perspective, each line its own transform. */
static void make_lines(void) {
    sFrame.lines = 224;
    int16_t base_b = (int16_t)(rnd() % 512 - 256), d = (int16_t)(rnd() % 1024 - 512);
    /* The centre inside the map and the scroll near it (the map scene's), now and then anything. */
    int16_t xc = (int16_t)(rnd() % 1024), yc = (int16_t)(rnd() % 1024);
    uint16_t hofs = (uint16_t)((xc - 128 + (int)(rnd() % 256)) & 0x1fff);
    uint16_t vofs = (uint16_t)((yc - 112 + (int)(rnd() % 224)) & 0x1fff);
    if (rnd() % 8 == 0) {
        xc = (int16_t)(rnd() & 0x1fff);
        yc = (int16_t)(rnd() & 0x1fff);
        hofs = (uint16_t)(rnd() & 0x1fff);
        vofs = (uint16_t)(rnd() & 0x1fff);
    }
    uint8_t sel = 0x80;
    if (rnd() % 16 == 0) sel |= 1;                      /* flipped: the CPU */
    if (rnd() % 16 == 0) sel |= 2;
    if (rnd() % 16 == 0) sel |= 0x40;                   /* fill: the CPU where the outside shows */
    if (rnd() % 32 == 0) sel &= 0x7f;                   /* not clipped: the CPU */
    bool rotated = rnd() % 32 == 0;
    for (int y = 0; y < sFrame.lines; y++) {
        s64_line_t *l = &sFrame.line[y];
        s64_line_clear(l);
        l->bgmode = 7;
        l->tm = 1;
        l->inidisp = 15;
        l->m7sel = sel;
        l->m7[0] = pick_step();
        l->m7[1] = base_b;
        l->m7[2] = rotated ? (int16_t)(rnd() % 512 - 256) : 0;
        l->m7[3] = d;
        l->m7[4] = xc;
        l->m7[5] = yc;
        l->m7hofs = hofs;
        l->m7vofs = (uint16_t)((vofs + (rnd() % 4 == 0 ? rnd() % 64 : 0)) & 0x1fff);
        sFrame.same[y] = 0;
    }
    sFrame.start = sFrame.line[0];
}

/* Writes to video RAM between builds; the pages written are marked until the next build reads them. */
static uint32_t sWritten;
static void write_word(int w, uint16_t v) {
    sVram[w] = v;
    sWritten |= 1u << (w >> 11);
}

static void change_vram(void) {
    switch (rnd() % 10) {
    case 0:                                             /* a few map entries */
        for (int k = rnd() % 8 + 1; k; k--) {
            int w = rnd() % 16384;
            write_word(w, (uint16_t)((sVram[w] & 0xff00) | (rnd() & 0xff)));
        }
        break;
    case 1:                                             /* a few tiles' pixels */
        for (int k = rnd() % 4 + 1; k; k--) {
            int w = rnd() % 16384;
            write_word(w, (uint16_t)((sVram[w] & 0x00ff) | (rnd() & 0xff00)));
        }
        break;
    case 2:                                             /* a page rewritten with what it holds */
        for (int w = (rnd() % 8) * 2048, e = w + 2048; w < e; w++)
            write_word(w, sVram[w]);
        break;
    case 3:                                             /* the other half (sprites' tiles, say) */
        write_word(16384 + rnd() % 16384, (uint16_t)rnd());
        break;
    case 4:                                             /* many words */
        for (int k = rnd() % 2000; k; k--)
            write_word(rnd() % 16384, (uint16_t)rnd());
        break;
    default:                                            /* nothing: most frames */
        break;
    }
}

/* Mode 1 planes take the slab's units (as frames of another mode would), and write their texels. */
static void planes_take_units(s64_builder_t *b) {
    s64_planes_frame_begin(&b->planes);
    for (int k = rnd() % 7 + 1; k; k--) {
        s64_plane_key_t key = { .map_base = (uint16_t)((rnd() % 32) << 10), .map_size = 3, .bpp = 4,
                                .chr_base = (uint16_t)((rnd() % 8) << 12), .prio = (uint8_t)(rnd() & 1) };
        s64_plane_t *p = s64_plane_get(&b->planes, &key);
        if (p)
            memset(p->texels, 0xA5, (size_t)p->w * p->h);
    }
}

int main(int argc, char **argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 3000;
    for (int i = 0; i < 0x8000; i++)
        sVram[i] = (uint16_t)rnd();
    for (int i = 0; i < 0x100; i++)
        sOam[i] = 240 << 8;                             /* every sprite below the screen */
    sFrame.vram = sVram;
    sFrame.cgram = sCgram;
    sFrame.oam = sOam;
    s64_builder_t *b = s64_builder_new(1 << 15);
    b->incremental = 1;
    b->overlap = 1;
    sWritten = 0xffff;
    uint64_t lines = 0, bad_lines = 0, bad_pixels = 0, overflow = 0, beyond_row = 0;
    uint64_t scaled0 = 0, plane0 = 0;
    for (int f = 0; f < frames; f++) {
        change_vram();
        if (rnd() % 25 == 0) {
            planes_take_units(b);
            change_vram();
        }
        make_lines();
        sFrame.vram_same_pages = ~sWritten & 0xffff;
        sWritten = 0;
        s64_drawlist_t dl;
        s64_build_frame(b, &sFrame, &dl);
        s64_build_finish(b);
        if (dl.overflow || dl.fallback_rows) {
            overflow++;
            continue;
        }
        static uint8_t pix[224][256];
        memset(pix, 0, sizeof(pix));
        for (int k = 0; k < dl.n; k++) {
            const s64_op_t *op = &dl.ops[k];
            if (op->kind == S64_OP_SCALED) {
                for (int x = op->x0; x < op->x1; x++) {
                    int col = (op->scaled.s + (x - op->x0) * op->scaled.ds) >> 8;
                    if (col < 0 || col >= op->scaled.w) {
                        beyond_row++;
                        continue;
                    }
                    if (op->scaled.texels[col])
                        pix[op->y0][x] = op->scaled.texels[col];
                }
            } else if (op->kind == S64_OP_IMAGE) {
                for (int y = op->y0; y < op->y1; y++)
                    for (int x = op->x0; x < op->x1; x++) {
                        uint8_t t = op->image.texels[(op->image.v + y - op->y0) * op->image.stride + op->image.u + x - op->x0];
                        if (t)
                            pix[y][x] = t;
                    }
            }
        }
        for (int w = 0; w < 16384; w++) {
            sMap[w] = (uint8_t)sVram[w];
            sChr[w] = (uint8_t)(sVram[w] >> 8);
        }
        for (int y = 0; y < sFrame.lines; y++) {
            uint8_t ref[256];
            ref_line(&sFrame.line[y], y + 1, ref);
            int bad = 0;
            for (int x = 0; x < 256; x++)
                bad += ref[x] != pix[y][x];
            lines++;
            if (bad) {
                if (!bad_lines)
                    fprintf(stderr, "frame %d line %d: %d pixels differ (a %d)\n", f, y, bad, sFrame.line[y].m7[0]);
                bad_lines++;
                bad_pixels += (uint64_t)bad;
            }
        }
        (void)scaled0;
        (void)plane0;
    }
    const __typeof__(b->m7stat) *m = &b->m7stat;
    printf("%d frames, %llu lines: %llu different (%llu pixels), frames refused %llu, texels read beyond an op's row %llu\n",
           frames, (unsigned long long)lines, (unsigned long long)bad_lines, (unsigned long long)bad_pixels,
           (unsigned long long)overflow, (unsigned long long)beyond_row);
    printf("lines scaled %llu, from mode 7's plane %llu (padding: none %llu, 8 %llu, 16 %llu, 17-32 %llu, more %llu); "
           "tiles decoded %llu; frames with the plane %llu, without units %llu; plane taken afresh %u times\n",
           (unsigned long long)m->scaled, (unsigned long long)m->plane_lines, (unsigned long long)m->pad_hist[0],
           (unsigned long long)m->pad_hist[1], (unsigned long long)m->pad_hist[2], (unsigned long long)m->pad_hist[3],
           (unsigned long long)m->pad_hist[4], (unsigned long long)m->plane_tiles, (unsigned long long)m->plane_frames,
           (unsigned long long)m->plane_none, (unsigned)b->planes.m7_allocs);
    return bad_lines || beyond_row ? 1 : 0;
}
