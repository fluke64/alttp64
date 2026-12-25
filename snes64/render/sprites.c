/* Sprites for the frame builder: see sprites.h. */
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include "sprites.h"
#include "port.h"
#include "tiles.h"

static const uint8_t kSizes[8][2] = {
    { 8, 16 }, { 8, 32 }, { 8, 64 }, { 16, 32 }, { 16, 64 }, { 32, 64 }, { 16, 32 }, { 16, 32 },
};

/* Bit j of kRev8[b] is bit 7 - j of b. */
#define R2(n) n, n + 2 * 64, n + 1 * 64, n + 3 * 64
#define R4(n) R2(n), R2(n + 2 * 16), R2(n + 1 * 16), R2(n + 3 * 16)
#define R6(n) R4(n), R4(n + 2 * 4), R4(n + 1 * 4), R4(n + 3 * 4)
static const uint8_t kRev8[256] = { R6(0), R6(2), R6(1), R6(3) };

/* The image, and its rows' opacity masks (column c at bit 63 - c). */
static void decode(s64_sprite_t *sp, uint8_t *img, uint64_t *mask, const uint16_t *vram, uint16_t w1,
                   uint16_t obj_adr) {
    int size = sp->size, tile = w1 & 0xff, pal = (w1 >> 9) & 7;
    bool hflip = w1 & 0x4000, vflip = w1 & 0x8000;
    uint64_t base8 = s64_repeat8(0x80 + pal * 16);
    for (int iy = 0; iy < size; iy++) {
        int sr = vflip ? size - 1 - iy : iy;
        uint64_t m = 0;
        for (int cx = 0; cx < size; cx += 8) {
            int sc0 = hflip ? size - 1 - cx : cx;          /* the source column of this sliver's first pixel */
            /* zelda3's tile numbering: the row carries into the next 16 tiles without wrapping (ppu_evaluateSprites) */
            int t = ((((tile >> 4) + (sr >> 3)) << 4) | (((tile & 0xf) + (sc0 >> 3)) & 0xf));
            uint32_t a = obj_adr + t * 16 + (sr & 7);
            uint16_t p0 = vram[a & 0x7fff], p1 = vram[(a + 8) & 0x7fff];
            /* Half the slivers of a frame's sprites are colour 0 throughout: no table lookups for those. */
            if (!(p0 | p1)) {
                s64_store8(img + iy * size + cx, 0);
                continue;
            }
            s64_store8(img + iy * size + cx, s64_row8(p0, p0 >> 8, p1, p1 >> 8, base8, hflip));
            /* Pixel j is plane bit 7 - j, or bit j flipped (s64_row8): at bit 63 - cx - j. */
            unsigned opq = (p0 | p0 >> 8 | p1 | p1 >> 8) & 0xff;
            m |= (uint64_t)(hflip ? kRev8[opq] : opq) << (56 - cx);
        }
        mask[iy] = m;
    }
}

