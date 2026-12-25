/*
 * Hand-built RDP command lists (rdplist.h). Commands are written to cached RAM, written back, and handed to the RDP
 * with rdpq_exec(), which points the RDP at them directly.
 *
 * Syncs follow the rules rdpq's autosync applies: SYNC_TILE and SYNC_LOAD before every load (a rectangle before it
 * may still read TMEM; the load before it still uses its tile), SYNC_TILE before changing a descriptor a rectangle
 * may still use, SYNC_PIPE before changing the texture image (rdpq marks SET_TEXTURE_IMAGE as a pipe change). Check
 * a change with rdpq's validator (rdpq_debug_start()) in ares: it reads these lists too. Tile descriptors used:
 *   0 strip draw (line 256, clamped)     1 strip load (line 256)
 *   2 line draw (line = plane width, S wraps)   3 line load
 *   4 blit draw (line = blit width)      5 blit load
 *   6 sample draw (I8)                   7 sample load
 * all at TMEM 0, CI8 (rdpq's palette load uses 7 too, and sets it itself, before them).
 */
#include <libdragon.h>
#include <malloc.h>
#include <string.h>
#include "rdplist.h"
#include "rdpraw.h"

#define NBUF RDPLIST_NBUF
#define BUF_WORDS RDPLIST_BUF_WORDS
#define CLOSE_WORDS 4           /* kept free for the closing syncs */
#define CONTINUE_WORDS 64       /* a list starts in the current buffer's free tail if at least this much is left */

enum { T_STRIP_DRAW, T_STRIP_LOAD, T_LINE_DRAW, T_LINE_LOAD, T_BLIT_DRAW, T_BLIT_LOAD, T_SAMPLE_DRAW, T_SAMPLE_LOAD };

static uint64_t *sMem;
static uint32_t sTag[NBUF];             /* the frame that last used each buffer */
static volatile uint32_t sDone;         /* frames up to this one have finished on the RDP */
static uint32_t sFrame = 1;
static int sNext;
static int sCur = -1;                   /* the buffer the last list ended in */
static uint64_t *sFree;                 /* its first word no list has used */
static uint64_t *sChunk;                /* start of the stretch being written, not yet handed over */
static uint32_t sLoads, sRects, sWords, sHandovers, sOutgrown;
static uint64_t sWaitTicks;                     /* open_buffer's waits for a buffer the RDP still reads */
static bool sHighpri;                   /* rdplist_set_highpri */

void rdplist_set_highpri(bool on) {
    sHighpri = on;
}

/* rdpq_exec in the queue the lists go through. */
static void exec(void *buffer, int size) {
    if (sHighpri)
        rspq_highpri_begin();
    rdpq_exec(buffer, size);
    if (sHighpri)
        rspq_highpri_end();
}

void rdplist_init(void) {
    if (sMem == NULL) {
        sMem = memalign(64, NBUF * BUF_WORDS * 8);
        assertf(sMem != NULL, "rdplist: out of memory");
    }
}

/* libdragon (rspq.c) runs deferred calls, such as release() below, only when something polls for them: its own wait
   loops do, a loop of ours must. Not in a public header at f26e1c1. */
extern bool __rspq_deferred_poll(void);

static void release(void *arg);

