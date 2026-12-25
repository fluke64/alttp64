/* The frame builder: see builder.h. */
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include "builder.h"
#include "window.h"
#include "port.h"
#include "mosaic_steps.h"
#include "tiles.h"

s64_builder_t *s64_builder_new(int max_ops) {
    s64_builder_t *b = memalign(64, sizeof(*b));    /* (mos) */
    memset(b, 0, sizeof(*b));
    s64_writeback(b->mos, sizeof(b->mos));          /* the RDP draws into it: no line of it left to be written back over that */
    s64_plane_pool_init(&b->planes);
    b->m7 = b->m7_bank[0];
    b->m7_stale = 0xff;
    b->window_bands = 1;
    b->scroll_bands = 1;
    b->mosaic_rdp = 1;
    b->ops = malloc(sizeof(s64_op_t) * max_ops);
    b->cap = max_ops;
    return b;
}

void s64_builder_free(s64_builder_t *b) {
    s64_plane_pool_free(&b->planes);
    free(b->sprites.arena[0]);
    free(b->sprites.arena[1]);
    free(b->sprites.rowmask);
    free(b->ops);
    free(b);
}

static void m7p_flush(s64_builder_t *b);

/* Before writing what the previous frame's drawing may read (overlap): wait for it once, then decode the cells
 * deferred so far and decode the rest of this frame's at once. */
static void need_drawn(void *ctx) {
    s64_builder_t *b = ctx;
    if (b->drawn)
        return;
    if (b->wait_drawn)
        b->wait_drawn(b->wait_ctx);
    b->drawn = true;
    s64_planes_flush(&b->planes);
    m7p_flush(b);
    b->planes.defer = false;
}

static s64_op_t *push(s64_drawlist_t *dl, int kind, int target, int mark, int x0, int y0, int x1, int y1) {
    if (dl->n == dl->cap) {
        dl->overflow++;
        return NULL;
    }
    s64_op_t *op = &dl->ops[dl->n++];
    memset(op, 0, sizeof(*op));
    op->kind = (uint8_t)kind;
    op->target = (uint8_t)target;
    op->mark = (uint8_t)mark;
    op->x0 = (int16_t)x0;
    op->y0 = (int16_t)y0;
    op->x1 = (int16_t)x1;
    op->y1 = (int16_t)y1;
    return op;
}

/* Open a band of rows [y0, y1) at the list's next op, with no colour math and full brightness until said. */
static s64_band_t *band_open(s64_builder_t *b, s64_drawlist_t *dl, int y0, int y1) {
    s64_band_t *bd = &b->band[dl->nbands++];
    bd->first = dl->n;
    bd->y0 = (int16_t)y0;
    bd->y1 = (int16_t)y1;
    bd->math = S64_BAND_MATH_NONE;
    bd->level = 15;
    return bd;
}

static void fallback(s64_drawlist_t *dl, int y0, int y1, int reason) {
    s64_op_t *op = push(dl, S64_OP_FALLBACK, S64_MAIN, 0, 0, y0, S64_MAX_W, y1);
    if (op)
        op->fallback.reason = (uint8_t)reason;
    dl->fallback_rows += y1 - y0;
}

/* The mosaic block's top line for `line` (the output row + 1, as zelda3 counts lines). */
static int mosaic_line(const s64_builder_t *b, int line, int size) {
    return b->mosaic_old_path ? line - (line - 1) % size : line - line % size;
}

/*
 * Columns [xa, xb) of a mosaic line from a source line, at hofs, wrapped by wmask: the block of `size` columns at s
 * shows the source's pixel at s, or at the region's edge xa where the block starts before it (the whole-line path;
 * the per-pixel path reads s). A block at a time: no division by the size per pixel.
 */
static void mosaic_span(const s64_builder_t *b, uint8_t *out, const uint8_t *src, int xa, int xb, int size, int hofs,
                        int wmask) {
    for (int s = xa - xa % size; s < xb; s += size) {
        int col = (!b->mosaic_old_path && s < xa) ? xa : s;
        uint8_t v = src[(col + hofs) & wmask];
        int a = s < xa ? xa : s, e = s + size < xb ? s + size : xb;
        for (int x = a; x < e; x++)
            out[x] = v;
    }
}

/* Rows y0 .. y1 - 1 of a band's mosaic lines for one layer, priority and screen, from the frame's set (builder.h): row
 * k, b->row bytes, is the band's row y0 + k. NULL, with fallback rows, when the set is full. The last frame's drawing is over. */
static uint8_t *mos_take(s64_builder_t *b, s64_drawlist_t *dl, int y0, int y1) {
    if (b->mos_half < 0 && !b->mos_reads) {         /* nothing of this frame's in either half: all of it */
        b->mos_half = 2;
        b->mos_reads = 3;
        b->mos_nimg[0] = b->mos_nimg[1] = 0;
    }
    int first = b->mos_half == 1 ? S64_MOS_HALF : 0, cap = b->mos_half == 2 ? S64_MOS_ROWS : S64_MOS_HALF;
    int n = ((y1 - y0) * b->row + 255) >> 8;        /* in rows of 256 bytes */
    if (b->mos_half < 0 || b->mos_used + n > cap) {
        fallback(dl, y0, y1, S64_FB_UNSUPPORTED);
        return NULL;
    }
    uint8_t *rows = b->mos[first + b->mos_used];
    b->mos_used += n;
    return rows;
}

/* Space for one image of samples (rows of 256 bytes, nc chunks' masks and their jobs) in the half this frame writes to: not
 * the one its images from the last frame are in, else preferably the one the last frame did not use (its images may
 * still be found). The last frame's drawing may read either: the RDP makes this frame's samples after it. False: full. */
static bool mos_space(s64_builder_t *b, int rows, int nc, uint8_t **img, uint32_t **some) {
    if (b->mos_half < 0) {
        int busy = b->mos_reads_last | b->mos_reads;
        if (busy == 3)
            busy = b->mos_reads;                    /* (one half at most: mos_from) */
        b->mos_half = busy & 1;
        b->mos_reads |= (uint8_t)(1 << b->mos_half);
        b->mos_nimg[b->mos_half] = b->mos_nsome[b->mos_half] = 0;
    }
    int h = b->mos_half;
    if (h == 2 || b->mos_used + rows > S64_MOS_HALF || b->mos_nsome[h] + nc > S64_MOS_SOME ||
        b->mos_njob + 2 * nc > S64_MOS_JOBS)
        return false;
    *img = b->mos[h * S64_MOS_HALF + b->mos_used];
    *some = b->mos_some[h] + b->mos_nsome[h];
    b->mos_used += rows;
    b->mos_nsome[h] += nc;
    return true;
}

/* The samples of one window region [xa, xb), if the very same are still there: k holds everything they depend
 * on. Earlier frames' images only from one half, so that the other can be written (mos_space), and none when cells they
 * show are still to be decoded (changed): those count in s64_plane_t.writes only then. This frame's are made after that. */
static const struct s64_mos_img *mos_find(s64_builder_t *b, const struct s64_mos_img *k, bool changed) {
    for (int h = 0; h < 2; h++) {
        if (h != b->mos_half && (changed || (b->mos_from >= 0 && b->mos_from != h)))
            continue;
        for (int i = 0; i < b->mos_nimg[h]; i++) {
            const struct s64_mos_img *m = &b->mos_img[h][i];
            if (m->p != k->p || m->writes != k->writes || m->y0 != k->y0 || m->y1 != k->y1 || m->hofs != k->hofs ||
                m->vofs != k->vofs || m->xa != k->xa || m->xb != k->xb || m->size != k->size ||
                m->old_path != k->old_path)
                continue;
            if (h != b->mos_half) {
                b->mos_from = h;
                b->mos_reads |= (uint8_t)(1 << h);
            }
            b->mos_again++;
            return m;
        }
    }
    return NULL;
}

/* Sample rows of `stride` bytes that TMEM holds beside the palette: the rows of one load, one op and one chunk of an image. */
static inline int mos_chunk(int stride) { return 2048 / stride; }

/* The jobs that make one region's samples: nr rows of nc (rows vm[] of the plane, `size` apart, wrapping; columns col0, then
 * s1, s1 + size, ...; hofs added). Each chunk of rows makes the samples from its first eight that may show something to its
 * last (some[chunk]): the plane's cells known to be empty (zero_rows) show nothing, but not those still to be decoded (undecoded,
 * per row of cells). */
static void mos_jobs(s64_builder_t *b, const s64_plane_t *p, const uint64_t *undecoded, const int *vm, int nr, int nc, int stride,
                     int col0, int s1, int size, int hofs, uint8_t *img, uint32_t *some) {
    int wmask = p->w - 1, groups = stride >> 3, chunk = mos_chunk(stride);
    uint64_t cells[S64_MAX_W / 16 + 1];             /* per eight samples, the cells of the plane's row they lie in */
    for (int g = 0; g < groups; g++) {
        uint64_t m = 0;
        for (int i = g * 8; i < g * 8 + 8 && i < nc; i++)
            m |= 1ull << ((((i ? s1 + (i - 1) * size : col0) + hofs) & wmask) >> 3);
        cells[g] = m;
    }
    for (int j0 = 0; j0 < nr; j0 += chunk) {
        int j1 = j0 + chunk < nr ? j0 + chunk : nr;
        uint64_t full = 0;
        for (int j = j0, cy = -1; j < j1; j++)
            if (vm[j] >> 3 != cy) {
                cy = vm[j] >> 3;
                full |= ~p->zero_rows[cy] | undecoded[cy];
            }
        int g0 = 0, g1 = groups;
        while (g0 < g1 && !(cells[g0] & full))
            g0++;
        while (g1 > g0 && !(cells[g1 - 1] & full))
            g1--;
        some[j0 / chunk] = (uint32_t)((1ull << g1) - (1ull << g0));
        int x0 = g0 * 8, x1 = g1 * 8 < nc ? g1 * 8 : nc;
        if (x0 < x1)
            b->mos_samples += (uint64_t)(j1 - j0) * (uint64_t)(x1 - x0);
        while (x0 < x1) {                           /* (the first sample alone where it is not a step before the second) */
            int xe = x0 == 0 && col0 != s1 - size ? 1 : x1;
            b->mos_job[b->mos_njob++] = (s64_sample_t){ p, img, (int16_t)stride,
                                                        (int16_t)(((x0 ? s1 + (x0 - 1) * size : col0) + hofs) & wmask),
                                                        (int16_t)vm[j0], (int16_t)size, (int16_t)x0, (int16_t)j0, (int16_t)xe,
                                                        (int16_t)j1 };
            x0 = xe;
        }
    }
}

/*
 * A layer's mosaic by the RDP (S64_OP_MOSAIC): one sample a block, in an image of block rows by block columns per
 * window region, which the RDP makes first (mos_jobs), each stretched over its block by a texture rectangle. The
 * samples are mosaic_span's and mosaic_line's. Each op is a piece within an exact run of kMosaicSteps across and down,
 * holds whole sample rows that fit TMEM's 2 KB, and is only as wide as its samples were made: a layer's plane holds one
 * tile priority, mostly nothing. False (nothing pushed) where the rows' blocks do not step as one phase predicts, or
 * the frame's sample space is full: the caller makes the lines on the CPU.
 */