bool s64_sprites_build(s64_sprites_t *s, const s64_frame_t *f) {
    const s64_view_t vw = s64_frame_view(f);
    const bool wide = vw.width != 256;
    s->lines = f->lines;
    s->masked_count = 0;
    s->limit_lines = 0;
    s->decoded = 0;
    s->eval_lines = 0;
    /* Each line's forced blank, read once: a line the capture knows to be the line above, but for the mode 7 matrix or the
     * horizontal scrolls (f->same), has the line above's blank, OBSEL and first sprite, and is not read at all. */
    static uint8_t blank[S64_MAX_LINES];
    const s64_line_t *l0 = NULL;
    bool bl = false;
    for (int y = 0; y < f->lines; y++) {
        if (y > 0 && f->same[y]) {
            blank[y] = bl;
            continue;
        }
        const s64_line_t *l = &f->line[y];
        bl = s64_forced_blank(l);
        blank[y] = bl;
        if (bl)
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
    s->first = l0->oam_first;

    uint32_t t0 = s64_now_us();
    int size_sel = l0->obsel >> 5;
    /* This frame's arena: the other one may still be read by the RDP (the frame before this). */
    int slot = kSizes[size_sel][1] * kSizes[size_sel][1];     /* the larger of the two sizes */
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
    int mstride = kSizes[size_sel][1];
    if (s->rowmask_bytes < 128u * mstride * 8) {
        free(s->rowmask);
        s->rowmask_bytes = 128u * mstride * 8;
        s->rowmask = memalign(16, s->rowmask_bytes);
        if (!s->rowmask)
            s64_fail("sprites: out of memory");
    }
    /* Per decoded sprite: its columns on screen, as a mask; its slivers in range (the evaluation's: those starting
     * after -8 and before 256), how many and the first one's column. */
    static uint64_t vis[128];
    static uint8_t nsl[128], sl0[128];
    uint16_t base1 = (uint16_t)((l0->obsel & 7) << 13);
    uint16_t base2 = (uint16_t)(base1 + ((((l0->obsel >> 3) & 3) + 1) << 12));
    for (int i = 0; i < 128; i++) {
        s64_sprite_t *sp = &s->spr[i];
        uint16_t w0 = f->oam[2 * i], w1 = f->oam[2 * i + 1];
        int high = f->oam[0x100 + (i >> 3)] >> ((i & 7) * 2);
        sp->size = kSizes[size_sel][(high >> 1) & 1];
        int x = (w0 & 0xff) + (high & 1) * 256;
        /* (the wide view: x up to 319 is right of the SNES's screen, as the game places it there) */
        sp->x = (int16_t)((x >= (wide ? 320 : 256) ? x - 512 : x) + vw.ox);
        sp->y = (uint8_t)(w0 >> 8);
        bool hidden = false;
        if (wide) {                     /* rows from -32 on: nothing wraps from the bottom to the top */
            int y = w0 >> 8;
            if (y == 0xf0) {
                hidden = !f->oam_above || !f->oam_above[i];
                y = hidden ? 0 : f->oam_above[i] - 256;
            } else if (y > 0xf0) {
                y -= 256;
            }
            y += vw.oy;
            hidden |= y >= f->lines || y + sp->size <= 0;
            sp->y = (uint8_t)y;
        }
        sp->cls = (w1 >> 12) & 3;
        sp->math = (w1 & 0x800) != 0;
        /* A sprite that covers no visible line, or lies wholly left of the screen, is never evaluated on a
         * visible line (it is out of range there), so it is not decoded. */
        bool rows = sp->y < f->lines || sp->y + sp->size > 256;  /* its first row, or rows wrapped to the top */
        if (!rows || sp->x + sp->size <= vw.x0 || hidden || (wide && sp->x >= vw.x1)) {
            sp->size = 0;               /* never in range below */
            continue;
        }
        /* Every byte of the image and of its rows' masks is written: claimed, not read from RAM first. */
        s64_claim(sp->image, (unsigned long)sp->size * sp->size);
        s64_claim(s->rowmask + i * mstride, (unsigned long)sp->size * 8);
        decode(sp, sp->image, s->rowmask + i * mstride, f->vram, w1, (w1 & 0x100) ? base2 : base1);
        s->decoded++;
        int a = sp->x < vw.x0 ? vw.x0 - sp->x : 0, b = sp->x + sp->size > vw.x1 ? vw.x1 - sp->x : sp->size;
        vis[i] = (~0ull >> a) & (b >= 64 ? ~0ull : ~(~0ull >> b));
        int c0 = 0, c1 = sp->size;          /* the slivers in range: [c0, c1) */
        while (!wide && c0 < c1 && c0 + sp->x <= -8)
            c0 += 8;
        while (!wide && c1 > c0 && c1 - 8 + sp->x >= 256)
            c1 -= 8;
        nsl[i] = (uint8_t)((c1 - c0) >> 3);
        sl0[i] = (uint8_t)c0;
    }

    uint32_t t1 = s64_now_us();

    /* The sprites in range on each visible line, in evaluation order: each decoded sprite is in range on every
     * line its rows cover (sprites that never are were not decoded). */
    static uint8_t count[S64_MAX_LINES], list[S64_MAX_LINES][128], slivers[S64_MAX_LINES];
    memset(count, 0, sizeof(count));
    memset(slivers, 0, sizeof(slivers));
    uint8_t ord[128];                   /* the decoded sprites in evaluation order */
    int nord = 0;
    for (int k = 0; k < 128; k++) {
        int i = (l0->oam_first + k) & 127;
        const s64_sprite_t *sp = &s->spr[i];
        if (!sp->size)
            continue;
        ord[nord++] = (uint8_t)i;
        for (int r = 0; r < sp->size; r++) {
            int y = (sp->y + r) & 0xff;
            if (y < f->lines && !blank[y]) {
                list[y][count[y]++] = (uint8_t)i;
                int t = slivers[y] + nsl[i];
                slivers[y] = (uint8_t)(t > 255 ? 255 : t);
            }
        }
    }

    /* The lines to evaluate: those past a limit (more than 32 sprites or 34 slivers in range), and those where an
     * earlier sprite of a lower class and a later one of a higher class both have columns on screen and rows. */
    static uint8_t eval[S64_MAX_LINES];
    for (int y = 0; y < f->lines; y++)
        eval[y] = !wide && (count[y] > 32 || slivers[y] > 34);
    for (int a = 0; a < nord; a++) {
        const s64_sprite_t *sa = &s->spr[ord[a]];
        if (sa->cls == 3)
            continue;
        int ax0 = sa->x < vw.x0 ? vw.x0 : sa->x, ax1 = sa->x + sa->size > vw.x1 ? vw.x1 : sa->x + sa->size;
        for (int b = a + 1; b < nord; b++) {
            const s64_sprite_t *sb = &s->spr[ord[b]];
            if (sb->cls <= sa->cls)
                continue;
            int bx0 = sb->x < vw.x0 ? vw.x0 : sb->x, bx1 = sb->x + sb->size > vw.x1 ? vw.x1 : sb->x + sb->size;
            if ((ax0 > bx0 ? ax0 : bx0) >= (ax1 < bx1 ? ax1 : bx1))
                continue;
            for (int r = 0; r < sa->size; r++) {
                int y = (sa->y + r) & 0xff;
                if (y < f->lines && ((y - sb->y) & 0xff) < sb->size)
                    eval[y] = 1;
            }
        }
    }

    /*
     * Each line as zelda3's evaluation (snes/ppu.c ppu_evaluateSprites): in evaluation order, at most 32 sprites and
     * 34 slivers in range, and the first sprite opaque at a pixel owns it. Here on the rows' opacity masks: a
     * sprite's evaluated slivers, opaque and on screen, own what no sprite before them covers (cov: the line's
     * columns -64..383, column X at bit 63 - (X + 64) % 64 of word (X + 64) / 64); every sprite in range keeps only
     * what it owns, its image cleared where it loses a pixel.
     */
    for (int y = 0; y < f->lines; y++) {
        int n = count[y];
        if (n == 0)
            continue;
        const uint8_t *ls = list[y];
        if (!eval[y]) {
            /* Drawn in order, each sprite shows where it is opaque and no earlier sprite of its class or above is. */
            for (int j = 0; j < n; j++) {
                int i = ls[j];
                s64_sprite_t *sp = &s->spr[i];
                if (!sp->shown && (s->rowmask[i * mstride + ((y - sp->y) & 0xff)] & vis[i]))
                    sp->shown = true;
            }
            continue;
        }
        s->eval_lines++;
        /* In the wide view a line can have them all: arrays of its own, for with these that large the SNES's picture
         * would take longer. */
        uint64_t cov6[6] = { 0 }, own32[32];
        static uint64_t cov7[7], own128[128];
        uint64_t *cov = wide ? cov7 : cov6, *own = wide ? own128 : own32;
        if (wide)
            memset(cov7, 0, sizeof(cov7));
        int sprites_left = wide ? 128 + 1 : 32 + 1, tiles_left = wide ? 128 * 8 + 1 : 34 + 1, evaluated = 0;
        for (int j = 0; j < n; j++) {
            int i = ls[j];
            const s64_sprite_t *sp = &s->spr[i];
            if (--sprites_left == 0)
                break;
            int k = nsl[i], c0 = sl0[i];
            bool stop = k >= tiles_left;
            if (stop)
                k = tiles_left - 1;                 /* the slivers evaluated before the limit */
            tiles_left -= k;
            uint64_t ev = 0;
            if (k)
                ev = (~0ull >> c0) & (c0 + 8 * k >= 64 ? ~0ull : ~(~0ull >> (c0 + 8 * k)));
            ev &= s->rowmask[i * mstride + ((y - sp->y) & 0xff)] & vis[i];
            int p = sp->x + 64, w = p >> 6, sh = p & 63;
            uint64_t before = sh ? cov[w] << sh | cov[w + 1] >> (64 - sh) : cov[w];
            own[j] = ev & ~before;
            cov[w] |= ev >> sh;
            if (sh)
                cov[w + 1] |= ev << (64 - sh);
            evaluated = j + 1;
            if (stop) {
                tiles_left = 0;
                break;
            }
        }
        if (sprites_left == 0 || tiles_left == 0)
            s->limit_lines++;
        for (int j = 0; j < n; j++) {
            int i = ls[j];
            s64_sprite_t *sp = &s->spr[i];
            int r = (y - sp->y) & 0xff;
            uint64_t opaque = s->rowmask[i * mstride + r] & vis[i], kept = j < evaluated ? own[j] : 0;
            if (opaque & kept)
                sp->shown = true;
            uint64_t lost = opaque & ~kept;
            if (!lost)
                continue;
            uint8_t *img = sp->image + r * sp->size;
            for (int c = 0; lost; c += 8, lost <<= 8) {
                unsigned byte = (unsigned)(lost >> 56);
                for (int q = 0; byte; q++, byte = (byte << 1) & 0xff)
                    if (byte & 0x80)
                        img[c + q] = 0;
            }
            if (!sp->masked) {
                sp->masked = true;
                s->masked_count++;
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