static void open_buffer(rdplist_t *l) {
    int i = sNext;
    sNext = (sNext + 1) % NBUF;
    if (sTag[i] == sFrame) {
        /* This frame has used every buffer: it would wait for itself (the warp's wave: a band a line, 2,288 ops, then
         * 216 one-line colour-math pieces in its tail). Everything it wrote is handed over (ensure and rdplist_end
         * submit before a new buffer), so the buffers so far are released as at a frame's end, once the RDP has run
         * them, and the next is waited for below. A deferred call waits for the next SYNC_FULL after it (rspq.c,
         * RSPQ_DCF_WAITRDP) and issues none: the frame's own comes only after this wait, so the release is followed by
         * a SYNC_FULL of its own, in the order a frame's end has them (rdplist_frame_done, then the backend's
         * rdpq_sync_full). Then a NOP hand-over, as before each frame's first list (rdplist_release_hold): nothing held
         * behind that SYNC_FULL when the next list starts. */
        assertf(!sHighpri, "rdplist: a frame outgrew the buffers in the high-priority queue (overlap), where no call "
                "can be deferred");
        rdpq_call_deferred(release, (void *)(uintptr_t)sFrame);
        rdpq_sync_full(NULL, NULL);
        sFrame++;
        rdplist_release_hold();
        sOutgrown++;
    }
    uint64_t t0 = get_ticks();
    if (sTag[i] > sDone) {
        rspq_flush();
    }
    while (sTag[i] > sDone) {
        __rspq_deferred_poll();
        assertf(get_ticks() - t0 < TICKS_FROM_MS(500),
                "rdplist: buffer %d still in use (frame %lu, RDP done to %lu): call rdplist_frame_done() each frame", i,
                (unsigned long)sTag[i], (unsigned long)sDone);
    }
    sWaitTicks += get_ticks() - t0;
    sTag[i] = sFrame;
    sCur = i;
    sChunk = l->at = sMem + i * BUF_WORDS;
    l->end = l->at + BUF_WORDS - CLOSE_WORDS;
    l->claimed = NULL;
}

/*
 * Start in the free tail of the buffer the last list ended in, else in the next buffer. The tail was never handed to
 * the RDP, so an earlier frame still running from the same buffer does not read it; the buffer's tag moves to this
 * frame. A cache line shared with the previous list is written back again with this one, unchanged in that part.
 */
static void open_list(rdplist_t *l) {
    if (sCur >= 0) {
        uint64_t *end = sMem + (sCur + 1) * BUF_WORDS;
        if (end - sFree >= CONTINUE_WORDS + CLOSE_WORDS) {
            sTag[sCur] = sFrame;
            sChunk = l->at = sFree;
            l->end = end - CLOSE_WORDS;
            l->claimed = NULL;
            return;
        }
    }
    open_buffer(l);
}

#ifdef RDPLIST_TRACE
/*
 * For a hang: when a hand-over matches one of rdplist_trace_target[] (buffer, offset in words, length in words), print
 * the end of the hand-over before it, disassembled, on the IS-Viewer. The lists are deterministic, so ares rebuilds the
 * chunk a hung console was reading.
 */
#include <stdio.h>
#include <rdpq_debug.h>
int rdplist_trace_target[RDPLIST_TRACE_N][3];

static void trace(uint64_t *chunk, int words) {
    static uint64_t *prev;
    static int prev_words;
    int at = chunk - sMem;
    for (int k = 0; k < RDPLIST_TRACE_N; k++) {
        const int *t = rdplist_trace_target[k];
        if (at / BUF_WORDS != t[0] || at % BUF_WORDS != t[1] || words != t[2] || !prev) {
            continue;
        }
        int pat = prev - sMem;
        fprintf(stderr, "RL target %d: hand-over %d+%d (%d words); the one before it, %d+%d (%d words), ends:\n", k,
                t[0], t[1], words, pat / BUF_WORDS, pat % BUF_WORDS, prev_words);
        for (uint64_t *p = prev; p < prev + prev_words; p += rdpq_debug_disasm_size(p)) {
            if (p >= prev + prev_words - 320) {
                rdpq_debug_disasm(p, stderr);
            }
        }
        fprintf(stderr, "RL target %d: first words of the hand-over:\n", k);
        for (uint64_t *p = chunk; p < chunk + words && p < chunk + 24; p += rdpq_debug_disasm_size(p)) {
            rdpq_debug_disasm(p, stderr);
        }
    }
    prev = chunk;
    prev_words = words;
}
#endif

static void submit(rdplist_t *l) {
    int words = l->at - sChunk;
    if (words == 0) {
        return;
    }
#ifdef RDPLIST_TRACE
    trace(sChunk, words);
#endif
    data_cache_hit_writeback(sChunk, (words * 8 + 15) & ~15);
    exec(sChunk, words * 8);
    sWords += words;
    sHandovers++;
}