static bool mosaic_rdp(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_bg_t *bg,
                       s64_plane_t *p, int target, int mark, int y0, int y1, int size, const s64_win_t *win) {
    int q = b->mosaic_old_path ? y0 % size : (y0 + 1) % size;   /* rows of y0's block above y0 */
    int vm[S64_MAX_LINES], nr = 0, prev = -1;
    for (int y = y0; y < y1; y++) {
        int ml = mosaic_line(b, y + 1, size);
        int j = (y - y0 + q) / size;
        if (ml != prev) {
            if (j != nr)
                return false;                       /* not the predicted block edges */
            vm[nr++] = (ml + bg->vofs) & (p->h - 1);
            prev = ml;
        } else if (j != nr - 1) {
            return false;
        }
    }
    for (int j = 0, row = -1; j < nr; j++) {
        if (vm[j] >> 3 != row)                      /* (rows of cells: the whole row of a cell is decoded) */
            s64_plane_ensure(&b->planes, p, f->vram, bg->hofs, vm[j], b->view.width, 1);
        row = vm[j] >> 3;
    }
    /* The plane's cells still to be decoded (s64_build_finish, before the list is drawn). */
    uint64_t undecoded[64] = { 0 };
    for (int i = 0; i < b->planes.npending; i++)
        if (b->planes.pending[i].p == p)
            undecoded[b->planes.pending[i].cy] |= b->planes.pending[i].cells;
    bool changed = false;
    for (int j = 0; j < nr; j++)
        changed |= undecoded[vm[j] >> 3] != 0;
    /* Each region's samples, all before the first op: a region without space gives the band up. */
    const struct s64_mos_img *imgs[6];
    struct s64_mos_img own[6];
    for (int r = 0; r < win->n; r++) {
        imgs[r] = NULL;
        if (win->masked & (1 << r))
            continue;
        int xa = win->edges[r], xb = win->edges[r + 1], s0 = xa - xa % size;
        int nc = (xb - s0 + size - 1) / size, stride = (nc + 7) & ~7;
        struct s64_mos_img k = { p, p->writes, (int16_t)y0, (int16_t)y1, (int16_t)(bg->hofs & (p->w - 1)),
                                 (int16_t)(bg->vofs & (p->h - 1)), (int16_t)xa, (int16_t)xb, (uint8_t)size,
                                 b->mosaic_old_path != 0, NULL, NULL };
        if ((imgs[r] = mos_find(b, &k, changed)))
            continue;
        uint8_t *img;
        uint32_t *some;
        if (!mos_space(b, (nr * stride + 255) / 256, (nr - 1) / mos_chunk(stride) + 1, &img, &some))
            return false;
        int first = !b->mosaic_old_path && s0 < xa ? xa : s0;   /* the first block's sample column (mosaic_span) */
        mos_jobs(b, p, undecoded, vm, nr, nc, stride, first, s0 + size, size, bg->hofs, img, some);
        k.texels = img;
        k.some = some;
        int h = b->mos_half;
        if (b->mos_nimg[h] < S64_MOS_IMGS)
            b->mos_img[h][b->mos_nimg[h]++] = k;
        own[r] = k;
        imgs[r] = &own[r];
    }
    for (int r = 0; r < win->n; r++) {
        if (!imgs[r])
            continue;
        int xa = win->edges[r], xb = win->edges[r + 1], s0 = xa - xa % size;
        int nc = (xb - s0 + size - 1) / size, stride = (nc + 7) & ~7;
        /* The ops: down, pieces of whole sample rows within a chunk (TMEM) and the run; across, pieces within the run. */
        int chunk = mos_chunk(stride);
        for (int y = y0; y < y1;) {
            int k = y - y0, j0 = (k + q) / size, qq = (k + q) % size;
            int n = y1 - y;
            if (n > (int)kMosaicSteps[size][qq].run)
                n = kMosaicSteps[size][qq].run;
            if (n > (chunk - j0 % chunk) * size - qq)
                n = (chunk - j0 % chunk) * size - qq;
            int h = (n - 1 + qq) / size + 1;
            uint32_t some = imgs[r]->some[j0 / chunk];
            int xs = xa, xe = some ? xb : xa;       /* the piece's columns: the samples made */
            if (some) {
                int g0 = s64_ctz32(some), g1 = g0;
                while (some >> (g1 + 1))
                    g1++;
                if (s0 + g0 * 8 * size > xs) xs = s0 + g0 * 8 * size;
                if (s0 + (g1 + 1) * 8 * size < xe) xe = s0 + (g1 + 1) * 8 * size;
            }
            for (int x = xs; x < xe;) {
                int i0 = (x - s0) / size, pp = (x - s0) % size;
                int w = xe - x;
                if (w > (int)kMosaicSteps[size][pp].run)
                    w = kMosaicSteps[size][pp].run;
                s64_op_t *op = push(dl, S64_OP_MOSAIC, target, mark, x, y, x + w, y + n);
                if (!op)
                    return true;
                op->mosaic.texels = imgs[r]->texels + j0 * stride;
                op->mosaic.stride = (int16_t)stride;
                op->mosaic.w = (int16_t)nc;
                op->mosaic.h = (int16_t)h;
                op->mosaic.s = i0 * 1024 + kMosaicSteps[size][pp].s * 32;
                op->mosaic.ds = (int16_t)kMosaicSteps[size][pp].d;
                op->mosaic.t = kMosaicSteps[size][qq].s * 32;
                op->mosaic.dt = (int16_t)kMosaicSteps[size][qq].d;
                b->mos_ops++;
                b->mos_ops_across++;
                x += w;
            }
            y += n;
        }
    }
    return true;
}

/* The rows of [*y0, *y1) in which the view shows BG3; false: none. */
static inline bool bg3_rows(const s64_builder_t *b, int *y0, int *y1) {
    if (*y0 < b->view.bg3_y0) *y0 = b->view.bg3_y0;
    if (*y1 > b->view.bg3_y1) *y1 = b->view.bg3_y1;
    return *y0 < *y1;
}

/* A background layer's tiles of one priority, over the unmasked regions of its window. */
static void emit_bg(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l, int target,
                    int mark, int layer, int prio, int bpp, int y0, int y1, const s64_win_t *win) {
    const s64_bg_t *bg = &l->bg[layer];
    if (layer == 2 && !bg3_rows(b, &y0, &y1))
        return;
    s64_plane_key_t key;
    memset(&key, 0, sizeof(key));
    key.map_base = s64_map_base(bg);
    key.map_size = bg->sc & 3;
    key.bpp = (uint8_t)bpp;
    key.chr_base = bg->nba;
    key.prio = (uint8_t)prio;
    s64_plane_t *p = s64_plane_get(&b->planes, &key);
    if (!p) {
        fallback(dl, y0, y1, S64_FB_UNSUPPORTED);     /* more planes in one frame than the pool holds */
        return;
    }
    int size = s64_mosaic_size(l);
    if (size > 1 && ((l->mosaic >> layer) & 1) && b->mosaic_rdp &&
        mosaic_rdp(b, dl, f, bg, p, target, mark, y0, y1, size, win))
        return;
    if (size > 1 && ((l->mosaic >> layer) & 1)) {
        b->mos_cpu_rows += (uint64_t)(y1 - y0);
        b->mos_cpu_why[!b->mosaic_rdp ? 0 : 2] += (uint64_t)(y1 - y0);
        /* Mosaic: a line at a time, each the layer's line at the block's top, sampled at the blocks' columns.
         * One set of lines, and they read the plane's texels: the previous frame must be drawn first. The lines
         * are consecutive rows of one array: one image op per window region. */
        need_drawn(b);
        s64_planes_settle(&b->planes);
        uint8_t *lines = mos_take(b, dl, y0, y1);
        const int row = b->row;
        if (!lines)
            return;
        int prev_vm = -1;
        for (int y = y0; y < y1; y++) {
            int vm = (mosaic_line(b, y + 1, size) + bg->vofs) & (p->h - 1);
            if (vm == prev_vm) {                    /* the block's line again: the row above */
                memcpy(lines + (y - y0) * row, lines + (y - y0 - 1) * row, (size_t)row);
                continue;
            }
            prev_vm = vm;
            s64_plane_ensure(&b->planes, p, f->vram, bg->hofs, vm, row, 1);
            const uint8_t *src = p->texels + vm * p->w;
            s64_invalidate(src, (unsigned long)p->w);   /* the planes' cells go straight to RAM (plane.c) */
            for (int r = 0; r < win->n; r++)
                if (!(win->masked & (1 << r)))
                    mosaic_span(b, lines + (y - y0) * row, src, win->edges[r], win->edges[r + 1], size, bg->hofs, p->w - 1);
        }
        s64_writeback(lines, (y1 - y0) * row);
        for (int r = 0; r < win->n; r++) {
            if (win->masked & (1 << r))
                continue;
            s64_op_t *op = push(dl, S64_OP_IMAGE, target, mark, win->edges[r], y0, win->edges[r + 1], y1);
            if (!op)
                return;
            op->image.texels = lines;
            op->image.stride = (int16_t)row;
            op->image.u = win->edges[r];
            op->image.v = 0;
        }
        return;
    }
    /* Output row y shows the layer's line y + 1 + VOFS (zelda3 snes/ppu.c, as on the SNES). */
    int v = (y0 + 1 + bg->vofs) & (p->h - 1);
    if (b->scroll_now) {
        /* A scroll band (scroll_band_end): this layer's horizontal scroll row by row. If it moves, each region is one
         * op whose rows read their own scroll (plane.lines); the cells to decode span the scrolls' range. */
        uint16_t *h = b->hofs[layer];
        if (b->hspan[layer].w != p->w) {            /* (the layer's other priority: the same) */
            int lo = 0, hi = 0, half = p->w / 2;
            for (int y = y0 + 1; y < y1; y++) {
                int d = ((h[y] - h[y0] + half) & (p->w - 1)) - half;    /* the shorter way round the plane */
                lo = d < lo ? d : lo;
                hi = d > hi ? d : hi;
            }
            b->hspan[layer].w = p->w;
            b->hspan[layer].dmin = lo;
            b->hspan[layer].dmax = hi;
        }
        int dmin = b->hspan[layer].dmin, dmax = b->hspan[layer].dmax;
        if (dmin != dmax) {
            b->scroll_ops++;
            for (int r = 0; r < win->n; r++) {
                if (win->masked & (1 << r))
                    continue;
                int xa = win->edges[r], xb = win->edges[r + 1];
                s64_plane_ensure(&b->planes, p, f->vram, xa + bg->hofs + dmin, v, xb - xa + dmax - dmin, y1 - y0);
                s64_op_t *op = push(dl, S64_OP_PLANE, target, mark, xa, y0, xb, y1);
                if (!op)
                    return;
                op->plane.plane = p;
                op->plane.u = (int16_t)xa;
                op->plane.v = (int16_t)v;
                op->plane.lines = h + y0;
            }
            return;
        }
    }
    for (int r = 0; r < win->n; r++) {
        if (win->masked & (1 << r))
            continue;
        int xa = win->edges[r], xb = win->edges[r + 1];
        int u = (xa + bg->hofs) & (p->w - 1);
        s64_plane_ensure(&b->planes, p, f->vram, u, v, xb - xa, y1 - y0);
        s64_op_t *op = push(dl, S64_OP_PLANE, target, mark, xa, y0, xb, y1);
        if (!op)
            return;
        op->plane.plane = p;
        op->plane.u = (int16_t)u;
        op->plane.v = (int16_t)v;
    }
}

