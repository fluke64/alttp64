/*
 * Sprites (snes64/render/sprites.c s64_sprites_build) against the version before it read the capture's same-line
 * marks (kept below), on random frames: any OBSEL sizes and name bases, sprites anywhere (off every edge, wrapping
 * rows), crowded lines past the 32-sprite and 34-sliver limits, forced blank lines, a line whose OBSEL differs (the
 * frame refused), any OAM first sprite, lines marked as the line above or not; classes at random, all one class, or
 * never rising along the evaluation order (no line then needs evaluating). Every sprite's position, size, class and
 * colour math flag, the frame's limit and decode counts, and the sprite layer as drawn must match: per pixel of each
 * visible line, the top sprite pixel (the highest class's, within it the first in evaluation order, as the builder's
 * reverse-order lists draw it), its class and colour math flag. The images themselves may differ: the new version
 * leaves to the drawing order what the reference cleared.
 *
 * Built and run on the PC (WSL):
 *   gcc -O2 -I snes64/render snes64/tests/sprites_test.c snes64/render/tiles.c -o /tmp/sprites_test
 *   /tmp/sprites_test [frames]
 */
#include <stdio.h>
#include <stdlib.h>
#include "../render/sprites.c"

/* The sprites before the same-line marks, unchanged but for its names. */

static const uint8_t ref_kSizes[8][2] = {
    { 8, 16 }, { 8, 32 }, { 8, 64 }, { 16, 32 }, { 16, 64 }, { 32, 64 }, { 16, 32 }, { 16, 32 },
};

static void ref_decode(s64_sprite_t *sp, uint8_t *img, const uint16_t *vram, uint16_t w1, uint16_t obj_adr) {
    int size = sp->size, tile = w1 & 0xff, pal = (w1 >> 9) & 7;
    bool hflip = w1 & 0x4000, vflip = w1 & 0x8000;
    uint64_t base8 = s64_repeat8(0x80 + pal * 16);
    for (int iy = 0; iy < size; iy++) {
        int sr = vflip ? size - 1 - iy : iy;
        for (int cx = 0; cx < size; cx += 8) {
            int sc0 = hflip ? size - 1 - cx : cx;          /* the source column of this sliver's first pixel */
            /* zelda3's tile numbering: the row carries into the next 16 tiles without wrapping (ppu_evaluateSprites) */
            int t = ((((tile >> 4) + (sr >> 3)) << 4) | (((tile & 0xf) + (sc0 >> 3)) & 0xf));
            uint32_t a = obj_adr + t * 16 + (sr & 7);
            uint16_t p0 = vram[a & 0x7fff], p1 = vram[(a + 8) & 0x7fff];
            s64_store8(img + iy * size + cx, s64_row8(p0, p0 >> 8, p1, p1 >> 8, base8, hflip));
        }
    }
}