/*
 * The list's cache lines are claimed (Create Dirty Exclusive) before commands are written to them, so a store does
 * not first read the line from RDRAM: whole lines past the one being written, up to a 64-byte boundary past what
 * the caller writes, and never past this buffer. Those lines hold nothing: no list has used them, and the RDP never
 * reads them before they are written and handed over (submit's writeback).
 */
static void claim_ahead(rdplist_t *l, uint64_t *need) {
    uint64_t *from = (uint64_t *)(((uintptr_t)l->at + 15) & ~(uintptr_t)15);
    if (from < l->claimed)
        from = l->claimed;
    uint64_t *to = (uint64_t *)(((uintptr_t)need + 63) & ~(uintptr_t)63);
    uint64_t *lim = l->end + CLOSE_WORDS;               /* the buffer's end */
    if (to > lim)
        to = lim;
    for (uint64_t *p = from; p < to; p += 2)
        __asm__ volatile("cache 0x0D, 0(%0)" : : "r"(p) : "memory");
    l->claimed = to;
}

static inline void ensure(rdplist_t *l, int words) {
    if (l->at + words > l->end) {
        submit(l);
        open_buffer(l);
    }
    if (l->at + words > l->claimed)
        claim_ahead(l, l->at + words);
}

void rdplist_begin(rdplist_t *l, bool copy) {
    assertf(sMem != NULL, "rdplist_init() first");
    memset(l, 0, sizeof(*l));
    l->copy = copy;
    open_list(l);
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_sync_load();
}

void rdplist_end(rdplist_t *l) {
    *l->at++ = rdpraw_sync_pipe();
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_sync_load();
    submit(l);
    sFree = l->at;
    l->at = l->end = NULL;
}

static void release(void *arg) {
    sDone = (uint32_t)(uintptr_t)arg;
}

void rdplist_frame_done(void) {
    rdpq_call_deferred(release, (void *)(uintptr_t)sFrame);
    sFrame++;
}

void rdplist_release_hold(void) {
    static uint64_t nop[2] __attribute__((aligned(16)));    /* RDP command 0x00: no operation */
    static bool ready;
    if (!ready) {
        nop[0] = nop[1] = 0;
        data_cache_hit_writeback(nop, sizeof(nop));
        ready = true;
    }
    exec(nop, 8);
}

void rdplist_reserve(int words) {
    if (words > BUF_WORDS - CLOSE_WORDS)
        words = BUF_WORDS - CLOSE_WORDS;
    if (sCur >= 0 && sMem + (sCur + 1) * BUF_WORDS - sFree < words + CLOSE_WORDS)
        sCur = -1;                              /* open_list: the next buffer */
}

uint32_t rdplist_outgrown(void) {
    return sOutgrown;
}

uint64_t rdplist_take_wait(void) {
    uint64_t t = sWaitTicks;
    sWaitTicks = 0;
    return t;
}

uint32_t rdplist_handovers(void) {
    uint32_t n = sHandovers;
    sHandovers = 0;
    return n;
}

uint32_t rdplist_base(void) {
    return sMem ? PhysicalAddr(sMem) : 0;
}

void rdplist_stats(uint32_t *loads, uint32_t *rects, uint32_t *words) {
    if (loads) *loads = sLoads;
    if (rects) *rects = sRects;
    if (words) *words = sWords;
    sLoads = sRects = sWords = 0;
}

/* ---- state ---- */

static inline void tex_image(rdplist_t *l, const ci8_image_t *img) {
    uint32_t phys = PhysicalAddr(img->pixels);
    if (phys == l->tex_phys && img->width == l->tex_width) {
        return;
    }
    ensure(l, 2);
    *l->at++ = rdpraw_sync_pipe();
    *l->at++ = rdpraw_set_texture_image(FMT_CI8, img->width, phys);
    l->tex_phys = phys;
    l->tex_width = img->width;
}

static void strip_tiles(rdplist_t *l) {
    if (l->strip_tiles) {
        return;
    }
    ensure(l, 4);
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_set_tile(T_STRIP_LOAD, FMT_CI8, 0, 256, 0, 0, 0);
    *l->at++ = rdpraw_set_tile(T_STRIP_DRAW, FMT_CI8, 0, 256, 0, 0, 0);
    *l->at++ = rdpraw_set_tile_size(T_STRIP_DRAW, 0, 0, 256, 8);
    l->strip_tiles = true;
}