/* The sprites of one priority class that show on rows [y0, y1), over the unmasked regions of the sprite window. */
static void emit_sprites(s64_builder_t *b, s64_drawlist_t *dl, const s64_line_t *l, int target, int cls, int y0,
                         int y1, const s64_win_t *win) {
    for (int k = 0; k < b->cls_n[cls]; k++) {
        const s64_sprite_t *sp = &b->sprites.spr[b->cls_list[cls][k]];
        int mark = target == S64_SUB ? 1 : (sp->math ? (l->cgadsub >> 4) & 1 : 0);
        /* The image covers screen rows sp->y .. sp->y + size - 1, wrapping at 256: at most two runs. */
        int runs[2][3], nr = 0;                 /* first row, end row, image row of the first */
        int top = sp->y, end = sp->y + sp->size;
        int a = top > y0 ? top : y0, e = end < y1 ? end : y1;
        if (a < e) runs[nr][0] = a, runs[nr][1] = e, runs[nr][2] = a - top, nr++;
        if (end > 256) {
            int e2 = end - 256 < y1 ? end - 256 : y1;
            if (y0 < e2) runs[nr][0] = y0, runs[nr][1] = e2, runs[nr][2] = y0 + 256 - top, nr++;
        }
        for (int k = 0; k < nr; k++) {
            for (int r = 0; r < win->n; r++) {
                if (win->masked & (1 << r))
                    continue;
                int xa = win->edges[r] > sp->x ? win->edges[r] : sp->x;
                int xb = win->edges[r + 1] < sp->x + sp->size ? win->edges[r + 1] : sp->x + sp->size;
                if (xa >= xb)
                    continue;
                s64_op_t *op = push(dl, S64_OP_IMAGE, target, mark, xa, runs[k][0], xb, runs[k][1]);
                if (!op)
                    return;
                op->image.texels = sp->image;
                op->image.stride = sp->size;
                op->image.u = (int16_t)(xa - sp->x);
                op->image.v = (int16_t)runs[k][2];
            }
        }
    }
}

/* Mode 1's priority order, back to front: background layer (0-2) and tile priority, or sprites (-1) and class. */
typedef struct { int8_t layer, prio; } s64_slot_t;
static const s64_slot_t kMode1Bg3High[10] = {
    { 2, 0 }, { -1, 0 }, { -1, 1 }, { 1, 0 }, { 0, 0 }, { -1, 2 }, { 1, 1 }, { 0, 1 }, { -1, 3 }, { 2, 1 },
};
static const s64_slot_t kMode1[10] = {
    { 2, 0 }, { -1, 0 }, { 2, 1 }, { -1, 1 }, { 1, 0 }, { 0, 0 }, { -1, 2 }, { 1, 1 }, { 0, 1 }, { -1, 3 },
};

static void emit_screen(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l, int target,
                        int y0, int y1) {
    uint8_t enabled = target == S64_MAIN ? l->tm : l->ts, windowed = target == S64_MAIN ? l->tmw : l->tsw;
    const s64_slot_t *order = (l->bgmode & 8) ? kMode1Bg3High : kMode1;
    s64_win_t win[5];
    for (int layer = 0; layer < 5; layer++) {
        if (windowed & (1 << layer))
            s64_window_calc(l, layer, &b->view, &win[layer]);
        else
            s64_window_none(layer, &b->view, &win[layer]);
    }
    for (int s = 0; s < 10; s++) {
        int layer = order[s].layer, prio = order[s].prio;
        if (layer < 0) {
            if (enabled & 0x10)
                emit_sprites(b, dl, l, target, prio, y0, y1, &win[4]);
        } else if (enabled & (1 << layer)) {
            int mark = target == S64_SUB ? 1 : (l->cgadsub >> layer) & 1;
            emit_bg(b, dl, f, l, target, mark, layer, prio, layer == 2 ? 2 : 4, y0, y1, &win[layer]);
        }
    }
}

/*
 * One mode 7 line in software (zelda3 snes/ppu.c PpuDrawBackground_mode7, the whole-line path): CGRAM indices, 0
 * transparent. `line` is the output row + 1, as the reference counts it. The arithmetic is the reference's,
 * including its unsigned 32-bit wraparound.
 */
static int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

/*
 * The columns [*xa, *xb) of an unrotated line (of w) whose xpos = xpos0 + x * dx (mod 2^32) is at most 0x3ffff: inside the
 * map when its outside is clipped. Over the line xpos spans less than 2^24 and the inside values come back only
 * every 2^32, so they are one interval: of the two copies [0, 0x3ffff] and [2^32, 2^32 + 0x3ffff] the unwrapped
 * span can meet only the one below its top.
 */
static void m7_inside(uint32_t xpos0, int32_t dx, int w, int *xa, int *xb) {
    int64_t x0 = xpos0, d = dx;
    int64_t top = x0 + (d > 0 ? (w - 1) * d : 0);
    int64_t lo = top >= ((int64_t)1 << 32) ? ((int64_t)1 << 32) : 0, hi = lo + 0x3ffff;
    int64_t a, b;                                   /* lo <= x0 + x * d <= hi for x in [a, b] */
    if (d == 0) {
        a = 0;
        b = (x0 >= lo && x0 <= hi) ? w - 1 : -1;
    } else if (d > 0) {
        a = -floor_div(x0 - lo, d);                 /* ceil((lo - x0) / d) */
        b = floor_div(hi - x0, d);
    } else {
        a = -floor_div(x0 - hi, d);                 /* ceil((hi - x0) / d) */
        b = floor_div(lo - x0, d);
    }
    a = a < 0 ? 0 : a > w ? w : a;
    if (b > w - 1)
        b = w - 1;
    *xa = (int)a;
    *xb = b < a ? (int)a : (int)b + 1;
}

/* A mode 7 line's start and steps, the reference's arithmetic: pixel x reads (xpos + x * dx, ypos + x * dy). */
typedef struct {
    uint32_t xpos, ypos, dx, dy, outside;
    int a, c;
    bool fill, xflip;
} m7_setup_t;

/* line: the picture's row + 1, as the reference counts its own; column 0 is the picture's (the view: v). */
static void m7_setup(const s64_view_t *v, const s64_line_t *l, int line, m7_setup_t *m) {
    line -= v->oy;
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
    m->outside = (l->m7sel & 0x80) ? 0x3ffffu : 0xffffffffu;
    m->fill = (l->m7sel & 0x40) != 0;
    m->xflip = (l->m7sel & 1) != 0;
    /* xpos = sx + a * rx with rx = x (or 255 - x), stepped by addition: the same unsigned 32-bit values. */
    uint32_t rx0 = m->xflip ? 255 : 0;
    m->xpos = sx + (uint32_t)a * rx0;
    m->ypos = sy + (uint32_t)c * rx0;
    m->dx = m->xflip ? (uint32_t)-a : (uint32_t)a;
    m->dy = m->xflip ? (uint32_t)-c : (uint32_t)c;
    m->xpos -= (uint32_t)v->ox * m->dx;
    m->ypos -= (uint32_t)v->ox * m->dy;
    m->a = a;
    m->c = c;
}

static void m7_line(s64_builder_t *bl, const s64_line_t *l, int line, uint8_t *out) {
    m7_setup_t ms;
    m7_setup(&bl->view, l, line, &ms);
    const int w = bl->row;
    uint32_t xpos = ms.xpos, ypos = ms.ypos, dx = ms.dx, dy = ms.dy, outside = ms.outside;
    int a = ms.a, c = ms.c;
    bool fill = ms.fill;
    const uint8_t *map = bl->m7map, *chr = bl->m7chr;
    bl->m7stat.lines++;
    if (c == 0) {
        /* No rotation (the map in perspective): ypos is the line's own, so the line reads one row of the map. The
         * 8-texel rows of the tiles it crosses are gathered once into m7row, indexed by the texel column
         * (xpos >> 8) & 0x3ff = tile * 8 + column within the tile: the same bytes as the loop below. */
        const uint8_t *crow = chr + ((ypos >> 8) & 7) * 8;    /* tile 0's row, for fill */
        uint32_t tk0 = s64_ticks();
        bl->m7stat.rows++;
        bl->m7stat.row_same += bl->m7stat.last_row == (ypos >> 8) + 1;
        bl->m7stat.last_row = (ypos >> 8) + 1;
        bl->m7stat.clip += outside != 0xffffffffu;
        bl->m7stat.magnified += (a < 0 ? -a : a) < 256;
        if (ypos > outside) {                               /* (xpos | ypos) > outside for every pixel */
            for (int x = 0; x < w; x++, xpos += dx)
                out[x] = fill ? crow[(xpos >> 8) & 7] : 0;
            return;
        }
        const uint8_t *mrow = map + ((ypos >> 11) & 0x7f) * 128;
        if (outside != 0xffffffffu) {
            /* The map's outside clipped (M7SEL bit 7: every mode 7 line of zelda3's): ypos is inside, so a pixel is
             * inside when xpos <= 0x3ffff, and those are one interval of columns (m7_inside). Its tiles are
             * gathered (texel columns 0-1023: no wrap), its pixels read the row without a test, and the columns
             * on either side are the outside's: tile 0's row (fill) or transparent. */
            int xa, xb;
            m7_inside(xpos, (int32_t)dx, w, &xa, &xb);
            uint32_t tk1 = tk0;
            if (xa < xb) {
                uint32_t pa = xpos + (uint32_t)xa * dx, pb = xpos + (uint32_t)(xb - 1) * dx;
                int ta = (int)((pa < pb ? pa : pb) >> 11), tb = (int)((pa < pb ? pb : pa) >> 11);
                for (int t = ta; t <= tb; t++)          /* 8 aligned bytes: one 64-bit load and store */
                    memcpy(__builtin_assume_aligned(bl->m7row + t * 8, 8),
                           __builtin_assume_aligned(crow + mrow[t] * 64, 8), 8);
                bl->m7stat.tiles += tb - ta + 1;
                tk1 = s64_ticks();
                const uint8_t *lt = bl->m7row;
                uint32_t xp = pa;
                for (int x = xa; x < xb; x++, xp += dx)
                    out[x] = lt[xp >> 8];
            }
            bl->m7stat.ticks_gather += tk1 - tk0;
            if (fill) {
                for (int x = 0; x < xa; x++)
                    out[x] = crow[((xpos + (uint32_t)x * dx) >> 8) & 7];
                for (int x = xb; x < w; x++)
                    out[x] = crow[((xpos + (uint32_t)x * dx) >> 8) & 7];
            } else {
                memset(out, 0, xa);
                memset(out + xb, 0, w - xb);
            }
            bl->m7stat.ticks_pixels += s64_ticks() - tk1;
            return;
        }
        /* The tiles crossed: xpos's unwrapped range over the line (|w * dx| < 2^24), in tiles; a tile's place
         * in the row is its number & 0x7f, as for the wrapped 32-bit xpos (2^32 is a multiple of 2^18). */
        int64_t p0 = (int64_t)xpos, p1 = p0 + (w - 1) * (int64_t)(int32_t)dx;
        int64_t t0 = (p0 < p1 ? p0 : p1) >> 11, t1 = (p0 < p1 ? p1 : p0) >> 11;
        int n = t1 - t0 + 1 > 128 ? 128 : (int)(t1 - t0 + 1);
        for (int k = 0; k < n; k++) {
            int t = (int)((t0 + k) & 0x7f);         /* 8 aligned bytes: one 64-bit load and store */
            memcpy(__builtin_assume_aligned(bl->m7row + t * 8, 8), __builtin_assume_aligned(crow + mrow[t] * 64, 8), 8);
        }
        bl->m7stat.tiles += n;
        uint32_t tk1 = s64_ticks();
        bl->m7stat.ticks_gather += tk1 - tk0;
        const uint8_t *lt = bl->m7row;
        for (int x = 0; x < w; x++, xpos += dx)
            out[x] = lt[(xpos >> 8) & 0x3ff];
        bl->m7stat.ticks_pixels += s64_ticks() - tk1;
        return;
    }
    for (int x = 0; x < w; x++, xpos += dx, ypos += dy) {
        int tile;
        if ((xpos | ypos) > outside) {
            if (!fill) {
                out[x] = 0;
                continue;
            }
            tile = 0;
        } else {
            tile = map[((ypos >> 11) & 0x7f) * 128 + ((xpos >> 11) & 0x7f)];
        }
        out[x] = chr[tile * 64 + ((ypos >> 8) & 7) * 8 + ((xpos >> 8) & 7)];
    }
}