bool ref_sprites_build(s64_sprites_t *s, const s64_frame_t *f) {
    s->lines = f->lines;
    s->masked_count = 0;
    s->limit_lines = 0;
    s->decoded = 0;
    const s64_line_t *l0 = NULL;
    for (int y = 0; y < f->lines; y++) {
        const s64_line_t *l = &f->line[y];
        if (s64_forced_blank(l))
            continue;
        if (!l0)
            l0 = l;
        else if (l->obsel != l0->obsel || l->oam_first != l0->oam_first)
            return false;
    }
    for (int i = 0; i < 128; i++) {
        s->spr[i].shown = false;
        s->spr[i].masked = false;
        s->spr[i].image = NULL;
    }
    if (!l0)
        return true;

    uint32_t t0 = s64_now_us();
    int size_sel = l0->obsel >> 5;
    /* This frame's arena: the other one may still be read by the RDP (the frame before this). */
    int slot = ref_kSizes[size_sel][1] * ref_kSizes[size_sel][1];     /* the larger of the two sizes */
    uint32_t need = 128u * (uint32_t)slot;
    s->bank ^= 1;
    if (s->arena_bytes[s->bank] < need) {
        free(s->arena[s->bank]);
        s->arena[s->bank] = memalign(16, need);
        s->arena_bytes[s->bank] = need;
        if (!s->arena[s->bank])
            s64_fail("sprites: out of memory");
    }
    for (int i = 0; i < 128; i++)
        s->spr[i].image = s->arena[s->bank] + i * slot;
    uint16_t base1 = (uint16_t)((l0->obsel & 7) << 13);
    uint16_t base2 = (uint16_t)(base1 + ((((l0->obsel >> 3) & 3) + 1) << 12));
    for (int i = 0; i < 128; i++) {
        s64_sprite_t *sp = &s->spr[i];
        uint16_t w0 = f->oam[2 * i], w1 = f->oam[2 * i + 1];
        int high = f->oam[0x100 + (i >> 3)] >> ((i & 7) * 2);
        sp->size = ref_kSizes[size_sel][(high >> 1) & 1];
        int x = (w0 & 0xff) + (high & 1) * 256;
        sp->x = (int16_t)(x >= 256 ? x - 512 : x);
        sp->y = (uint8_t)(w0 >> 8);
        sp->cls = (w1 >> 12) & 3;
        sp->math = (w1 & 0x800) != 0;
        /* A sprite that covers no visible line, or lies wholly left of the screen, is never evaluated on a
         * visible line (it is out of range there), so it is not decoded. */
        bool rows = false;
        for (int r = 0; r < sp->size && !rows; r++)
            rows = ((sp->y + r) & 0xff) < f->lines;
        if (!rows || sp->x <= -sp->size) {
            sp->size = 0;               /* never in range below */
            continue;
        }
        ref_decode(sp, sp->image, f->vram, w1, (w1 & 0x100) ? base2 : base1);
        s->decoded++;
    }

    uint32_t t1 = s64_now_us();
    /* The sprites in range on each visible line, in evaluation order: each decoded sprite is in range on every
     * line its rows cover (sprites that never are were not decoded). */
    static uint8_t count[S64_MAX_LINES], list[S64_MAX_LINES][128];
    memset(count, 0, sizeof(count));
    for (int k = 0; k < 128; k++) {
        int i = (l0->oam_first + k) & 127;
        const s64_sprite_t *sp = &s->spr[i];
        for (int r = 0; r < sp->size; r++) {
            int y = (sp->y + r) & 0xff;
            if (y < f->lines && !s64_forced_blank(&f->line[y]))
                list[y][count[y]++] = (uint8_t)i;
        }
    }

    uint8_t owner[256];
    for (int y = 0; y < f->lines; y++) {
        int n = count[y];
        if (n == 0)
            continue;
        const uint8_t *ls = list[y];
        /* Does a limit cut anything (at most 32 sprites and 34 slivers in range), or do two sprites' columns
         * overlap? If neither, every sprite owns all its opaque pixels on this line. */
        int slivers = 0;
        for (int j = 0; j < n; j++) {
            const s64_sprite_t *sp = &s->spr[ls[j]];
            for (int col = 0; col < sp->size; col += 8)
                slivers += col + sp->x > -8 && col + sp->x < 256;
        }
        bool cut = n > 32 || slivers > 34, overlap = false;
        for (int j = 0; j < n && !cut && !overlap; j++) {
            const s64_sprite_t *a = &s->spr[ls[j]];
            for (int k = j + 1; k < n && !overlap; k++) {
                const s64_sprite_t *b = &s->spr[ls[k]];
                overlap = a->x < b->x + b->size && b->x < a->x + a->size;
            }
        }
        if (!cut && !overlap) {
            for (int j = 0; j < n; j++) {
                s64_sprite_t *sp = &s->spr[ls[j]];
                if (sp->shown)
                    continue;
                const uint8_t *img = sp->image + ((y - sp->y) & 0xff) * sp->size;
                int a = sp->x < 0 ? -sp->x : 0, b = sp->x + sp->size > 256 ? 256 - sp->x : sp->size;
                for (int c = a; c < b && !sp->shown; c++)
                    sp->shown = img[c] != 0;
            }
            continue;
        }

        /* zelda3's evaluation (snes/ppu.c ppu_evaluateSprites): the first opaque sprite owns a pixel. */
        memset(owner, 0xff, sizeof(owner));
        int sprites_left = 32 + 1, tiles_left = 34 + 1;
        for (int j = 0; j < n; j++) {
            int i = ls[j];
            const s64_sprite_t *sp = &s->spr[i];
            if (--sprites_left == 0)
                break;
            const uint8_t *img = sp->image + ((y - sp->y) & 0xff) * sp->size;
            for (int col = 0; col < sp->size; col += 8) {
                int sx = col + sp->x;
                if (sx <= -8 || sx >= 256)
                    continue;
                if (--tiles_left == 0)
                    goto evaluated;
                for (int px = 0; px < 8; px++) {
                    int X = sx + px;
                    if (X >= 0 && X < 256 && img[col + px] && owner[X] == 0xff)
                        owner[X] = (uint8_t)i;
                }
            }
        }
    evaluated:
        if (sprites_left == 0 || tiles_left == 0)
            s->limit_lines++;
        /* Every sprite in range here keeps only the pixels it owns. */
        for (int j = 0; j < n; j++) {
            int i = ls[j];
            s64_sprite_t *sp = &s->spr[i];
            uint8_t *img = sp->image + ((y - sp->y) & 0xff) * sp->size;
            int a = sp->x < 0 ? -sp->x : 0, b = sp->x + sp->size > 256 ? 256 - sp->x : sp->size;
            for (int c = a; c < b; c++) {
                if (!img[c])
                    continue;
                if (owner[sp->x + c] == i) {
                    sp->shown = true;
                } else {
                    img[c] = 0;
                    if (!sp->masked) {
                        sp->masked = true;
                        s->masked_count++;
                    }
                }
            }
        }
    }
    for (int i = 0; i < 128; i++)
        if (s->spr[i].shown)
            s64_writeback(s->spr[i].image, s->spr[i].size * s->spr[i].size);
    uint32_t t2 = s64_now_us();
    s->us_decode = t1 - t0;
    s->us_lines = t2 - t1;
    return true;
}