static void line_tiles(rdplist_t *l, int pw) {
    if (l->line_pw == pw) {
        return;
    }
    int log2w = __builtin_ctz(pw);
    ensure(l, 4);
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_set_tile(T_LINE_LOAD, FMT_CI8, 0, pw, 0, 0, 0);
    *l->at++ = rdpraw_set_tile(T_LINE_DRAW, FMT_CI8, 0, pw, 0, log2w, 0);
    *l->at++ = rdpraw_set_tile_size(T_LINE_DRAW, 0, 0, pw, 2048 / pw);
    l->line_pw = pw;
}

static void blit_tiles(rdplist_t *l, int line) {
    if (l->blit_line == line) {
        return;
    }
    ensure(l, 4);
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_set_tile(T_BLIT_LOAD, FMT_CI8, 0, line, 0, 0, 0);
    *l->at++ = rdpraw_set_tile(T_BLIT_DRAW, FMT_CI8, 0, line, 0, 0, 0);
    *l->at++ = rdpraw_set_tile_size(T_BLIT_DRAW, 0, 0, line, 2048 / line);
    l->blit_line = line;
}

/* ---- drawing ---- */

/*
 * Before every LOAD_TILE, as rdpq_load_tile_fx's autosync does: SYNC_LOAD (the rectangle before may still read
 * TMEM) and SYNC_TILE (a load rewrites its tile's size, which the load before it still uses).
 */
static inline void load_syncs(rdplist_t *l) {
    l->row = NULL;
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_sync_load();
}

/* One strip piece: plane texels [s, s+w) x [t, t+n) to the screen at (x, y). */
static inline void piece(rdplist_t *l, int s, int t, int w, int n, int x, int y) {
    ensure(l, 5);
    load_syncs(l);
    *l->at++ = rdpraw_load_tile(T_STRIP_LOAD, s, t, s + w, t + n);
    l->at = rdpraw_texrect(l->at, T_STRIP_DRAW, x, y, x + w, y + n, 0, 0, l->copy);
    sLoads++;
    sRects++;
}

void rdplist_plane_rect(rdplist_t *l, const ci8_image_t *p, int x0, int y0, int x1, int y1, int u, int v) {
    if (x0 < 0) {
        u -= x0;
        x0 = 0;
    }
    if (y0 < 0) {
        v -= y0;
        y0 = 0;
    }
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    int pw = p->width, ph = p->height;
    u &= pw - 1;
    v &= ph - 1;
    tex_image(l, p);
    strip_tiles(l);
    /* The pieces across: a load holds 256 texels, and the plane wraps at its right edge. */
    struct { int16_t s, x, w; } pc[4];
    int pieces = 0;
    for (int x = x0, s = u; x < x1; pieces++) {
        int w = pw - s < x1 - x ? pw - s : x1 - x;
        if (w > 256)
            w = 256;
        assertf(pieces < 4, "rdplist_plane_rect: %d wide", x1 - x0);
        pc[pieces].s = (int16_t)s;
        pc[pieces].x = (int16_t)x;
        pc[pieces].w = (int16_t)w;
        x += w;
        s = (s + w) & (pw - 1);
    }
    for (int y = y0, r = v; y < y1;) {
        int n = 8 - (r & 7);                /* to the next multiple of 8 rows: a strip never crosses the plane's bottom */
        if (n > y1 - y) {
            n = y1 - y;
        }
        for (int i = 0; i < pieces; i++)
            piece(l, pc[i].s, r, pc[i].w, n, pc[i].x, y);
        y += n;
        r = (r + n) & (ph - 1);
    }
}