/* Mode 7's plane for this frame (builder.h): taken at the first line that reads it; NULL, for the rest of the frame
 * too, if the slab has no run of units for it. New units: every tile stale, the margins to be written. */
static uint8_t *m7p_take(s64_builder_t *b) {
    if (b->m7p)
        return b->m7p;
    b->m7p = s64_planes_m7(&b->planes);
    if (!b->m7p) {
        b->m7stat.plane_none++;
        b->m7_only = false;
        return NULL;
    }
    b->m7stat.plane_frames++;
    if (b->planes.m7_allocs != b->m7p_allocs) {
        b->m7p_allocs = b->planes.m7_allocs;
        memset(b->m7p_valid, 0, sizeof(b->m7p_valid));
        b->m7p_some = false;
        b->m7p_margins = true;
    }
    return b->m7p;
}

/* Bits [t0, t1] (0 <= t0 <= t1 <= 127) of a tile row's two masks. */
static inline void m7p_bits(int t0, int t1, uint64_t m[2]) {
    for (int k = 0; k < 2; k++) {
        int a = t0 - k * 64, e = t1 - k * 64;
        if (a < 0) a = 0;
        if (e > 63) e = 63;
        m[k] = a > e ? 0 : (e - a == 63 ? ~0ull : ((1ull << (e - a + 1)) - 1) << a);
    }
}

/* Decode the tiles m (whole pairs) of tile row ty into mode 7's plane, from m7map and m7chr: per texel row, each run
 * of pairs is whole 16-byte cache lines, claimed and then written whole. */
static void m7p_decode(s64_builder_t *b, int ty, const uint64_t m[2]) {
    const uint8_t *mrow = b->m7map + ty * 128;
    uint8_t *base = b->m7p + ty * 8 * S64_M7_STRIDE;
    for (int k = 0; k < 2; k++) {
        for (uint64_t bits = m[k]; bits;) {
            int a = s64_ctz64(bits);
            uint64_t s = bits >> a;
            int n = ~s ? s64_ctz64(~s) : 64 - a;  /* the run's length: even, as are its tiles */
            bits &= ~((n == 64 ? ~0ull : (1ull << n) - 1) << a);
            int t0 = k * 64 + a;
            for (int r = 0; r < 8; r++) {
                uint8_t *d = base + r * S64_M7_STRIDE + t0 * 8;
                const uint8_t *crow = b->m7chr + r * 8;
                s64_claim(d, (unsigned long)n * 8);
                for (int t = 0; t < n; t++)
                    memcpy(__builtin_assume_aligned(d + t * 8, 8),
                           __builtin_assume_aligned(crow + mrow[t0 + t] * 64, 8), 8);
                s64_writeback(d, (unsigned long)n * 8);
            }
        }
    }
}

/* Tiles [t0, t1] of tile row ty, to be read by a line: those not decoded are, in pairs, at once or once the previous
 * frame is drawn (m7p_pending). */
static void m7p_ensure(s64_builder_t *b, int ty, int t0, int t1) {
    uint64_t want[2], stale[2];
    m7p_bits(t0, t1, want);
    stale[0] = want[0] & ~b->m7p_valid[ty][0];
    stale[1] = want[1] & ~b->m7p_valid[ty][1];
    if (!(stale[0] | stale[1]))
        return;                                 /* (most lines, most frames) */
    for (int k = 0; k < 2; k++) {
        stale[k] |= ((stale[k] & 0x5555555555555555ull) << 1) | ((stale[k] & 0xAAAAAAAAAAAAAAAAull) >> 1);
        b->m7p_valid[ty][k] |= stale[k];
        b->m7p_some = true;
        b->m7stat.plane_tiles += (uint64_t)s64_popcount64(stale[k]);
    }
    if (b->planes.defer) {
        b->m7p_pending[ty][0] |= stale[0];
        b->m7p_pending[ty][1] |= stale[1];
        b->m7p_pending_rows[ty >> 6] |= 1ull << (ty & 63);
    } else {
        m7p_decode(b, ty, stale);
    }
}

/* What mode 7's plane left for after the previous frame's drawing: new units' margins, and the tiles listed. */
static void m7p_flush(s64_builder_t *b) {
    if (!b->m7p)
        return;
    uint32_t t0 = s64_now_us();
    if (b->m7p_margins) {
        for (int g = 0; g <= 1024; g++) {       /* before row 0, between rows, after row 1023 */
            uint8_t *d = b->m7p - S64_M7_MARGIN + g * S64_M7_STRIDE;
            s64_claim(d, S64_M7_MARGIN);
            memset(d, 0, S64_M7_MARGIN);
            s64_writeback(d, S64_M7_MARGIN);
        }
        b->m7p_margins = false;
    }
    for (int k = 0; k < 2; k++) {
        for (uint64_t rows = b->m7p_pending_rows[k]; rows; rows &= rows - 1) {
            int ty = k * 64 + s64_ctz64(rows);
            if (b->pulse && !(ty & 7))
                b->pulse();
            m7p_decode(b, ty, b->m7p_pending[ty]);
            b->m7p_pending[ty][0] = b->m7p_pending[ty][1] = 0;
        }
        b->m7p_pending_rows[k] = 0;
    }
    b->us_m7p += s64_now_us() - t0;
}

/*
 * A mode 7 line for the RDP (S64_OP_SCALED): unrotated, the map's outside clipped and transparent, not flipped. Its
 * inside columns [xa, xb) (m7_inside) read texels 0-1023 of one map row, which an RDP texture rectangle steps
 * through exactly as the reference does, given its start in 1/32 texel. So the rectangle
 * starts at the last column xs <= xa where xpos is a multiple of 8 (xpos is a multiple of 64 at column 0), and the
 * texels the columns before xa would read are transparent padding. The texels: the tiles crossed, gathered into
 * the line's row (home) or the frame's span set, a multiple of 8 of them, at most 1024. Returns false, with the
 * reason counted, when the
 * line is to be made on the CPU; true with *xs == *xb when it shows nothing.
 */
static bool m7_scaled(s64_builder_t *bl, const s64_line_t *l, int line, uint8_t *home, s64_op_t *op, int *xs,
                      int *xb) {
    m7_setup_t m;
    m7_setup(&bl->view, l, line, &m);
    const int vw = bl->row;
    int32_t dx = (int32_t)m.dx;
    int why = m.c != 0 ? 0 : m.outside == 0xffffffffu ? 1 : m.xflip ? 2 : (dx <= -8192 || dx >= 8192) ? 3 : -1;
    if (why >= 0) {
        bl->m7stat.cpu_why[why]++;
        return false;
    }
    *xs = *xb = 0;
    if (m.ypos > m.outside) {                       /* every pixel outside */
        if (m.fill) {
            bl->m7stat.cpu_why[4]++;
            return false;
        }
        return true;
    }
    int xa, xe;
    m7_inside(m.xpos, dx, vw, &xa, &xe);
    if (m.fill && (xa > 0 || xe < vw)) {           /* outside pixels show tile 0's row */
        bl->m7stat.cpu_why[4]++;
        return false;
    }
    if (xa >= xe)
        return true;
    int x0 = xa;
    while (x0 > 0 && ((m.xpos + (uint32_t)x0 * m.dx) & 7))
        x0--;                                       /* (x0 = 0 always qualifies: the view's ox is a multiple of 8) */
    /* Texel numbers on the unwrapped line, relative to the inside's copy (m7_inside): inside columns read 0-1023,
     * the padding columns below 0 (dx > 0) or above 1023 (dx < 0). */
    int64_t top = (int64_t)m.xpos + (dx > 0 ? (vw - 1) * (int64_t)dx : 0);
    int64_t lo = top >= ((int64_t)1 << 32) ? ((int64_t)1 << 32) : 0;
    int64_t xr0 = (int64_t)m.xpos + (int64_t)x0 * dx - lo, xr1 = (int64_t)m.xpos + (int64_t)(xe - 1) * dx - lo;
    int64_t ca = (xr0 < xr1 ? xr0 : xr1) >> 8, cb = (xr0 < xr1 ? xr1 : xr0) >> 8;     /* texels read */
    int first = (int)(ca & ~7), w = (int)(((cb + 8) & ~7) - first);    /* whole tiles, padding included */
    int pad = first < 0 ? -first : first + w > 1024 ? first + w - 1024 : 0;
    bl->m7stat.pad_hist[pad == 0 ? 0 : pad <= 8 ? 1 : pad <= 16 ? 2 : pad <= 32 ? 3 : 4]++;
    if (w > 1024) {
        bl->m7stat.cpu_why[5]++;
        return false;
    }
    int own = (w + 15) & ~15;                       /* whole 16-byte cache lines, for s64_claim */
    const uint8_t *texels;
    if (bl->m7_only && pad <= S64_M7_MARGIN && m7p_take(bl)) {
        /* Mode 7's plane holds the texel row ypos >> 8 (0-1023, ypos being inside) with transparent margins: the
         * inside's tiles decoded, the padding read from the margin. */
        int r = (int)(m.ypos >> 8), end = first + w > 1024 ? 1024 : first + w;
        m7p_ensure(bl, r >> 3, first < 0 ? 0 : first >> 3, (end >> 3) - 1);
        texels = bl->m7p + r * S64_M7_STRIDE + first;
        bl->m7stat.plane_lines++;
    } else if (w > vw && bl->m7span_used + own > (int)sizeof(bl->m7span[0])) {
        bl->m7stat.cpu_why[6]++;
        return false;
    } else if (bl->m7last_w && (m.ypos >> 8) == bl->m7last_row && first >= bl->m7last_first &&
               first + w <= bl->m7last_first + bl->m7last_w) {
        texels = bl->m7last_span + (first - bl->m7last_first);  /* the line before's row has them (8-byte aligned) */
        bl->m7stat.span_reused++;
    } else {
        uint8_t *span = home;                       /* the line's own row, unused when the RDP scales it */
        if (w > vw) {
            span = bl->m7span_cur + bl->m7span_used;
            bl->m7span_used += own;
        }
        s64_claim(span, (unsigned long)own);        /* the line's own whole cache lines, written whole: no reads */
        const uint8_t *mrow = bl->m7map + ((m.ypos >> 11) & 0x7f) * 128;
        const uint8_t *crow = bl->m7chr + ((m.ypos >> 8) & 7) * 8;
        for (int c = first; c < first + w; c += 8) {    /* 8 aligned bytes a tile: its row, or transparent padding */
            uint64_t v = 0;
            if (c >= 0 && c < 1024)
                memcpy(&v, __builtin_assume_aligned(crow + mrow[c >> 3] * 64, 8), 8);
            memcpy(__builtin_assume_aligned(span + (c - first), 8), &v, 8);
        }
        s64_writeback(span, w);
        bl->m7last_span = texels = span;
        bl->m7last_row = m.ypos >> 8;
        bl->m7last_first = first;
        bl->m7last_w = w;
    }
    bl->m7stat.scaled++;
    bl->m7stat.span_bytes += w;
    op->scaled.texels = texels;
    op->scaled.w = (int16_t)w;
    op->scaled.ds = (int16_t)dx;
    op->scaled.s = (int32_t)(xr0 - (int64_t)first * 256);
    *xs = x0;
    *xb = xe;
    return true;
}

/* m7_fast's band: the transform but for the scale, worked out once for the lines that share it, and the tiles last made sure of. */
typedef struct {
    bool ok;                    /* clipped, not filled, not flipped */
    bool some;
    uint64_t key;               /* M7X, M7Y, M7HOFS, M7VOFS of the numbers below */
    int ch, cv, xc, yc;
    int ty, t0, t1;             /* m7p_ensure has had tiles t0-t1 of tile row ty (-1: none) */
} m7_fast_t;