static uint64_t sRng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) {
    sRng ^= sRng << 13;
    sRng ^= sRng >> 7;
    sRng ^= sRng << 17;
    return (uint32_t)(sRng >> 16);
}

/* The sprite layer as drawn: per pixel, 0 or the top sprite's 1 << 31 | class << 16 | math << 8 | colour. */
static void composite(const s64_sprites_t *s, const s64_frame_t *f, int first, uint32_t (*out)[256]) {
    memset(out, 0, sizeof(uint32_t) * 256 * S64_MAX_LINES);
    for (int k = 0; k < 128; k++) {
        const s64_sprite_t *sp = &s->spr[(first + k) & 127];
        if (!sp->size || !sp->shown)
            continue;
        for (int r = 0; r < sp->size; r++) {
            int y = (sp->y + r) & 0xff;
            if (y >= f->lines || s64_forced_blank(&f->line[y]))
                continue;
            for (int c = 0; c < sp->size; c++) {
                int x = sp->x + c, t = sp->image[r * sp->size + c];
                if (x < 0 || x >= 256 || !t)
                    continue;
                if (!out[y][x] || (int)((out[y][x] >> 16) & 3) < sp->cls)
                    out[y][x] = 1u << 31 | (uint32_t)sp->cls << 16 | (uint32_t)sp->math << 8 | (uint32_t)t;
            }
        }
    }
}

static uint32_t sCompGot[S64_MAX_LINES][256], sCompWant[S64_MAX_LINES][256];

static s64_frame_t sFrame;
static uint16_t sVram[0x8000], sCgram[0x100], sOam[0x110];