void rdplist_plane_lines(rdplist_t *l, const ci8_image_t *p, int x0, int x1, int y0, int y1, int v, const uint16_t *u,
                         int du) {
    int pw = p->width, ph = p->height;
    int rows = 2048 / pw;
    int w = x1 - x0;
    if (w <= 0) {
        return;
    }
    tex_image(l, p);
    line_tiles(l, pw);
    int end = y0, lo = 0, blk = 0;              /* the block of rows loaded: up to screen row end, from texel lo on */
    for (int y = y0; y < y1; y++) {
        int r = (v + (y - y0)) & (ph - 1);
        int s = (u[y - y0] + du) & (pw - 1);
        ensure(l, 9);
        if (y == end) {
            /* Only the texels these rows show, where none goes round the plane's edge: of a plane 512 wide a row shows
             * half, and the scrolls of a block's four rows lie close together. */
            blk = r & ~(rows - 1);
            end = y + rows - (r - blk) < y1 ? y + rows - (r - blk) : y1;
            int hi = 0;
            lo = pw;
            for (int k = y; k < end; k++) {
                int t = (u[k - y0] + du) & (pw - 1);
                if (t + w > pw) {
                    lo = 0;
                    hi = pw;
                    break;
                }
                lo = t < lo ? t : lo;
                hi = t + w > hi ? t + w : hi;
            }
            lo &= ~7;                           /* whole TMEM words */
            hi = (hi + 7) & ~7;
            load_syncs(l);
            *l->at++ = rdpraw_load_tile(T_LINE_LOAD, lo, blk, hi, blk + rows);
            sLoads++;
        }
        int w1 = pw - s < w ? pw - s : w;   /* the row's texels up to the plane's right edge, then from its left */
        s -= lo;
        l->at = rdpraw_texrect(l->at, T_LINE_DRAW, x0, y, x0 + w1, y + 1, s, r - blk, l->copy);
        sRects++;
        while (w1 < w) {
            int n = w - w1 < pw ? w - w1 : pw;
            l->at = rdpraw_texrect(l->at, T_LINE_DRAW, x0 + w1, y, x0 + w1 + n, y + 1, 0, r - blk, l->copy);
            sRects++;
            w1 += n;
        }
    }
}

void rdplist_raw(rdplist_t *l, const uint64_t *w, int n) {
    ensure(l, n + 1);
    *l->at++ = rdpraw_sync_pipe();
    for (int i = 0; i < n; i++)
        *l->at++ = w[i];
}

void rdplist_set_copy(rdplist_t *l, bool copy) {
    l->copy = copy;
}

/* As rdpq packs them (rsp_rdpq.S): the colour repeated in both halves for a 16-bit target; in fill mode the
 * rectangle's lower-right corner is inclusive (RDPQCmd_RectEx takes a pixel off). */
uint64_t rdplist_fill_color_word(uint16_t c) {
    return rdpraw_cmd(0x37u << 24, ((uint32_t)c << 16) | c);
}

uint64_t rdplist_fill_rect_word(int x0, int y0, int x1, int y1) {
    return rdpraw_cmd((0x36u << 24) | ((((uint32_t)x1 << 2) - 4) & 0xFFF) << 12 | ((((uint32_t)y1 << 2) - 4) & 0xFFF),
                      (((uint32_t)x0 << 2) & 0xFFF) << 12 | (((uint32_t)y0 << 2) & 0xFFF));
}

void rdplist_fill(rdplist_t *l, uint16_t c, int x0, int y0, int x1, int y1) {
    if (x1 <= x0 || y1 <= y0)
        return;                                 /* as rdpq_fill_rectangle */
    ensure(l, 3);
    *l->at++ = rdpraw_sync_pipe();
    *l->at++ = rdplist_fill_color_word(c);
    *l->at++ = rdplist_fill_rect_word(x0, y0, x1, y1);
    sRects++;
}

void rdplist_color_image(rdplist_t *l, const surface_t *s) {
    ensure(l, 2);
    *l->at++ = rdpraw_sync_pipe();
    *l->at++ = rdpraw_set_color_image(surface_get_format(s), s->stride / 2, PhysicalAddr(s->buffer));
}

void rdplist_color_image8(rdplist_t *l, uint8_t *pixels, int width) {
    ensure(l, 2);
    *l->at++ = rdpraw_sync_pipe();
    *l->at++ = rdpraw_set_color_image(FMT_I8, width, PhysicalAddr(pixels));
}