/*
 * m7_scaled for the line the maps are made of: M7B and M7C 0, M7A above 0 and only the scale moving from line to line, read from
 * mode 7's plane. The same numbers (m7line_test.c compares the ops) in 32 bits, with a division only where the map's edge
 * is in the line: in 64 bits a line takes 23 us on the console, 5.5 ms of a frame of the wide view's map. False:
 * m7_scaled's.
 */
static bool m7_fast(s64_builder_t *bl, m7_fast_t *q, const s64_line_t *l, int line, s64_op_t *op, int *xs, int *xb) {
    int32_t a = l->m7[0], d = l->m7[3];
    if ((l->m7[1] | l->m7[2]) || a <= 0 || a >= 8192)
        return false;
    uint64_t key;
    memcpy(&key, __builtin_assume_aligned(&l->m7[4], 8), 8);
    if (!q->some || key != q->key) {
        q->some = true;
        q->key = key;
        q->xc = s64_m7_13bit((uint16_t)l->m7[4]);
        q->yc = s64_m7_13bit((uint16_t)l->m7[5]);
        int ch = s64_m7_13bit(l->m7hofs) - q->xc, cv = s64_m7_13bit(l->m7vofs) - q->yc;
        q->ch = (ch & 0x2000) ? (ch | ~1023) : (ch & 1023);
        q->cv = (cv & 0x2000) ? (cv | ~1023) : (cv & 1023);
    }
    const int vw = bl->row;
    *xs = *xb = 0;
    uint32_t ypos = ((uint32_t)(d * (line - bl->view.oy)) & ~63u) + ((uint32_t)(d * q->cv) & ~63u) + (uint32_t)(q->yc * 256);
    if (ypos > 0x3ffff)
        return true;                                /* above or below the map */
    int32_t p0 = ((a * q->ch) & ~63) + q->xc * 256 - bl->view.ox * a, p1 = p0 + (vw - 1) * a;  /* the line's ends: below 2^26 */
    if (p1 < 0 || p0 > 0x3ffff)
        return true;                                /* beside it */
    int x0 = 0, xe = vw;
    if (p0 < 0) {                                   /* from the first column inside back to one the RDP can start at */
        x0 = (int)((uint32_t)(a - 1 - p0) / (uint32_t)a);
        while (x0 > 0 && ((p0 + x0 * a) & 7))
            x0--;
    }
    if (p1 > 0x3ffff)
        xe = (int)((uint32_t)(0x3ffff - p0) / (uint32_t)a) + 1;
    int32_t r0 = p0 + x0 * a, r1 = p0 + (xe - 1) * a;
    int first = (r0 >> 8) & ~7, w = (((r1 >> 8) + 8) & ~7) - first;
    if (w > 1024 || first < -S64_M7_MARGIN || !(bl->m7p || m7p_take(bl)))
        return false;
    int r = (int)(ypos >> 8), ty = r >> 3, t0 = first < 0 ? 0 : first >> 3, t1 = ((first + w) >> 3) - 1;
    if (ty != q->ty || t0 < q->t0 || t1 > q->t1) {
        m7p_ensure(bl, ty, t0, t1);
        q->ty = ty, q->t0 = t0, q->t1 = t1;
    }
    op->scaled.texels = bl->m7p + r * S64_M7_STRIDE + first;
    op->scaled.w = (int16_t)w;
    op->scaled.ds = (int16_t)a;
    op->scaled.s = r0 - first * 256;
    *xs = x0;
    *xb = xe;
    int pad = first < 0 ? -first : 0;
    bl->m7stat.pad_hist[pad == 0 ? 0 : pad <= 8 ? 1 : pad <= 16 ? 2 : pad <= 32 ? 3 : 4]++;
    bl->m7stat.plane_lines++;
    bl->m7stat.scaled++;
    bl->m7stat.span_bytes += w;
    return true;
}

/*
 * Copy again the pages of mode 7's half of video RAM written since the last copy (m7map, m7chr), and make stale the
 * tiles of mode 7's plane whose map entry changed or that show a tile whose pixels changed.
 */
static void m7_refresh(s64_builder_t *b, const uint16_t *vram) {
    uint32_t chr_changed[8] = { 0 };            /* bit per tile (of 256) */
    bool any_chr = false;
    for (int p = 0; p < 8; p++) {
        if (!((b->m7_stale >> p) & 1))
            continue;
        if (b->pulse)
            b->pulse();
        for (int w = p * 2048; w < (p + 1) * 2048; w++) {
            uint16_t v = vram[w];
            uint8_t mb = (uint8_t)v, cb = (uint8_t)(v >> 8);
            if (b->m7map[w] != mb) {            /* map entry w: tile row w >> 7, tile w & 127 */
                b->m7map[w] = mb;
                b->m7p_valid[w >> 7][(w >> 6) & 1] &= ~(1ull << (w & 63));
            }
            if (b->m7chr[w] != cb) {            /* a pixel of tile w >> 6 */
                b->m7chr[w] = cb;
                chr_changed[w >> 11] |= 1u << ((w >> 6) & 31);
                any_chr = true;
            }
        }
    }
    b->m7_stale = 0;
    if (any_chr && b->m7p_some) {                /* (not when nothing is decoded: the first copy, say) */
        for (int i = 0; i < 128 * 128; i++) {
            unsigned t = b->m7map[i];
            if ((chr_changed[t >> 5] >> (t & 31)) & 1)
                b->m7p_valid[i >> 7][(i >> 6) & 1] &= ~(1ull << (i & 63));
        }
    }
}

/*
 * Mode 7's screen: zelda3's order, back to front: backdrop, sprites of classes 0-2, BG1, sprites of class 3.
 * (zelda3 gives BG1 the place of mode 1's BG1 high tiles; on the SNES, sprite classes 1 and 2 are in front of
 * mode 7's BG1. This follows the reference.) Without mosaic each line takes its own transform
 * (f->line[y]): the band's lines may differ there (s64_build_frame). With it the band's lines are all the same.
 */
static void emit_screen_m7(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l,
                           int target, int y0, int y1, bool scale) {
    uint8_t enabled = target == S64_MAIN ? l->tm : l->ts, windowed = target == S64_MAIN ? l->tmw : l->tsw;
    s64_win_t wbg, wobj;
    const int row = b->row;
    if (windowed & 1) s64_window_calc(l, 0, &b->view, &wbg); else s64_window_none(0, &b->view, &wbg);
    if (windowed & 0x10) s64_window_calc(l, S64_LAYER_OBJ, &b->view, &wobj); else s64_window_none(S64_LAYER_OBJ, &b->view, &wobj);
    for (int cls = 0; cls < 3; cls++)
        if (enabled & 0x10)
            emit_sprites(b, dl, l, target, cls, y0, y1, &wobj);
    int size = s64_mosaic_size(l);
    bool mosaic = size > 1 && (l->mosaic & 1);
    uint8_t *rows = b->m7;                  /* row y of the band is at rows + (y - roff) * row */
    int roff = 0;
    if ((enabled & 1) && mosaic) {
        rows = mos_take(b, dl, y0, y1);
        roff = y0;
        if (!rows)
            enabled &= (uint8_t)~1;         /* (fallback rows) */
    }
    if (enabled & 1) {
        int mark = target == S64_SUB ? 1 : l->cgadsub & 1;
        uint32_t tm0 = s64_now_us();
        if (b->m7_stale)
            m7_refresh(b, f->vram);
        /* Lines the RDP scales from their tiles (m7_scaled): on the main screen where the sub screen does not show them
         * too (scale: it draws the main screen's lines again, so they must be made), without mosaic or a window on BG1. The others are made on
         * the CPU; they are consecutive rows of one array (the mode 7 lines, or the mosaic lines), one image op per
         * window region and run of such rows. */
        bool try_scale = scale && target == S64_MAIN && !mosaic && wbg.n == 1 && !wbg.masked && b->view.x0 == 0 &&
                         b->view.x1 == row;
        m7_fast_t quick = { .ok = b->m7_only && (l->m7sel & 0xC3) == 0x80, .ty = -1 };      /* (the band's lines share M7SEL) */
        uint8_t cpu_row[S64_MAX_LINES];
        for (int y = y0; y < y1; y++) {
            if (b->pulse && !(y & 15))
                b->pulse();
            cpu_row[y] = 1;
            if (try_scale) {
                s64_op_t sc;
                int xs, xb;
                if ((quick.ok && m7_fast(b, &quick, &f->line[y], y + 1, &sc, &xs, &xb)) ||
                    m7_scaled(b, &f->line[y], y + 1, b->m7 + y * row, &sc, &xs, &xb)) {
                    cpu_row[y] = 0;
#ifndef N64
                    m7_line(b, &f->line[y], y + 1, b->m7_seen[y]);  /* the PC model's statistics (snapshot_check.c) */
#endif
                    if (xs < xb) {
                        if (dl->n == dl->cap) {
                            dl->overflow++;
                            return;
                        }
                        s64_op_t *op = &dl->ops[dl->n++];       /* (push, without its memset: one a line) */
                        op->kind = S64_OP_SCALED;
                        op->target = S64_MAIN;
                        op->mark = (uint8_t)mark;
                        op->reserved = 0;
                        op->x0 = (int16_t)xs;
                        op->y0 = (int16_t)y;
                        op->x1 = (int16_t)xb;
                        op->y1 = (int16_t)(y + 1);
                        op->scaled = sc.scaled;
                    }
                    continue;
                }
            }
            if (!mosaic) {
                if (target == S64_MAIN || !(l->tm & 1)) {
                    s64_claim(b->m7 + y * row, (unsigned long)row);     /* m7_line writes all of the row */
                    m7_line(b, &f->line[y], y + 1, b->m7 + y * row);    /* the sub screen reuses the main screen's */
#ifndef N64
                    if (target == S64_MAIN)
                        memcpy(b->m7_seen[y], b->m7 + y * row, (size_t)row);
#endif
                }
            } else {
                /* The line at the block's top, sampled at the blocks' columns, region by region; a row in the same
                 * block as the row above is that row again (the band's lines are all the same here). */
                need_drawn(b);
                uint8_t *out = rows + (y - roff) * row, *m7 = b->m7 + y * row;
                int ml = mosaic_line(b, y + 1, size);
                if (y > y0 && ml == mosaic_line(b, y, size)) {
                    memcpy(m7, m7 - row, (size_t)row);
                    memcpy(out, out - row, (size_t)row);
                } else {
                    m7_line(b, l, ml, m7);
                    for (int r = 0; r < wbg.n; r++)
                        mosaic_span(b, out, m7, wbg.edges[r], wbg.edges[r + 1], size, 0, 1023);     /* (no wrap) */
                }
#ifndef N64
                if (target == S64_MAIN)
                    memcpy(b->m7_seen[y], m7, (size_t)row);
#endif
            }
        }
        for (int ya = y0; ya < y1;) {
            if (!cpu_row[ya]) {
                ya++;
                continue;
            }
            int yb = ya + 1;
            while (yb < y1 && cpu_row[yb])
                yb++;
            s64_writeback(rows + (ya - roff) * row, (yb - ya) * row);
            for (int r = 0; r < wbg.n; r++) {
                if (wbg.masked & (1 << r))
                    continue;
                s64_op_t *op = push(dl, S64_OP_IMAGE, target, mark, wbg.edges[r], ya, wbg.edges[r + 1], yb);
                if (!op)
                    return;
                op->image.texels = rows + (ya - roff) * row;
                op->image.stride = (int16_t)row;
                op->image.u = wbg.edges[r];
                op->image.v = 0;
            }
            ya = yb;
        }
        b->us_m7 += s64_now_us() - tm0;
    }
    if (enabled & 0x10)
        emit_sprites(b, dl, l, target, 3, y0, y1, &wobj);
}