int main(int argc, char **argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 20000;
    static s64_sprites_t got, want;
    long bad = 0, limited = 0, masked = 0, refused = 0, evaluated = 0, lines = 0;
    for (int fr = 0; fr < frames; fr++) {
        memset(&sFrame, 0, sizeof(sFrame));
        sFrame.lines = rnd() % 8 ? 224 : 239;
        sFrame.vram = sVram;
        sFrame.cgram = sCgram;
        sFrame.oam = sOam;
        for (int i = 0; i < 0x8000; i++)
            sVram[i] = (uint16_t)(rnd() % 3 ? rnd() : 0);         /* some all-transparent rows */
        uint8_t obsel = (uint8_t)rnd(), first = (uint8_t)(rnd() % 4 ? 0 : rnd() & 127);
        int crowd = rnd() % 4;              /* 0: anywhere, 1: a band, 2: one row, 3: 17-36 small sprites on a row */
        int band_y = rnd() & 0xff;
        for (int i = 0; i < 128; i++) {
            int x = crowd == 2 ? (int)(rnd() % 80) - 16 : (int)(rnd() & 0x1ff);
            int y = crowd == 0 ? (int)(rnd() & 0xff) : (band_y + (int)(rnd() % (crowd == 1 ? 48 : 4))) & 0xff;
            sOam[2 * i] = (uint16_t)((x & 0xff) | y << 8);
            sOam[2 * i + 1] = (uint16_t)rnd();
        }
        for (int i = 0; i < 16; i++)
            sOam[0x100 + i] = (uint16_t)rnd();
        if (crowd == 3) {                   /* both limits at their edges: sprites of 8 or 16 pixels, 1 or 2 slivers */
            obsel &= 0x1f;                  /* sizes 8 and 16 */
            int n = 17 + (int)(rnd() % 20);
            for (int k = 0; k < 128; k++) {
                int i = (first + k) & 127;
                int x = (int)(rnd() % 248), y = k < n ? band_y : 0xf0;     /* the rest below every visible line */
                sOam[2 * i] = (uint16_t)(x | y << 8);
            }
            bool small = rnd() & 1;         /* all 8 pixels: the 32-sprite limit before the 34-sliver one */
            for (int i = 0; i < 16; i++)
                sOam[0x100 + i] &= small ? 0 : 0xaaaa;     /* x below 256; the size bits as they were, or small */
        }
        int clsmode = rnd() % 3, one = rnd() & 3;                /* classes: random, one class, never rising */
        for (int k = 0; k < 128 && clsmode; k++) {
            int i = (first + k) & 127, cls = clsmode == 1 ? one : 3 - k * 4 / 128;
            sOam[2 * i + 1] = (uint16_t)((sOam[2 * i + 1] & ~0x3000) | cls << 12);
        }
        for (int y = 0; y < sFrame.lines; y++) {
            s64_line_t *l = &sFrame.line[y];
            l->obsel = obsel;
            l->oam_first = first;
            l->inidisp = (uint8_t)(rnd() % 40 ? 15 : 0x8f);       /* a few lines in forced blank */
        }
        if (rnd() % 8 == 0)                                      /* a line with another OBSEL: refused unless blank */
            sFrame.line[rnd() % sFrame.lines].obsel ^= (uint8_t)(1 + rnd() % 255);
        for (int y = 1; y < sFrame.lines; y++)                   /* the marks, each kept or not */
            if (rnd() % 4 && s64_line_same(&sFrame.line[y], &sFrame.line[y - 1]))
                sFrame.same[y] = S64_SAME_ALL | S64_SAME_BUT_M7;
        bool ok1 = s64_sprites_build(&got, &sFrame), ok2 = ref_sprites_build(&want, &sFrame);
        int diff = ok1 != ok2;
        refused += !ok2;
        for (int i = 0; i < 128 && !diff && ok1; i++) {
            const s64_sprite_t *a = &got.spr[i], *b = &want.spr[i];
            diff |= a->size != b->size || a->x != b->x || a->y != b->y || a->cls != b->cls || a->math != b->math;
        }
        if (!diff && ok1) {
            composite(&got, &sFrame, first, sCompGot);
            composite(&want, &sFrame, first, sCompWant);
            diff |= memcmp(sCompGot, sCompWant, sizeof(sCompGot)) != 0;
        }
        diff |= got.limit_lines != want.limit_lines || got.decoded != want.decoded;
        evaluated += got.eval_lines;
        lines += sFrame.lines;
        if (diff && bad++ < 5)
            printf("frame %d differs (obsel %02x, first %d, crowd %d)\n", fr, obsel, first, crowd);
        limited += want.limit_lines;
        masked += want.masked_count;
    }
    printf("%d frames: %ld different; reference: %ld refused, %ld lines at a limit, %ld sprites masked; lines evaluated "
           "%ld of %ld\n", frames, bad, refused, limited, masked, evaluated, lines);
    return bad != 0;
}