void rdplist_prim_depth(rdplist_t *l, uint16_t z) {
    ensure(l, 1);
    *l->at++ = rdpraw_set_prim_depth(z, 0);
}

void rdplist_blit(rdplist_t *l, const ci8_image_t *img, int s, int t, int w, int h, int x, int y) {
    int line = (w + 7) & ~7;
    if (x < 0) {
        s -= x;
        w += x;
        x = 0;
    }
    if (y < 0) {
        t -= y;
        h += y;
        y = 0;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    tex_image(l, img);
    blit_tiles(l, line);
    ensure(l, 5);
    load_syncs(l);
    *l->at++ = rdpraw_load_tile(T_BLIT_LOAD, s, t, s + w, t + h);
    l->at = rdpraw_texrect(l->at, T_BLIT_DRAW, x, y, x + w, y + h, 0, 0, l->copy);
    sLoads++;
    sRects++;
}

void rdplist_mosaic(rdplist_t *l, const ci8_image_t *img, int h, int s105, int t105, int dsdx, int dtdy, int x0, int y0,
                    int x1, int y1) {
    if (x1 <= x0 || y1 <= y0)
        return;
    tex_image(l, img);
    blit_tiles(l, img->width);
    ensure(l, 5);
    load_syncs(l);
    *l->at++ = rdpraw_load_tile(T_BLIT_LOAD, 0, 0, img->width, h);
    uint32_t xr = (uint32_t)x1 << 2, yr = (uint32_t)y1 << 2;
    if (l->copy) {                              /* copy mode: the lower-right corner inclusive, DsDx 4.0 */
        xr -= 4;
        yr -= 4;
        dsdx = 4 << 10;
    }
    l->at[0] = rdpraw_cmd((0x24u << 24) | ((xr & 0xFFF) << 12) | (yr & 0xFFF),
                          ((uint32_t)T_BLIT_DRAW << 24) | ((((uint32_t)x0 << 2) & 0xFFF) << 12) | (((uint32_t)y0 << 2) & 0xFFF));
    l->at[1] = rdpraw_cmd((((uint32_t)s105 & 0xFFFF) << 16) | ((uint32_t)t105 & 0xFFFF),
                          (((uint32_t)dsdx & 0xFFFF) << 16) | ((uint32_t)dtdy & 0xFFFF));
    l->at += 2;
    sLoads++;
    sRects++;
}

/*
 * The plane shrunk: a texture rectangle steps DsDx = `step` texels a pixel, exactly (whole texels). Down, only the rows it shows
 * are loaded: where `step` of the plane's rows fit the texture image's width (1024 at most) each load takes them as one row of
 * an image that wide, up to TMEM's 2 KB; else a load and a rectangle a row. Across, only the texels it reads, or, where they go
 * round the plane's edge, the whole row, the tile wrapping.
 */
void rdplist_sample(rdplist_t *l, const ci8_image_t *p, int u, int v, int step, int x0, int y0, int x1, int y1) {
    int pw = p->width, ph = p->height;
    u &= pw - 1;
    v &= ph - 1;
    int end = u + (x1 - x0 - 1) * step + 1, lo = 0, line = pw, wrap = __builtin_ctz(pw);
    if (end <= pw) {
        lo = u & ~7;
        line = ((end + 7) & ~7) - lo;
        wrap = 0;
    }
    if (l->sample_line != line || l->sample_wrap != wrap) {
        ensure(l, 4);
        *l->at++ = rdpraw_sync_tile();
        *l->at++ = rdpraw_set_tile(T_SAMPLE_LOAD, FMT_I8, 0, line, 0, 0, 0);
        *l->at++ = rdpraw_set_tile(T_SAMPLE_DRAW, FMT_I8, 0, line, 0, wrap, 0);
        *l->at++ = rdpraw_set_tile_size(T_SAMPLE_DRAW, 0, 0, line, 2048 / line);
        l->sample_line = (uint16_t)line;
        l->sample_wrap = (uint8_t)wrap;
    }
    bool wide = step * pw <= 1024;
    int fit = wide ? 2048 / line : 1;
    for (int y = y0; y < y1;) {
        int m = (ph - v + step - 1) / step;     /* rows before the plane's bottom */
        if (m > y1 - y)
            m = y1 - y;
        ci8_image_t img = *p;
        if (wide) {
            img.pixels += v * pw;
            img.width = (uint16_t)(pw * step);
        }
        tex_image(l, &img);
        for (int j = 0, n; j < m; j += n) {
            n = m - j < fit ? m - j : fit;
            int t = wide ? j : v + j * step;
            ensure(l, 5);
            load_syncs(l);
            *l->at++ = rdpraw_load_tile(T_SAMPLE_LOAD, lo, t, lo + line, t + n);
            l->at = rdpraw_texrect_scaled(l->at, T_SAMPLE_DRAW, x0, y + j, x1, y + j + n, u - lo, 0, (uint32_t)step << 10, 1u << 10);
            sLoads++;
            sRects++;
        }
        y += m;
        v = (v + m * step) & (ph - 1);
    }
}

void rdplist_double16(rdplist_t *l, const void *pixels, int w, int h) {
    rdplist_double16_rows(l, pixels, w, 0, h);
}

void rdplist_double16_rows(rdplist_t *l, const void *pixels, int w, int y0, int y1) {
    int rows = 4096 / (w * 2);                  /* a load fills TMEM */
    ensure(l, 6);
    *l->at++ = rdpraw_sync_pipe();
    *l->at++ = rdpraw_set_texture_image(FMT_RGBA16, w, PhysicalAddr(pixels));
    *l->at++ = rdpraw_sync_tile();
    *l->at++ = rdpraw_set_tile(T_BLIT_LOAD, FMT_RGBA16, 0, w * 2, 0, 0, 0);
    *l->at++ = rdpraw_set_tile(T_BLIT_DRAW, FMT_RGBA16, 0, w * 2, 0, 0, 0);
    *l->at++ = rdpraw_set_tile_size(T_BLIT_DRAW, 0, 0, w, rows);
    l->tex_phys = 0;                            /* the CI8 state above is gone */
    l->blit_line = 0;
    for (int y = y0; y < y1; y += rows) {
        int n = y1 - y < rows ? y1 - y : rows;
        ensure(l, 5);
        load_syncs(l);
        *l->at++ = rdpraw_load_tile(T_BLIT_LOAD, 0, y, w, y + n);
        l->at = rdpraw_texrect_scaled(l->at, T_BLIT_DRAW, 0, y, w * 2, y + n, 0, 0, 1u << 9, 1u << 10);
        sLoads++;
        sRects++;
    }
}

void rdplist_scaled_row(rdplist_t *l, const ci8_image_t *img, int s, int dsdx, int x0, int x1, int y) {
    /* Texels inside the row TMEM holds (the builder points a line on the same texel row into the line before's):
     * drawn from there, nothing loaded. s is s10.5, 16 bits. */
    uint32_t off = l->row ? (uint32_t)(uintptr_t)(img->pixels - l->row) : 0xFFFFFFFFu;
    if (off < l->row_w && off + img->width <= l->row_w && off + img->width < 1024) {
        ensure(l, 2);
        s += (int)off << 5;
    } else {
        tex_image(l, img);
        blit_tiles(l, 1024);                    /* every row fits one TMEM line of 1024: set once, whatever its width */
        ensure(l, 5);
        load_syncs(l);
        *l->at++ = rdpraw_load_tile(T_BLIT_LOAD, 0, 0, img->width, 1);
        l->row = img->pixels;
        l->row_w = img->width;
        sLoads++;
    }
    l->at[0] = rdpraw_cmd((0x24u << 24) | ((((uint32_t)x1 << 2) & 0xFFF) << 12) | (((uint32_t)(y + 1) << 2) & 0xFFF),
                          ((uint32_t)T_BLIT_DRAW << 24) | ((((uint32_t)x0 << 2) & 0xFFF) << 12) | (((uint32_t)y << 2) & 0xFFF));
    l->at[1] = rdpraw_cmd(((uint32_t)s & 0xFFFF) << 16, ((uint32_t)dsdx & 0xFFFF) << 16 | (1u << 10));
    l->at += 2;
    sRects++;
}