/* zelda3's kCwBitsMod: per mode (never, outside, inside, always), the regions that keep colour / allow math. */
static uint8_t region_bits(int mode, uint8_t masked) {
    static const uint8_t kAnd[4] = { 0x00, 0xff, 0xff, 0x00 }, kXor[4] = { 0xff, 0x00, 0xff, 0x00 };
    return (uint8_t)((masked & kAnd[mode]) ^ kXor[mode]);
}

/*
 * Window bands: lines that differ only in the window positions (WH0-WH3 by HDMA: the iris wipes, a band a line, 40-224
 * bands a frame; on the console the largest kind of slow frame after the cells). On each screen either no enabled layer
 * is windowed, or all are (sprites included) and their windows come out the same on each line: then that screen shows
 * its backdrop wherever the window masks, and its layers elsewhere. So the lines are one band: each screen's layers
 * drawn unwindowed over all of it, then on each line its masked spans filled with its backdrop (the main screen's
 * colour 0 and mark, the sub screen's fixed colour and mark), over them. The colour window may move too where
 * preventing does not depend on it (whether math applies is then the same on every line): the band has a colour math op
 * for each run of lines with the same colour window. A screen of which only some layers are windowed, or not alike
 * (WB_MIXED: a circle that closes over the room and leaves BG3): the lines are one band too, the other layers one op
 * each and the windowed ones an op for each run of lines with the same window (emit_screen_runs).
 */
static bool same_win(const s64_win_t *a, const s64_win_t *b) {
    if (a->n != b->n || a->masked != b->masked)
        return false;
    for (int r = 0; r <= a->n; r++)
        if (a->edges[r] != b->edges[r])
            return false;
    return true;
}

enum { WB_NONE = -2, WB_NO = -1 };
#define WB_MIXED WB_NO      /* in a window band: some layers cut by a window, others not, or not alike */

/* A screen's window on line l: WB_NONE when none of its enabled layers is windowed, the layer whose window gives
 * the masked spans when all are and theirs are the same, WB_NO otherwise. */
static int window_screen(const s64_view_t *v, const s64_line_t *l, uint8_t enabled, uint8_t windowed) {
    enabled &= 0x1f;
    if (!(enabled & windowed))
        return WB_NONE;
    if (enabled & ~windowed)
        return WB_NO;
    int first = s64_ctz32(enabled), config = s64_window_config(l, first);
    s64_win_t w0, w;
    w0.n = 0;
    for (int layer = first + 1; layer < 5; layer++) {
        if (!((enabled >> layer) & 1) || s64_window_config(l, layer) == config)
            continue;
        if (!w0.n)
            s64_window_calc_full(l, first, v, &w0);
        s64_window_calc_full(l, layer, v, &w);
        if (!same_win(&w0, &w))
            return WB_NO;
    }
    return first;
}

/* Every enabled layer of the screen has the window settings of the first: window_screen gives the same on every line
 * that differs from l in the positions alone. */
static bool window_screen_fixed(const s64_line_t *l, uint8_t enabled) {
    enabled &= 0x1f;
    int config = -1;
    for (int layer = 0; layer < 5; layer++) {
        if (!((enabled >> layer) & 1))
            continue;
        int c = s64_window_config(l, layer);
        if (config >= 0 && c != config)
            return false;
        config = c;
    }
    return true;
}

/* The line's clipping mode (CGWSEL bits 6-7), or 0 where it changes nothing: it blackens where the colour window masks (mode 2),
 * every layer of the main screen is masked there by the same window, and the backdrop left there is black. So it is
 * with the circle, whose rows would each need a pass of the RSP of their own: with the wide view's 240 of them the CPU
 * would wait 7 ms for room in the RSP's queue. */
static int clip_mode(const s64_line_t *l, uint16_t backdrop) {
    int clip = l->cgwsel >> 6, layers = l->tm & 0x1f;
    if (clip != 2 || (backdrop & 0x7fff) || (layers & ~l->tmw))
        return clip;
    int config = s64_window_config(l, S64_LAYER_COLOR);
    for (int layer = 0; layer < 5; layer++)
        if (((layers >> layer) & 1) && s64_window_config(l, layer) != config)
            return clip;
    return 0;
}

/* A window band where the clipping blackens just what the main screen's one window masks, so that this can be painted black
 * in place of the backdrop, and nothing is left to clip: the circle over a backdrop that is not black. */
static bool clip_painted(const s64_line_t *l) {
    return (l->cgwsel >> 6) == 2 && (l->tm & 0x1f) && !clip_mode(l, 0);
}

/* On all of the line each layer of the main screen is masked, by the same window: it shows its backdrop alone. */
static bool main_closed(const s64_view_t *v, const s64_line_t *l) {
    int layer = l->tmw & l->tm & 0x1f ? window_screen(v, l, l->tm, l->tmw) : WB_NONE;
    if (layer < 0)
        return false;
    s64_win_t w;
    s64_window_calc_full(l, layer, v, &w);
    for (int r = 0; r < w.n; r++)
        if (!((w.masked >> r) & 1) && w.edges[r] < w.edges[r + 1])
            return false;
    return true;
}

/* The end of the window band from row y (at least 4 rows), or y when there is none. */
static int window_band_end(const s64_view_t *v, const s64_frame_t *f, int y) {
    const s64_line_t *l0 = &f->line[y];
    if (s64_forced_blank(l0) || s64_mode(l0) != 1)
        return y;
    int wm = window_screen(v, l0, l0->tm, l0->tmw), ws = window_screen(v, l0, l0->ts, l0->tsw);
    if ((wm == WB_NO || ws == WB_NO) && s64_mosaic_size(l0) > 1 && (l0->mosaic & 15))
        return y;                                   /* mosaic samples from its region's edge: a band a line, as before */
    int prevent = (l0->cgwsel >> 4) & 3;
    bool colour_moves = prevent == 1 || prevent == 2;   /* must then stay put */
    s64_win_t c0, c;
    s64_window_calc(l0, S64_LAYER_COLOR, v, &c0);
    bool fm = wm == WB_MIXED || window_screen_fixed(l0, l0->tm), fs = ws == WB_MIXED || window_screen_fixed(l0, l0->ts);
    int y1 = y + 1;
    while (y1 < f->lines) {
        const s64_line_t *l = &f->line[y1];
        if (!(f->same[y1] & S64_SAME_ALL)) {
            if (!s64_line_same_but_win(l, l0) || (!fm && window_screen(v, l, l->tm, l->tmw) != wm) ||
                (!fs && window_screen(v, l, l->ts, l->tsw) != ws))
                break;
            if (colour_moves) {
                s64_window_calc(l, S64_LAYER_COLOR, v, &c);
                if (!same_win(&c0, &c))
                    break;
            }
        }
        y1++;
    }
    return y1 - y >= 4 ? y1 : y;
}

/*
 * Scroll bands: the warp's wave (a band a line, 2,288 ops without this) sets each line's horizontal scrolls by HDMA.
 * Lines that differ only there are one band; a layer whose scroll moves over it is drawn one op per window region whose
 * rows each read their own scroll (emit_bg, plane.lines; the backend draws them a rectangle a row). The end of the
 * scroll band from row y (at least 4 rows), or y when there is none. Mosaic reads the scroll of its block's line, not
 * each row's: no scroll band where it is on.
 */
static int scroll_band_end(const s64_frame_t *f, int y) {
    const s64_line_t *l0 = &f->line[y];
    if (s64_forced_blank(l0) || s64_mode(l0) != 1 || (s64_mosaic_size(l0) > 1 && (l0->mosaic & 15)))
        return y;
    int y1 = y + 1;
    while (y1 < f->lines && ((f->same[y1] & (S64_SAME_ALL | S64_SAME_BUT_HOFS)) || s64_line_same_but_hofs(&f->line[y1], l0)))
        y1++;
    return y1 - y >= 4 ? y1 : y;
}

/* The scrolls of a scroll band's rows [y0, y1), row by row, of the layers either screen shows: one walk down the 18 KB
 * of lines for all of them, to save cache misses. */
static void scroll_take(s64_builder_t *b, const s64_frame_t *f, const s64_line_t *l0, int y0, int y1) {
    int on[4], n = 0;
    for (int i = 0; i < 4; i++) {
        b->hspan[i].w = 0;
        if (((l0->tm | l0->ts) >> i) & 1)
            on[n++] = i;
    }
    for (int y = y0; y < y1; y++) {
        if (y > y0 && (f->same[y] & S64_SAME_ALL)) {
            for (int k = 0; k < n; k++)
                b->hofs[on[k]][y] = b->hofs[on[k]][y - 1];
        } else {
            const s64_line_t *l = &f->line[y];
            for (int k = 0; k < n; k++)
                b->hofs[on[k]][y] = l->bg[on[k]].hofs;
        }
    }
}

/* A window band's rows y0 to y1 in runs of the same window (b->wrun): layer's (all: over all the view's columns, for every layer
 * alike; else over those the view shows of this one), worked out once for all the layers with its settings. The door
 * circle asks for it three times a row. */
static void window_runs(s64_builder_t *b, const s64_frame_t *f, int layer, bool all, int y0, int y1) {
    bool own = layer == 2 && !all;
    int config = s64_window_config(&f->line[y0], layer) | own << 8;
    if (b->wrun_n && b->wrun_config == config && b->wrun[0].y == y0 && b->wrun[b->wrun_n].y == y1)
        return;
    int n = 0;
    s64_win_t w;
    for (int y = y0; y < y1; y++) {
        if (y > y0 && (f->same[y] & S64_SAME_ALL))
            continue;                               /* (a line the capture copied: the line above's) */
        if (own)
            s64_window_calc(&f->line[y], layer, &b->view, &w);
        else
            s64_window_calc_full(&f->line[y], layer, &b->view, &w);
        if (n && same_win(&w, &b->wrun[n - 1].w))
            continue;
        b->wrun[n].y = (int16_t)y;
        b->wrun[n++].w = w;
    }
    b->wrun[n].y = (int16_t)y1;
    b->wrun_n = n;
    b->wrun_config = config;
}

/*
 * Decode ahead: what a frame soon may show and this one does not. The game loads a layer over some frames while it is
 * off and then turns it on (a room's BG1: 1,856 cells in one frame), moves the scroll by a screen onto a part never
 * shown (the light in dark rooms, every 4 frames until all four screens have been seen), or opens a circle on a room.
 * So for each background, on or off: the picture's rectangle at its scroll now, then the whole plane, BG1's before
 * BG2's before BG3's (the wants are taken from the last). A layer that is off gets its planes here, as it would when it
 * is turned on: only from planes this frame does not use.
 */
static void want_ahead(s64_builder_t *b, const s64_frame_t *f) {
    const s64_line_t *l = &f->line[f->lines / 2];
    if (s64_mode(l) != 1 || b->m7p)
        return;
    s64_plane_t *p[3][2];
    for (int layer = 0; layer < 3; layer++) {
        const s64_bg_t *bg = &l->bg[layer];
        s64_plane_key_t key;
        memset(&key, 0, sizeof(key));
        key.map_base = s64_map_base(bg);
        key.map_size = bg->sc & 3;
        key.bpp = layer == 2 ? 2 : 4;
        key.chr_base = bg->nba;
        for (int prio = 0; prio < 2; prio++) {
            key.prio = (uint8_t)prio;
            p[layer][prio] = layer < 2 && !s64_forced_blank(l) ? s64_plane_get(&b->planes, &key)
                                                              : s64_plane_find(&b->planes, &key);
        }
    }
    for (int i = 5; i >= 0; i--)
        if (p[i >> 1][i & 1])
            s64_plane_want(&b->planes, p[i >> 1][i & 1], 0, 0, p[i >> 1][i & 1]->w, p[i >> 1][i & 1]->h);
    for (int i = 5; i >= 0; i--)
        if (p[i >> 1][i & 1])
            s64_plane_want(&b->planes, p[i >> 1][i & 1], l->bg[i >> 1].hofs, 1 + l->bg[i >> 1].vofs, b->view.width, f->lines);
}

/* emit_bg over a window band, for a layer whose window moves: its cells over the box the window leaves open, then an op for
 * each run of rows with the same window and each of its open regions. No mosaic (window_band_end). */
static void emit_bg_runs(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l, int target, int mark,
                         int layer, int prio, int bpp, int y0, int y1) {
    const s64_bg_t *bg = &l->bg[layer];
    if (layer == 2 && !bg3_rows(b, &y0, &y1))
        return;
    s64_plane_key_t key;
    memset(&key, 0, sizeof(key));
    key.map_base = s64_map_base(bg);
    key.map_size = bg->sc & 3;
    key.bpp = (uint8_t)bpp;
    key.chr_base = bg->nba;
    key.prio = (uint8_t)prio;
    s64_plane_t *p = s64_plane_get(&b->planes, &key);
    if (!p) {
        fallback(dl, y0, y1, S64_FB_UNSUPPORTED);
        return;
    }
    int xa = b->view.width, xb = 0, ya = y1, yb = y0;
    for (int i = 0; i < b->wrun_n; i++) {
        const s64_win_t *w = &b->wrun[i].w;
        for (int r = 0; r < w->n; r++) {
            if (((w->masked >> r) & 1) || w->edges[r] >= w->edges[r + 1])
                continue;
            if (w->edges[r] < xa) xa = w->edges[r];
            if (w->edges[r + 1] > xb) xb = w->edges[r + 1];
            if (b->wrun[i].y < ya) ya = b->wrun[i].y;
            yb = b->wrun[i + 1].y;
        }
    }
    if (xa >= xb)
        return;                                     /* closed on every row */
    s64_plane_ensure(&b->planes, p, f->vram, xa + bg->hofs, ya + 1 + bg->vofs, xb - xa, yb - ya);
    for (int i = 0; i < b->wrun_n; i++) {
        const s64_win_t *w = &b->wrun[i].w;
        int y = b->wrun[i].y;
        for (int r = 0; r < w->n; r++) {
            if (((w->masked >> r) & 1) || w->edges[r] >= w->edges[r + 1])
                continue;
            s64_op_t *op = push(dl, S64_OP_PLANE, target, mark, w->edges[r], y, w->edges[r + 1], b->wrun[i + 1].y);
            if (!op)
                return;
            op->plane.plane = p;
            op->plane.u = (int16_t)((w->edges[r] + bg->hofs) & (p->w - 1));
            op->plane.v = (int16_t)((y + 1 + bg->vofs) & (p->h - 1));
        }
    }
}

/* emit_screen over a window band whose layers' windows differ (WB_MIXED): in its order, the layers with no window on as
 * there, the others a run of rows at a time. */
static void emit_screen_runs(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l, int target,
                             int y0, int y1) {
    uint8_t enabled = target == S64_MAIN ? l->tm : l->ts, windowed = target == S64_MAIN ? l->tmw : l->tsw;
    const s64_slot_t *order = (l->bgmode & 8) ? kMode1Bg3High : kMode1;
    s64_win_t none;
    for (int s = 0; s < 10; s++) {
        int layer = order[s].layer < 0 ? S64_LAYER_OBJ : order[s].layer, prio = order[s].prio;
        if (!(enabled >> layer & 1))
            continue;
        bool cut = (windowed >> layer & 1) && (s64_window_config(l, layer) & 10);   /* window 1 or 2 on */
        if (cut)
            window_runs(b, f, layer, false, y0, y1);
        else
            s64_window_none(layer, &b->view, &none);
        if (layer == S64_LAYER_OBJ) {
            if (!cut)
                emit_sprites(b, dl, l, target, prio, y0, y1, &none);
            for (int i = 0; cut && i < b->wrun_n; i++)
                emit_sprites(b, dl, l, target, prio, b->wrun[i].y, b->wrun[i + 1].y, &b->wrun[i].w);
        } else {
            int mark = target == S64_SUB ? 1 : (l->cgadsub >> layer) & 1, bpp = layer == 2 ? 2 : 4;
            if (cut)
                emit_bg_runs(b, dl, f, l, target, mark, layer, prio, bpp, y0, y1);
            else
                emit_bg(b, dl, f, l, target, mark, layer, prio, bpp, y0, y1, &none);
        }
    }
}

/*
 * A window band's screen: its layers over the box its window leaves open on some row, then its backdrop over the masked
 * spans in that box, rows with the same spans in one fill. The band's first fill has given the rest its backdrop already.
 * (Over the whole band, a door's circle, closed or nearly so, would have a whole room's cells decoded and every layer
 * drawn, to be covered.) The box is the view's columns for emit_screen meanwhile, its layers unwindowed. Its rows go to
 * [*open0, *open1): outside them the screen is the backdrop alone. inside: the backdrop where the window is open, if it is
 * another colour there (clip_painted).
 */
static void window_band_screen(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l, int target,
                               int mark, uint16_t colour, uint16_t inside, int y0, int y1, int *open0, int *open1) {
    *open0 = y0;
    *open1 = y1;
    uint8_t enabled = target == S64_MAIN ? l->tm : l->ts, windowed = target == S64_MAIN ? l->tmw : l->tsw;
    int layer = window_screen(&b->view, l, enabled, windowed);
    if (layer == WB_MIXED) {
        emit_screen_runs(b, dl, f, l, target, y0, y1);
        return;
    }
    s64_line_t lw = *l;                             /* the layers unwindowed */
    lw.tmw = lw.tsw = 0;
    if (layer < 0) {
        emit_screen(b, dl, f, &lw, target, y0, y1);
        return;
    }
    window_runs(b, f, layer, true, y0, y1);
    const int vx0 = b->view.x0, vx1 = b->view.x1;
    int xa = vx1, xb = vx0, ya = y1, yb = y0;
    if (s64_mosaic_size(l) > 1 && (l->mosaic & 15)) {
        xa = vx0, xb = vx1, ya = y0, yb = y1;         /* mosaic samples from its region's edge: drawn whole, as before */
    } else {
        for (int i = 0; i < b->wrun_n; i++) {
            const s64_win_t *w = &b->wrun[i].w;
            for (int r = 0; r < w->n; r++) {
                if (((w->masked >> r) & 1) || w->edges[r] >= w->edges[r + 1])
                    continue;
                if (w->edges[r] < xa) xa = w->edges[r];
                if (w->edges[r + 1] > xb) xb = w->edges[r + 1];
                if (b->wrun[i].y < ya) ya = b->wrun[i].y;
                yb = b->wrun[i + 1].y;
            }
        }
    }
    if (xa >= xb) {                                 /* closed on every row */
        *open1 = y0;
        return;
    }
    *open0 = ya;
    *open1 = yb;
    if (inside != colour) {
        s64_op_t *op = push(dl, S64_OP_FILL, target, mark, xa, ya, xb, yb);
        if (op)
            op->fill.color = inside;
    }
    b->view.x0 = (int16_t)xa;
    b->view.x1 = (int16_t)xb;
    emit_screen(b, dl, f, &lw, target, ya, yb);
    b->view.x0 = (int16_t)vx0;
    b->view.x1 = (int16_t)vx1;
    for (int i = 0; i < b->wrun_n; i++) {
        const s64_win_t *w = &b->wrun[i].w;
        if (b->wrun[i].y < ya || b->wrun[i].y >= yb)
            continue;
        for (int r = 0; r < w->n; r++) {
            int x0 = w->edges[r] > xa ? w->edges[r] : xa, x1 = w->edges[r + 1] < xb ? w->edges[r + 1] : xb;
            if (!((w->masked >> r) & 1) || x0 >= x1)
                continue;
            s64_op_t *op = push(dl, S64_OP_FILL, target, mark, x0, b->wrun[i].y, x1, b->wrun[i + 1].y);
            if (op)
                op->fill.color = colour;
        }
    }
}

static void build_band(s64_builder_t *b, s64_drawlist_t *dl, const s64_frame_t *f, const s64_line_t *l, int y0,
                       int y1, bool win_band, bool scroll_band) {
    s64_band_t *bd = band_open(b, dl, y0, y1);
    const s64_view_t *v = &b->view;
    const int vx0 = v->x0, vx1 = v->x1, vw = v->width;
    b->scroll_now = scroll_band;
    if (scroll_band)
        scroll_take(b, f, l, y0, y1);
    if (s64_forced_blank(l)) {                      /* black, as the reference writes it */
        push(dl, S64_OP_FILL, S64_MAIN, 0, 0, y0, vw, y1);
        s64_op_t *op = push(dl, S64_OP_BRIGHTNESS, S64_MAIN, 0, 0, y0, vw, y1);
        if (op)
            op->brightness.level = 15;
        return;
    }
    int mode = s64_mode(l);
    if (mode != 1 && mode != 7) {
        fallback(dl, y0, y1, S64_FB_MODE);
        return;
    }
    if ((mode == 1 && (l->bgmode & 0xF0)) || (l->setini & 0x4F)) {
        fallback(dl, y0, y1, S64_FB_UNSUPPORTED);
        return;
    }
    /* The colour math first: what it reads decides what is drawn. Does it change anything? Clipping does; math
     * does unless it adds or subtracts black without halving (zelda3's own shortcut: no math layer, or fixed colour
     * 0, no half and no sub-screen layers). */
    if (!win_band && !scroll_band && mode == 1 && !(s64_mosaic_size(l) > 1 && (l->mosaic & 15)) && main_closed(v, l))
        win_band = true;                            /* the rows above and below the circle: a window band, closed */
    bool painted = win_band && clip_painted(l);
    const uint16_t outside = painted ? 0 : f->cgram[0];
    int clip = painted ? 0 : clip_mode(l, f->cgram[0]), prevent = (l->cgwsel >> 4) & 3, add_sub = (l->cgwsel >> 1) & 1;
    uint16_t fixed = (uint16_t)(l->coldata[0] | l->coldata[1] << 5 | l->coldata[2] << 10);
    bool sub_layers = prevent != 3 && add_sub && (l->cgadsub & 0x3f) && l->ts;
    s64_win_t cw;
    s64_window_calc(l, S64_LAYER_COLOR, v, &cw);
    uint8_t keep = region_bits(clip, cw.masked), allow = region_bits(prevent, cw.masked);
    uint8_t all = (uint8_t)((1 << cw.n) - 1);
    bool clips = (keep & all) != all;
    bool math = (l->cgadsub & 0x3f) && (allow & all) && (fixed || ((l->cgadsub >> 6) & 1) || sub_layers);
    /* A window band whose colour window moves: a math op for each run of rows with the same colour window (below);
     * whether math applies does not move (window_band_end), whether it clips may. */
    bool cw_moves = win_band && (clip == 1 || clip == 2 || prevent == 1 || prevent == 2);
    if (cw_moves && !math) {
        s64_win_t w;
        for (int y = y0; y < y1 && !clips; y++) {
            s64_window_calc(&f->line[y], S64_LAYER_COLOR, v, &w);
            uint8_t k = region_bits(clip, w.masked), a = (uint8_t)((1 << w.n) - 1);
            clips = (k & a) != a;
        }
    }
    bd->math = math ? S64_BAND_MATH_FULL : clips ? S64_BAND_MATH_CLIP : S64_BAND_MATH_NONE;

    s64_op_t *op = push(dl, S64_OP_FILL, S64_MAIN, (l->cgadsub >> 5) & 1, vx0, y0, vx1, y1);
    if (op)
        op->fill.color = outside;
    if (vx0 > 0)                                    /* the wide view with nothing beside the room: black, no math (mark 0) */
        push(dl, S64_OP_FILL, S64_MAIN, 0, 0, y0, vx0, y1);
    if (vx1 < vw)
        push(dl, S64_OP_FILL, S64_MAIN, 0, vx1, y0, vw, y1);
    int ma = y0, mb = y1;                           /* the rows where the main screen shows more than its backdrop */
    if (mode == 7) {
        emit_screen_m7(b, dl, f, l, S64_MAIN, y0, y1, !(math && sub_layers && (l->ts & 1)));
    } else if (win_band) {
        window_band_screen(b, dl, f, l, S64_MAIN, (l->cgadsub >> 5) & 1, outside, f->cgram[0], y0, y1, &ma, &mb);
    } else {
        emit_screen(b, dl, f, l, S64_MAIN, y0, y1);
    }

    /* The sub screen: the fixed colour where it shows its backdrop, not halved (mark 0), or everywhere when colour
     * math does not read the sub screen, halved (mark 1). Its layers are drawn only where colour math reads them:
     * where it changes something beyond clipping (math), and there only where it can (sub_layers), as zelda3's
     * reference does. Where math is off they could not show: no pixel is marked, no region allows math, or the
     * math is skipped. */
    op = push(dl, S64_OP_FILL, S64_SUB, !add_sub, vx0, y0, vx1, y1);
    if (op)
        op->fill.color = fixed;
    int sa = y0, sb = y0;                           /* the rows where the sub screen shows more than the fixed colour */
    if (sub_layers && math) {
        sb = y1;
        if (mode == 7) {
            emit_screen_m7(b, dl, f, l, S64_SUB, y0, y1, false);
        } else if (win_band) {
            window_band_screen(b, dl, f, l, S64_SUB, !add_sub, fixed, fixed, y0, y1, &sa, &sb);
        } else {
            emit_screen(b, dl, f, l, S64_SUB, y0, y1);
        }
    }
    /* No math on the rows above and below what the main screen's window leaves open (the door circle: most of the
     * picture, as it closes): only the backdrop is there, and it stays black where it is black and nothing is added to
     * it. Where the backdrop takes part in the math (bit 5), the fixed colour has to be black too, and the rows where the
     * sub screen shows its layers keep their math. */
    if (outside & 0x7fff) {
        ma = y0, mb = y1;
    } else if ((l->cgadsub >> 5) & 1) {
        if (fixed) {
            ma = y0, mb = y1;
        } else if (sa < sb) {
            ma = ma >= mb || sa < ma ? sa : ma;
            mb = sb > mb ? sb : mb;
        }
    }
    if (ma >= mb)
        bd->math = S64_BAND_MATH_NONE;

    if (cw_moves)
        window_runs(b, f, S64_LAYER_COLOR, true, y0, y1);
    for (int i = 0; cw_moves && i < b->wrun_n; i++) {
        /* The math ops of a window band whose colour window moves: a run of rows with one colour window each. */
        cw = b->wrun[i].w;
        int ya = b->wrun[i].y, yb = b->wrun[i + 1].y;
        if (ya >= mb || yb <= ma)
            continue;
        uint8_t k = region_bits(clip, cw.masked), a = region_bits(prevent, cw.masked);
        uint8_t every = (uint8_t)((1 << cw.n) - 1);
        bool c = (k & every) != every;
        op = push(dl, S64_OP_MATH, S64_MAIN, 0, 0, ya, vw, yb);
        if (op) {
            s64_math_t *m = &op->math;
            m->subtract = (l->cgadsub >> 7) & 1;
            m->half = (l->cgadsub >> 6) & 1;
            m->add_sub = (uint8_t)add_sub;
            m->fixed = fixed;
            memcpy(m->win.edges, cw.edges, sizeof(cw.edges));
            m->win.n = cw.n;
            m->win.keep = k;
            m->win.allow = a;
            m->effect = c || math;
            m->clip_only = c && !math;
        }
    }
    op = cw_moves || ma >= mb ? NULL : push(dl, S64_OP_MATH, S64_MAIN, 0, 0, ma, vw, mb);
    if (op) {
        s64_math_t *m = &op->math;
        m->subtract = (l->cgadsub >> 7) & 1;
        m->half = (l->cgadsub >> 6) & 1;
        m->add_sub = (uint8_t)add_sub;
        m->fixed = fixed;
        memcpy(m->win.edges, cw.edges, sizeof(cw.edges));
        m->win.n = cw.n;
        m->win.keep = keep;
        m->win.allow = allow;
        m->effect = clips || math;
        m->clip_only = clips && !math;
    }
    op = push(dl, S64_OP_BRIGHTNESS, S64_MAIN, 0, 0, y0, vw, y1);
    if (op)
        op->brightness.level = (uint8_t)s64_brightness(l);
    bd->level = (uint8_t)s64_brightness(l);
}

void s64_build_frame(s64_builder_t *b, const s64_frame_t *f, s64_drawlist_t *out) {
    out->ops = b->ops;
    out->n = 0;
    out->cap = b->cap;
    out->samples = b->mos_job;
    out->nsamples = 0;
    out->overflow = 0;
    out->fallback_rows = 0;
    out->band = b->band;
    out->nbands = 0;
    b->bands = 0;
    if (b->planes.npending || b->m7p_pending_rows[0] || b->m7p_pending_rows[1])
        s64_fail("builder: s64_build_finish was not called after the last build");
    b->frames++;
    b->view = s64_frame_view(f);
    b->row = b->view.width;
    b->m7 = b->m7_bank[b->frames & 1];
    b->m7span_cur = b->m7span[b->frames & 1];
    b->m7span_used = 0;
    b->m7last_w = 0;
    b->m7p = NULL;
    b->wrun_n = 0;
    b->mos_reads_last = b->mos_reads;
    b->mos_reads = 0;
    b->mos_half = b->mos_from = -1;
    b->mos_used = b->mos_njob = 0;
    b->plane_units = b->mos_rows = b->span_bytes = 0;
    b->m7_stale |= (uint8_t)~f->vram_same_pages;    /* mode 7's pages written since the last build: seen by the watch, */
    for (int p = 0; p < 8; p++)                     /* or listed by the NMI, whose stores go past it (ppu_state.h) */
        if ((uint32_t)(f->vram_nmi_chunks[p >> 1] >> ((p & 1) * 32)))
            b->m7_stale |= (uint8_t)(1u << p);
    if (f->mid_frame_writes) {
        band_open(b, out, 0, f->lines);
        fallback(out, 0, f->lines, S64_FB_MIDFRAME_MEMORY);
        b->band[out->nbands].first = out->n;
        return;
    }
    uint32_t t0 = s64_now_us();
    b->us_m7 = b->us_m7p = 0;
    /* Mode 7's plane only for a frame of mode 7 and blank lines: the planes of another mode's lines could need its
     * units later in the frame. A line the capture marked has the line above's mode. */
    b->m7_only = true;
    for (int y = 0; y < f->lines && b->m7_only; y++) {
        if (y > 0 && (f->same[y] & (S64_SAME_ALL | S64_SAME_BUT_M7 | S64_SAME_BUT_HOFS)))
            continue;
        b->m7_only = s64_forced_blank(&f->line[y]) || s64_mode(&f->line[y]) == 7;
    }
    if (!b->incremental) {
        memset(b->m7p_valid, 0, sizeof(b->m7p_valid));     /* decoded afresh, as the planes' cells */
        b->m7p_some = false;
    }
    b->drawn = !b->overlap;
    b->planes.defer = b->overlap != 0;
    b->planes.pulse = b->pulse;
    s64_planes_frame_begin(&b->planes);
    if (b->incremental)
        s64_planes_sync(&b->planes, f->vram, f->vram_same_pages, f->vram_nmi_chunks);  /* only cells whose
                                                                                             * sources changed */
    else
        s64_planes_invalidate(&b->planes);          /* every cell decoded afresh */
    uint32_t t1 = s64_now_us();
    if (b->pulse)
        b->pulse();
    if (!s64_sprites_build(&b->sprites, f)) {
        band_open(b, out, 0, f->lines);
        fallback(out, 0, f->lines, S64_FB_UNSUPPORTED);
        b->band[out->nbands].first = out->n;
        return;
    }
    uint32_t t2 = s64_now_us();
    memset(b->cls_n, 0, sizeof(b->cls_n));
    for (int k = 127; k >= 0; k--) {             /* reverse evaluation order: the first opaque sprite on top */
        int i = (b->sprites.first + k) & 127;
        const s64_sprite_t *sp = &b->sprites.spr[i];
        if (sp->shown)
            b->cls_list[sp->cls][b->cls_n[sp->cls]++] = (uint8_t)i;
    }
    uint64_t cells0 = b->planes.cells_decoded;
    int next_pulse = 48;
    for (int y = 0; y < f->lines;) {
        if (b->pulse && y >= next_pulse) {
            b->pulse();
            next_pulse = y + 48;
        }
        int y1 = y + 1;
        const s64_line_t *l0 = &f->line[y];
        /* Mode 7 without BG1's mosaic reads the transform line by line (emit_screen_m7), so lines that differ only
         * there are one band: the map in perspective sets a new matrix on every line. */
        /* A line the capture knows to be the line above is l0 again (as the line above is), unread. */
        if (s64_mode(l0) == 7 && !(s64_mosaic_size(l0) > 1 && (l0->mosaic & 1))) {
            while (y1 < f->lines && ((f->same[y1] & (S64_SAME_ALL | S64_SAME_BUT_M7)) ||
                                     s64_line_same_but_m7(&f->line[y1], l0)))
                y1++;
        } else {
            while (y1 < f->lines && ((f->same[y1] & S64_SAME_ALL) || s64_line_same(&f->line[y1], l0)))
                y1++;
        }
        bool win_band = false, scroll_band = false;
        /* (A circle's rows may come in equal pairs or more before the first that differs from the next: at its top, and cut off by the
         * wide view's top edge, where they made 19 bands of one.) */
        if (y1 - y < 8 && y1 < f->lines && b->window_bands) {
            int yw = window_band_end(&b->view, f, y);
            if (yw > y) {
                y1 = yw;
                win_band = true;
            }
        }
        if (!win_band && y1 < f->lines && b->scroll_bands) {
            int ys = scroll_band_end(f, y);
            if (ys > y1) {
                y1 = ys;
                scroll_band = true;
                b->scroll_bands_made++;
            }
        }
        build_band(b, out, f, &f->line[y], y, y1, win_band, scroll_band);
        b->scroll_now = false;
        b->bands++;
        y = y1;
    }
    b->band[out->nbands].first = out->n;
    uint32_t t3 = s64_now_us();
    b->us_sync = t1 - t0;
    b->us_sprites = t2 - t1;
    b->us_bands = t3 - t2;
    if (b->incremental)
        want_ahead(b, f);
    b->cells = (uint32_t)(b->planes.cells_decoded - cells0);
    b->plane_units = 0;
    for (int i = 0; i < S64_PLANES; i++) {
        const s64_plane_t *p = &b->planes.planes[i];
        if (p->valid && p->last_used >= b->planes.frame_start)
            b->plane_units += (uint32_t)(p->w * p->h) >> 16;
    }
    if (b->m7p)
        b->plane_units += S64_M7_UNITS;
    b->span_bytes = (uint32_t)b->m7span_used;
    b->mos_rows = (uint32_t)b->mos_used;
    out->nsamples = b->mos_njob;
}

void s64_build_finish(s64_builder_t *b) {
    s64_planes_flush(&b->planes);
    m7p_flush(b);
    b->planes.defer = false;
    /* The frame's mosaic samples are made from here on: they show what the planes hold now. */
    if (b->mos_half == 0 || b->mos_half == 1)
        for (int i = 0; i < b->mos_nimg[b->mos_half]; i++)
            b->mos_img[b->mos_half][i].writes = b->mos_img[b->mos_half][i].p->writes;
}
