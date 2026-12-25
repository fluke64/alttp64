/* The N64 backend of the shared renderer: see backend.h. */
#include <libdragon.h>
#include <rdpq_constants.h>
#include <stdlib.h>
#include <string.h>
#include "backend.h"
#include "frametrace.h"
#include "cmath.h"
#include "fade.h"
#include "link.h"
#include "rdplist.h"
#include "../render/plane.h"
#include "../render/ppu_state.h"
#include "../render/schedule.h"

/* The render modes, numbered as the schedule's passes (an op's state is target << 3 | mode). */
enum { MODE_NONE, MODE_COPY = S64_PASS_DRAW, MODE_MARK0 = S64_PASS_MARK0, MODE_FILL = S64_PASS_FILL,
       MODE_SCALE = S64_PASS_SCALE, MODE_SAMPLE };

static uint16_t sTlut[256] __attribute__((aligned(16)));
static s64_schedule_t sSched;                   /* the drawing pass's order (schedule.h) */
static uint32_t sQueued;                        /* frames whose layers s64_backend_draw has queued */
static uint32_t sFinished;                      /* frames s64_backend_finish has finished, in order */
static s64_tail_t sTail = S64_TAIL_NOW;         /* s64_backend_set_tail */
static bool sPieces;                            /* s64_backend_set_pieces */
#define OVERLAP (sTail == S64_TAIL_OVERLAP)
/* What a queued frame still needs once its list is gone (the next build reuses it): its tail (backend.h: the
 * colour math and the fade pass; in the chained orders also the fence before them, the RDP's doubling and the
 * closing SYNC_FULL), and how to know its layers are drawn. Two frames can be unfinished at once (backend.h),
 * frame n in sRec[n & 1]. The surfaces are kept by value: the caller's may not outlive the call. */
typedef struct {
    uint32_t n;                                 /* its frame number */
    struct { int16_t y0, lines; uint8_t flags; cmath_window_t win; } math[S64_MAX_LINES];   /* RSP colour math */
    int nmath;
    struct { int16_t y0, lines; uint8_t level; } fade[S64_MAX_LINES];  /* the RSP's fade pass (rsp_fade), by rows */
    int nfade;
    surface_t main, sub, out;
    bool has_out;                               /* the picture goes to out doubled: by the fade pass or the RDP */
    bool rdp_double;                            /* the RDP's doubling list (has_out, no fade pass) */
    bool fenced;                                /* colour math, fade pass or doubling after a fence: layers passes it */
    bool tail_pending;                          /* its tail not yet queued */
    rspq_syncpoint_t layers;                    /* the RSP passes it once the RDP has drawn the layers */
    bool rsp_tail;                              /* overlap: the frame has RSP passes (else its layers finish it) */
    rspq_syncpoint_t done;                      /* overlap: passed after its RSP passes */
} frame_rec_t;
static frame_rec_t sRec[2];
/* The frame's fade drawn by the RDP (15: none): its level is in the TLUT and the fill colours (s64_backend_draw). */
static int sFade = 15;

/* zelda3's brightness (snes/ppu.c PpuBeginDrawing) at 8 bits a channel, cut to 5. */
static uint8_t bright5(int c, int level) { return (uint8_t)((((c << 3) | (c >> 2)) * level / 15) >> 3); }

/* A BGR555 colour with the frame's fade applied (each channel alone, as the CPU's pass would). */
static uint16_t faded(uint16_t bgr) {
    if (sFade == 15)
        return bgr;
    return (uint16_t)(bright5(bgr & 31, sFade) | bright5((bgr >> 5) & 31, sFade) << 5 |
                      bright5((bgr >> 10) & 31, sFade) << 10);
}
static volatile uint32_t sDrawn;                /* frames the RDP and RSP have finished (set by the DP interrupt) */

/* The frame's closing SYNC_FULL has completed: every RDP command before it, and (the queue runs in order) every RSP
 * command, the colour math included. Called from the DP interrupt. */
static void (*sOnDrawn)(uint32_t n);
static void drawn(void *arg) {
    sDrawn = (uint32_t)(uintptr_t)arg;
    ftr_drawn(sDrawn);
    if (sOnDrawn)
        sOnDrawn(sDrawn);
}

void s64_backend_on_drawn(void (*cb)(uint32_t n)) {
    sOnDrawn = cb;
}

uint32_t s64_backend_queued(void) {
    return sQueued;
}

/* Overlap: frames whose layers the RDP has drawn, by the SYNC_FULL that ends each frame's list. */
static volatile uint32_t sLayers;
static void layers_drawn(void *arg) {
    sLayers = (uint32_t)(uintptr_t)arg;
    ftr_drawn(sLayers);
}

void s64_backend_init(void) {
    rdplist_init();
    cmath_init();
    fade_init();
}

static s64_backend_stats_t sStats;
static uint64_t sLap;                           /* the last lap's ticks (lap) */

/* The ticks since the last lap, added to *part. */
static inline void lap(uint64_t *part) {
    uint64_t t = get_ticks();
    *part += t - sLap;
    sLap = t;
}

s64_backend_stats_t s64_backend_stats(void) {
    return sStats;
}

/* A render mode through rdpq: only to capture its RDP commands (capture_modes). */
static void rdpq_mode(int m) {
    if (m == MODE_FILL) {
        rdpq_set_mode_fill(RGBA32(0, 0, 0, 0));
        return;
    }
    if (m == MODE_COPY) {
        rdpq_set_mode_copy(true);
        rdpq_mode_tlut(TLUT_RGBA16);
        return;
    }
    if (m == MODE_SCALE) {
        /* Scaled rows (rdplist_scaled_row): 1-cycle, the nearest texel through the TLUT, index 0 transparent by
         * the alpha compare, no blending. Exact colours; the mark bit is not kept, and no scaled row lies in a band
         * whose colour math reads it (schedule.h). */
        rdpq_set_mode_standard();
        rdpq_mode_tlut(TLUT_RGBA16);
        rdpq_mode_alphacompare(1);
        return;
    }
    if (m == MODE_SAMPLE) {
        /* Mosaic samples (rdplist_sample): 1-cycle, the nearest texel's 8 bits into an 8-bit image as they are. */
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_TEX);
        return;
    }
    /* MODE_MARK0: exact colour, transparency kept, bit 0 written as 0. Combiner alpha = TEX0 x PRIM (0x7F), blender
     * alpha = coverage x combiner alpha, coverage clamp. Raw changes go last: each rdpq_mode_* call recomputes these
     * bits. */
    rdpq_set_mode_standard();
    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_mode_alphacompare(1);
    rdpq_set_prim_color(RGBA32(0, 0, 0, 0x7F));
    rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, TEX0), (TEX0, 0, PRIM, 0)));
    rdpq_change_other_modes_raw(SOM_COVERAGE_DEST_MASK, SOM_COVERAGE_DEST_CLAMP);
    rdpq_change_other_modes_raw(SOM_BLALPHA_MASK, SOM_BLALPHA_CVG_TIMES_CC);
}

/*
 * The frame's layers are one hand-built list (rdplist.h), the render modes and the TLUT's load in it. Those commands
 * are rdpq's own: each mode is set through rdpq once, with markers around it, and the RDP commands rdpq's microcode
 * wrote between the markers are read back from its buffers (uncached RAM) and kept: the last of each kind, since
 * rdpq writes the other modes and the scissor again at each step of a mode. They depend on the target's size (the
 * scissor, whose right edge rdpq moves by the cycle type), so they are captured again when it changes. The fill
 * colour and rectangle are packed here (rdplist_fill) and checked against rdpq's once.
 */
typedef struct {
    uint64_t w[10];
    int n;
} seq_t;
enum { SEQ_TLUT = 0, SEQ_N = 8 };               /* then by mode (MODE_*, all below 8) */
static seq_t sSeq[SEQ_N];
static int sSeqW, sSeqH;                        /* the target size they were captured for */
static uint32_t sCaptures;

extern void *rspq_rdp_dynamic_buffers[2];

static int rdp_op(uint64_t w) { return (int)(w >> 56) & 0x3F; }

/* Queue `what` through rdpq between two markers, wait, and read the commands back; false if they are not in one
 * piece (rdpq changed buffers on the way: the caller tries again). */
static bool capture_once(uint64_t *w, int *n, int max, int what) {
    /* The markers: SET_PRIM_DEPTH (no mode here uses the primitive's depth), a new depth for each capture. */
    uint16_t id = (uint16_t)(++sCaptures * 2 & 0x7FFF);
    rdpq_set_prim_depth_raw(id, 0x4000);
    if (what == SEQ_TLUT) {
        rdpq_tex_upload_tlut(sTlut, 0, 256);
    } else if (what < SEQ_N) {
        rdpq_mode(what);
    } else {                                    /* the check of rdplist_fill: a colour and a rectangle */
        rdpq_set_fill_color(RGBA32(13 << 3, 22 << 3, 5 << 3, 255));
        rdpq_fill_rectangle(3, 5, 200, 100);
    }
    rdpq_set_prim_depth_raw((uint16_t)(id + 1), 0x4000);
    rspq_wait();
    for (int b = 0; b < 2; b++) {
        const volatile uint64_t *p = (const volatile uint64_t *)rspq_rdp_dynamic_buffers[b];
        int words = RDPQ_DYNAMIC_BUFFER_SIZE / 8;
        for (int i = 0; i < words; i++) {
            if (rdp_op(p[i]) != 0x2E || (uint32_t)p[i] != ((uint32_t)id << 16 | 0x4000))
                continue;
            *n = 0;
            for (int k = i + 1; k < words; k++) {
                if (rdp_op(p[k]) == 0x2E && (uint32_t)p[k] == ((uint32_t)(id + 1) << 16 | 0x4000))
                    return true;
                if (*n < max)
                    w[(*n)++] = p[k];
            }
            return false;
        }
    }
    return false;
}

static void capture(seq_t *seq, int what) {
    uint64_t w[48];
    int n = 0, tries = 0;
    while (!capture_once(w, &n, 48, what))
        assertf(++tries < 4, "backend: rdpq's commands for %d not found", what);
    assertf(n > 0 && n < 48, "backend: %d commands captured for %d", n, what);
    /* The last of each kind, in the order of those; syncs dropped (the list writes its own). */
    seq->n = 0;
    for (int i = 0; i < n; i++) {
        int op = rdp_op(w[i]);
        bool last = true;
        for (int k = i + 1; k < n; k++)
            last &= rdp_op(w[k]) != op;
        if (!last || (op >= 0x26 && op <= 0x29))
            continue;
        assertf(seq->n < (int)(sizeof(seq->w) / sizeof(seq->w[0])), "backend: %d kinds of command for %d", seq->n, what);
        seq->w[seq->n++] = w[i];
    }
}

/* rdpq's commands for a w x h 16-bit target (the first frame, and when the target's size changes). */
static void capture_modes(const surface_t *target) {
    static const int kModes[] = { MODE_COPY, MODE_MARK0, MODE_FILL, MODE_SCALE, MODE_SAMPLE };
    rspq_wait();                                /* the frames before, whole */
    rdpq_set_color_image(target);               /* the depth and the scissor rdpq works from */
    capture(&sSeq[SEQ_TLUT], SEQ_TLUT);
    for (unsigned i = 0; i < sizeof(kModes) / sizeof(kModes[0]); i++)
        capture(&sSeq[kModes[i]], kModes[i]);
    rdpq_mode(MODE_FILL);
    seq_t f;
    capture(&f, SEQ_N);
    uint16_t c = (uint16_t)(13 << 11 | 22 << 6 | 5 << 1 | 1);
    const uint64_t kOp = 0x3F00000000000000ull | 0x00FFFFFFFFFFFFFFull;    /* rdpq sets the opcode's top two bits */
    assertf(f.n == 2 && (f.w[0] & kOp) == rdplist_fill_color_word(c) &&
            (f.w[1] & kOp) == rdplist_fill_rect_word(3, 5, 200, 100),
            "backend: rdpq's fill is %016llx %016llx (%d), ours %016llx %016llx", f.w[0], f.w[1], f.n,
            rdplist_fill_color_word(c), rdplist_fill_rect_word(3, 5, 200, 100));
    rspq_wait();
    sSeqW = target->width;
    sSeqH = target->height;
}

/* The render mode into the list. */
static void set_mode(rdplist_t *l, int m) {
    sStats.modes++;
    rdplist_raw(l, sSeq[m].w, sSeq[m].n);
    rdplist_set_copy(l, m == MODE_COPY);
}

/* A BGR555 colour filled by the RDP, `mark` in bit 0. Fill mode is set only when not already on (*mode). */
static void fill16(rdplist_t *l, int *mode, int x0, int y0, int x1, int y1, uint16_t bgr, int mark) {
    bgr = faded(bgr);
    int r = bgr & 31, g = (bgr >> 5) & 31, b = (bgr >> 10) & 31;
    if (*mode != MODE_FILL) {
        set_mode(l, MODE_FILL);
        *mode = MODE_FILL;
    }
    rdplist_fill(l, (uint16_t)(r << 11 | g << 6 | b << 1 | (mark ? 1 : 0)), x0, y0, x1, y1);
    sStats.fills++;
}

static cmath_window_t cmath_window(const s64_cwin_t *w, int width) {
    cmath_window_t c;
    for (int i = 0; i < 4; i++)
        c.edge[i] = (uint16_t)(i + 1 < w->n ? w->edges[i + 1] : width);
    for (int i = 0; i < 5; i++) {
        int bits = 0;
        if (i < w->n) {
            if (!((w->keep >> i) & 1)) bits |= CMATH_CLIP;
            if (!((w->allow >> i) & 1)) bits |= CMATH_PREVENT;
        }
        c.region[i] = (uint8_t)bits;
    }
    return c;
}

/* Band c's colour-math op, if its colour math is `kind`. */
/* The band's colour math ops of this kind of band, one at a time from *k (start it at the band's first op): a band
 * has one, or one for each run of rows with the same colour window (the builder's window bands). */
static const s64_op_t *band_math(const s64_drawlist_t *dl, int c, int kind, int *k) {
    if (dl->band[c].math != kind)
        return NULL;
    for (; *k < dl->band[c + 1].first; (*k)++)
        if (dl->ops[*k].kind == S64_OP_MATH)
            return &dl->ops[(*k)++];
    return NULL;
}

/*
 * The RSP's passes, in pieces of at most `piece` lines: the colour math, then the fade, each run of rows at its level, from main
 * into out doubled (in place of the RDP's doubling), or in place where main is the picture shown. There (8:7, the wide view)
 * rows with both get them in one pass (cmath_band_faded): two over the wide view's 76,800 pixels take 8.6 ms of the
 * frame's 16.7.
 */
static void queue_passes(frame_rec_t *rec, int piece) {
    const surface_t *m = &rec->main, *s = &rec->sub, *o = rec->has_out ? &rec->out : m;
    static uint8_t level[S64_MAX_LINES];            /* one pass: the rows still to fade, 15 none */
    bool one = !rec->has_out && rec->nmath && rec->nfade;
    if (one) {
        memset(level, 15, sizeof(level));
        for (int i = 0; i < rec->nfade; i++)
            memset(level + rec->fade[i].y0, rec->fade[i].level, (size_t)rec->fade[i].lines);
    }
    for (int i = 0; i < rec->nmath; i++) {
        sStats.math_bands++;
        for (int y = rec->math[i].y0, end = y + rec->math[i].lines, n; y < end; y += n) {
            int lv = 15;
            n = end - y < piece ? end - y : piece;
            if (one) {
                lv = level[y];
                for (int k = 0; k < n; k++) {
                    if (level[y + k] != lv)
                        n = k;
                    else
                        level[y + k] = 15;
                }
            }
            cmath_band_faded((uint8_t *)m->buffer + y * m->stride, m->stride, (const uint8_t *)s->buffer + y * s->stride,
                             s->stride, n, rec->math[i].flags, &rec->math[i].win, lv);
        }
    }
    for (int i = 0; i < rec->nfade; i++) {
        sStats.fade_bands++;
        for (int y = rec->fade[i].y0, end = y + rec->fade[i].lines, n; y < end; y += n) {
            n = end - y < piece ? end - y : piece;
            if (one) {
                if (level[y] == 15) {               /* done with its colour math */
                    n = 1;
                    continue;
                }
                for (int k = 1; k < n; k++)
                    if (level[y + k] == 15)
                        n = k;
            }
            fade_band((const uint8_t *)m->buffer + y * m->stride, m->stride, (uint8_t *)o->buffer + y * o->stride, o->stride, n,
                      rec->fade[i].level, rec->has_out ? S64_FADE_TWICE : m->width > 256 ? FADE_WIDE : 0);
        }
    }
}

/*
 * A frame's tail, after its layers. What follows reads what the RDP drew: the RSP's colour math (both screens), the
 * doubling (main, as a texture). One fence before them: rdpq_fence's SYNC_FULL, and the RSP waits for the RDP to go
 * idle. rdpq holds back every RDP command queued behind a SYNC_FULL until something releases them, and a hand-built
 * list started right after held commands is a pattern that hangs the RDP. So the doubling's target and mode go before
 * the fence, and after it come only the RSP's bands and the doubling's list, with nothing held. Queued late, only RSP
 * work (the next frame's sound) comes between the layers and the tail.
 */
static void queue_tail(frame_rec_t *rec) {
    ftr_mark(rec->n, FTR_TAILQ);
    if (OVERLAP) {
        /* Only RSP work, on this frame's set of screens: the wait for the RDP to finish its layers (the list's
         * SYNC_FULL: the RDP is idle after it until the next frame's list, which the CPU hands over only once it
         * has seen these layers drawn), the passes, a syncpoint. The passes go in pieces of PIECE lines: the next
         * frame's layers come through the high-priority queue, which the RSP turns to between two commands. */
        enum { PIECE = 32 };
        rspq_write(RDPQ_OVL_ID, RDPQ_CMD_WAIT_IDLE);
        /* Passed once the RSP is past the wait: s64_backend_wait_layers waits for this, not for the SYNC_FULL's
         * interrupt, so the next frame's list is never handed over while this wait is still ahead in the queue.
         * (It would start the RDP again; the wait would then last until that list's SYNC_FULL, which comes through the
         * high-priority queue only between two commands: never.) */
        rec->layers = rspq_syncpoint_new();
        ftr_expect(rec->n, FTR_LAYERS, rec->layers);
        queue_passes(rec, PIECE);
        rec->done = rspq_syncpoint_new();
        ftr_expect(rec->n, FTR_PASSES, rec->done);
        rec->tail_pending = false;
        return;
    }
    if (rec->rdp_double) {
        rdpq_set_color_image(&rec->out);
        rdpq_set_mode_standard();                   /* 1-cycle, point sampled, no blending: each texel as it is */
        rdpq_mode_tlut(TLUT_NONE);
    }
    if (rec->fenced) {
        rdpq_fence();
        /* Passed once the RDP is idle: the layers are drawn, and nothing reads the planes', images' and mode 7
         * lines' texels or the TLUT any more (s64_backend_wait_layers). An RSP command: nothing for the RDP. */
        rec->layers = rspq_syncpoint_new();
        ftr_expect(rec->n, FTR_LAYERS, rec->layers);
    }
    const surface_t *m = &rec->main, *s = &rec->sub;
    if (sPieces && rec->rdp_double && rec->nmath && !rec->nfade) {
        /* pieces=1: the RDP doubles while the RSP does the colour math. The rows no band covers are doubled first; then
         * each band in pieces of PIECE lines, each piece's doubling handed over as soon as its colour math is done,
         * while the RSP goes on to the next. The chain after the layers is the colour math and the last piece's
         * doubling, not the colour math and then the whole doubling (3.5 + 3.5 ms). The same commands, split by rows:
         * the same pixels (rdplist_double16_rows). */
        enum { PIECE = 32 };
        uint8_t covered[S64_MAX_LINES] = { 0 };
        int rows = m->height < S64_MAX_LINES ? m->height : S64_MAX_LINES;
        for (int i = 0; i < rec->nmath; i++)
            for (int y = rec->math[i].y0; y < rec->math[i].y0 + rec->math[i].lines && y < rows; y++)
                covered[y] = 1;
        rdplist_t d;
        rdplist_begin(&d, false);
        for (int y = 0; y < rows;) {
            int y1 = y;
            while (y1 < rows && covered[y1] == covered[y])
                y1++;
            if (!covered[y])
                rdplist_double16_rows(&d, m->buffer, m->width, y, y1);
            y = y1;
        }
        rdplist_end(&d);
        /* A doubling list for each PIECE rows or so, not for each band: the door circle's colour window is a band every
         * row or two, and 75 lists of a row or two would take the CPU 8 ms. */
        int da = -1, db = -1;                       /* rows whose colour math is queued and doubling is not */
        for (int i = 0; i < rec->nmath; i++) {
            sStats.math_bands++;
            for (int y = rec->math[i].y0, left = rec->math[i].lines; left > 0; y += PIECE, left -= PIECE) {
                int n = left < PIECE ? left : PIECE;
                if (da >= 0 && (y != db || db - da + n > PIECE)) {
                    rdplist_begin(&d, false);
                    rdplist_double16_rows(&d, m->buffer, m->width, da, db);
                    rdplist_end(&d);
                    da = -1;
                }
                cmath_band((uint8_t *)m->buffer + y * m->stride, m->stride,
                           (const uint8_t *)s->buffer + y * s->stride, s->stride, n, rec->math[i].flags,
                           &rec->math[i].win);
                if (da < 0)
                    da = y;
                db = y + n;
            }
        }
        if (da >= 0) {
            rdplist_begin(&d, false);
            rdplist_double16_rows(&d, m->buffer, m->width, da, db);
            rdplist_end(&d);
        }
        if (ftr_on())
            ftr_expect(rec->n, FTR_PASSES, rspq_syncpoint_new());
        rdplist_frame_done();
        rdpq_sync_full(drawn, (void *)(uintptr_t)rec->n);
        rec->tail_pending = false;
        return;
    }
    queue_passes(rec, S64_MAX_LINES);               /* (rsp_fade) */
    if (ftr_on() && (rec->nmath || rec->nfade))
        ftr_expect(rec->n, FTR_PASSES, rspq_syncpoint_new());   /* trace builds only: the RSP's passes done */
    if (rec->rdp_double) {
        /* The picture doubled into out: each pixel twice, side by side (rdplist_double16). The RSP's colour math
         * runs first: the queue runs in order. */
        rdplist_t d;
        rdplist_begin(&d, false);
        rdplist_double16(&d, m->buffer, m->width, m->height);
        rdplist_end(&d);
    }
    rdplist_frame_done();                           /* the frame's lists are recycled once its SYNC_FULL is done */
    rdpq_sync_full(drawn, (void *)(uintptr_t)rec->n);
    rec->tail_pending = false;
}

/* A PLANE op down to row y1: strips of up to 8 rows of one row of cells, each only as wide as it is not known empty
 * (s64_plane_span). A scroll band's rows (plane.lines) read their own scrolls; those with the same one make strips too
 * (most do: a room whose HDMA writes one scroll 224 times but for a few rows), the others go a rectangle a row. */
static void draw_plane(rdplist_t *l, const s64_op_t *op, int y1) {
    const s64_plane_t *p = op->plane.plane;
    const uint16_t *lines = op->plane.lines;
    ci8_image_t img = { p->texels, (uint16_t)p->w, (uint16_t)p->h };
    int singles = -1;                               /* the first of the rows not yet drawn, each alone with its scroll */
    for (int y = op->y0; y < y1;) {
        int r = op->plane.v + y - op->y0, n = 8 - (r & 7), u = op->plane.u, xa, xb;
        if (n > y1 - y)
            n = y1 - y;
        if (lines) {
            const uint16_t *s = lines + (y - op->y0);
            int k = 1;
            while (k < n && s[k] == s[0])
                k++;
            n = k;
            u += s[0];
        }
        bool shown = s64_plane_span(p, u, r, op->x0, op->x1, &xa, &xb);
        if (lines && n == 1 && shown) {
            if (singles < 0)
                singles = y;
            y++;
            continue;
        }
        if (singles >= 0) {
            rdplist_plane_lines(l, &img, op->x0, op->x1, singles, y, op->plane.v + singles - op->y0,
                                lines + (singles - op->y0), op->plane.u);
            singles = -1;
        }
        if (shown)
            rdplist_plane_rect(l, &img, xa, y, xb, y + n, u + xa - op->x0, r);
        y += n;
    }
    if (singles >= 0)
        rdplist_plane_lines(l, &img, op->x0, op->x1, singles, y1, op->plane.v + singles - op->y0,
                            lines + (singles - op->y0), op->plane.u);
}

void s64_backend_draw(const s64_drawlist_t *dl, const uint16_t *cgram, surface_t *main, surface_t *sub,
                      surface_t *out) {
    ftr_mark(sQueued + 1, FTR_DRAW);
    s64_backend_tail();                             /* the last frame's tail, if not yet queued */
    if (OVERLAP)
        s64_backend_wait_layers();                  /* the last frame's layers: this frame's list follows them */
    uint64_t t_start = sLap = get_ticks();
    assertf(sQueued - sFinished <= 1, "backend: frame %lu queued with %lu unfinished (finish them in order)",
            (unsigned long)(sQueued + 1), (unsigned long)(sQueued - sFinished));
    frame_rec_t *rec = &sRec[(sQueued + 1) & 1];
    bool rsp_math = false, clip_math = false, dim = false;
    int level = -1;                                 /* the frame's one brightness level; -2: its lines differ */
    for (int c = 0; c < dl->nbands; c++) {
        const s64_band_t *bd = &dl->band[c];
        rsp_math |= bd->math == S64_BAND_MATH_FULL;
        clip_math |= bd->math == S64_BAND_MATH_CLIP;
        int lv = bd->level;
        level = level == -1 ? lv : (level == lv ? level : -2);
        dim |= lv != 15;
    }
    /* A fade (one level below 15 for the whole frame) without colour math on the RSP: every final pixel is a
     * palette colour, a fill colour or black, so the RDP draws it faded: the level goes into the TLUT and the fill
     * colours. Any other frame with a level below 15 (a fade under colour math, or lines at different levels) is
     * drawn at 15 and faded by the RSP's pass after the colour math, at 5 bits a channel as the RDP's fades. */
    sFade = (level >= 0 && level < 15 && !rsp_math) ? level : 15;
    bool fade_pass = dim && sFade == 15;
    /* Overlap: the doubled picture is always the fade pass's (at 15 where nothing fades, or the RDP drew the fade):
     * the RDP goes straight on to the next frame's layers. */
    bool rsp_double = OVERLAP && out != NULL;
    rec->nfade = 0;
    if (fade_pass || rsp_double) {
        /* Runs of rows at one level. Doubled into out, every row goes through the pass (the RDP's doubling is not
         * queued), rows outside the bands at 15; in place, only the rows below 15. */
        int y = 0, rows = main->height;
        for (int c = 0; c <= dl->nbands; c++) {
            int y0 = c < dl->nbands ? dl->band[c].y0 : rows, lv = c < dl->nbands && fade_pass ? dl->band[c].level : 15;
            int y1 = c < dl->nbands ? dl->band[c].y1 : rows;
            for (int pass = 0; pass < 2; pass++) {      /* the gap before the band at 15, then the band */
                int a = pass ? y0 : y, b = pass ? y1 : y0, l = pass ? lv : 15;
                if (a > rows) a = rows;
                if (b > rows) b = rows;
                if (b <= a || (l == 15 && !out))
                    continue;
                if (rec->nfade && rec->fade[rec->nfade - 1].level == l &&
                    rec->fade[rec->nfade - 1].y0 + rec->fade[rec->nfade - 1].lines == a) {
                    rec->fade[rec->nfade - 1].lines = (int16_t)(rec->fade[rec->nfade - 1].lines + (b - a));
                } else {
                    rec->fade[rec->nfade].y0 = (int16_t)a;
                    rec->fade[rec->nfade].lines = (int16_t)(b - a);
                    rec->fade[rec->nfade].level = (uint8_t)l;
                    rec->nfade++;
                }
            }
            if (y1 > y)
                y = y1;
        }
    }
    if (sFade == 15) {
        for (int i = 0; i < 256; i++) {
            uint16_t c = cgram[i];
            sTlut[i] = (uint16_t)((c & 31) << 11 | ((c >> 5) & 31) << 6 | ((c >> 10) & 31) << 1 | 1);
        }
    } else {
        uint8_t lut[32];                            /* faded() a channel at a time, without its divisions */
        for (int v = 0; v < 32; v++)
            lut[v] = bright5(v, sFade);
        for (int i = 0; i < 256; i++) {
            uint16_t c = cgram[i];
            sTlut[i] = (uint16_t)(lut[c & 31] << 11 | lut[(c >> 5) & 31] << 6 | lut[(c >> 10) & 31] << 1 | 1);
        }
    }
    sTlut[0] = 0;
    data_cache_hit_writeback(sTlut, sizeof(sTlut));
    lap(&sStats.t_prep);

    /* The drawing pass in the schedule's order: few state changes, ops that continue each other merged. */
    if (sSched.cap < dl->cap) {
        free(sSched.steps);
        sSched.steps = malloc(sizeof(s64_step_t) * dl->cap);
        assertf(sSched.steps != NULL, "backend: out of memory");
        sSched.cap = dl->cap;
    }
    s64_schedule(&sSched, dl);
    sStats.merged += sSched.merged;
    lap(&sStats.t_sched);

    /* The layers: one list, one buffer for the RDP (rdplist.h). The target, the TLUT's load, each render mode and
     * the fills are in it, so nothing here is work for the RSP but the hand-over. */
    if (main->width != sSeqW || main->height != sSeqH)
        capture_modes(main);
    rdplist_set_highpri(OVERLAP);                   /* overlap: ahead of the last frame's RSP passes */
    rdplist_release_hold();                         /* nothing held behind the last SYNC_FULL (rdplist.h) */
    static int sListWords = RDPLIST_BUF_WORDS;      /* the last frame's, as the room to ask for */
    int sampling = 0;                               /* the samples' words, at most */
    for (int i = 0; i < dl->nsamples; i++)
        sampling += 5 * (dl->samples[i].y1 - dl->samples[i].y0) + 10;
    rdplist_reserve(sListWords + sListWords / 4 + 64 + sampling);
    int target = S64_MAIN, mode = MODE_NONE;
    rdplist_t l;
    rdplist_begin(&l, false);
    const uint64_t *list_from = l.at;
    rdplist_color_image(&l, main);
    rdplist_raw(&l, sSeq[SEQ_TLUT].w, sSeq[SEQ_TLUT].n);
    if (dl->nsamples) {
        /* The mosaic's samples (drawlist.h), before all that draws from them. The scissor is the screens', which holds
         * every image of samples: at least 2 of a screen's pixels a sample. */
        set_mode(&l, MODE_SAMPLE);
        const uint8_t *image = NULL;
        for (int i = 0; i < dl->nsamples; i++) {
            const s64_sample_t *j = &dl->samples[i];
            ci8_image_t p = { j->plane->texels, (uint16_t)j->plane->w, (uint16_t)j->plane->h };
            if (j->texels != image)
                rdplist_color_image8(&l, j->texels, j->stride);
            image = j->texels;
            rdplist_sample(&l, &p, j->u, j->v, j->step, j->x0, j->y0, j->x1, j->y1);
        }
        rdplist_color_image(&l, main);
    }
    sStats.lists++;
    lap(&sStats.t_lists);
    for (int i = 0; i < sSched.n; i++) {
        const s64_op_t *op = &dl->ops[sSched.steps[i].op];
        int y1 = sSched.steps[i].y1;                /* beyond op->y1 where later ops were merged into it */
        int want = sSched.steps[i].need & 7;
        if (op->target != target) {
            rdplist_color_image(&l, op->target == S64_SUB ? sub : main);
            target = op->target;
            sStats.targets++;
        }
        if (want == MODE_FILL) {
            fill16(&l, &mode, op->x0, op->y0, op->x1, y1, op->fill.color, op->mark);
            continue;
        }
        if (want != mode) {
            set_mode(&l, want);
            mode = want;
        }
        sStats.draws++;
        if (op->kind == S64_OP_SCALED) {
            ci8_image_t img = { op->scaled.texels, (uint16_t)op->scaled.w, 1 };
            rdplist_scaled_row(&l, &img, op->scaled.s >> 3, op->scaled.ds * 4, op->x0, op->x1, op->y0);
        } else if (op->kind == S64_OP_MOSAIC) {     /* builder.c, mosaic_rdp: never merged (schedule.c) */
            ci8_image_t img = { op->mosaic.texels, (uint16_t)op->mosaic.stride, (uint16_t)op->mosaic.h };
            rdplist_mosaic(&l, &img, op->mosaic.h, op->mosaic.s >> 5, op->mosaic.t >> 5, op->mosaic.ds, op->mosaic.dt,
                           op->x0, op->y0, op->x1, op->y1);
        } else if (op->kind == S64_OP_PLANE) {
            draw_plane(&l, op, y1);
        } else {
            int w = op->x1 - op->x0, h = y1 - op->y0;
            ci8_image_t img = { op->image.texels, (uint16_t)op->image.stride, (uint16_t)(op->image.v + h) };
            int rows = 2048 / ((w + 7) & ~7);       /* a load holds 2 KB */
            for (int r = 0; r < h; r += rows) {
                int n = h - r < rows ? h - r : rows;
                rdplist_blit(&l, &img, op->image.u, op->image.v + r, w, n, op->x0, op->y0 + r);
            }
        }
    }

    /* Colour math that only clips: its regions to black by the RDP, after the layers (bands are rows apart, so
     * their order does not matter), and no RSP pass: neither marks nor the sub screen are needed there. */
    for (int c = 0; clip_math && c < dl->nbands; c++) {
      for (int k = dl->band[c].first;;) {
        const s64_op_t *op = band_math(dl, c, S64_BAND_MATH_CLIP, &k);
        if (!op)
            break;
        if (target != S64_MAIN) {
            rdplist_color_image(&l, main);
            target = S64_MAIN;
            sStats.targets++;
        }
        const s64_cwin_t *w = &op->math.win;
        for (int r = 0; r < w->n; r++)
            if (!((w->keep >> r) & 1) && w->edges[r] < w->edges[r + 1])
                fill16(&l, &mode, w->edges[r], op->y0, w->edges[r + 1], op->y1, 0, 0);
        sStats.clip_bands++;
      }
    }
    lap(&sStats.t_emit);
    /* The words written, if the list stayed in its buffer (else a buffer's worth: the next frame starts a new one). */
    sListWords = l.at >= list_from && l.at - list_from < RDPLIST_BUF_WORDS ? (int)(l.at - list_from) : RDPLIST_BUF_WORDS;
    rdplist_end(&l);
    {
        uint32_t words = 0;
        rdplist_stats(NULL, NULL, &words);
        sStats.words += words;
        sStats.handovers += rdplist_handovers();
    }
    lap(&sStats.t_lists);

    /* The tail's bands. */
    rec->nmath = 0;
    for (int c = 0; rsp_math && c < dl->nbands; c++) {
      for (int k = dl->band[c].first;;) {
        const s64_op_t *op = band_math(dl, c, S64_BAND_MATH_FULL, &k);
        if (!op)
            break;
        rec->math[rec->nmath].y0 = (int16_t)op->y0;
        rec->math[rec->nmath].lines = (int16_t)(op->y1 - op->y0);
        rec->math[rec->nmath].flags = (uint8_t)((op->math.subtract ? CMATH_SUB : 0) | (op->math.half ? CMATH_HALF : 0) |
                                               (main->width > 256 ? CMATH_WIDE : 0));
        rec->math[rec->nmath].win = cmath_window(&op->math.win, main->width);
        rec->nmath++;
      }
    }
    rec->main = *main;
    rec->sub = *sub;
    rec->has_out = out != NULL;
    rec->rdp_double = out != NULL && !fade_pass && !rsp_double;
    if (out)
        rec->out = *out;
    rec->n = sQueued + 1;
    if (OVERLAP) {
        /* The list's end is the layers' end: a SYNC_FULL, its interrupt telling the CPU (s64_backend_wait_layers).
         * Nothing else of this frame is for the RDP. Like the list it goes through the high-priority queue: the
         * frame before's RSP passes may still be running, on the other set of screens. This frame's own are
         * queued by s64_backend_tail. */
        rspq_highpri_begin();
        rdpq_sync_full(layers_drawn, (void *)(uintptr_t)rec->n);
        rspq_highpri_end();
        rdplist_set_highpri(false);
        rdplist_frame_done();
        rec->fenced = false;
        rec->rsp_tail = true;                       /* the wait for the layers at least */
        rec->tail_pending = true;
        sQueued = rec->n;
    } else {
        /* The tail: queued now, or by s64_backend_tail when the caller asked for it late (S64_TAIL_LATE). */
        rec->fenced = rsp_math || out || fade_pass;
        rec->rsp_tail = false;
        rec->tail_pending = true;
        sQueued = rec->n;
        if (sTail == S64_TAIL_NOW || !rec->fenced)
            queue_tail(rec);                        /* a tail of the SYNC_FULL alone has nothing to wait behind */
    }
    sStats.frames++;
    rspq_flush();                                   /* started now, not when the queue next fills */
    ftr_mark(rec->n, FTR_QUEUED);
    lap(&sStats.t_tail);
    sStats.t_all += sLap - t_start;
}

void s64_backend_set_pieces(bool on) {
    sPieces = on;
}

void s64_backend_set_tail(s64_tail_t tail) {
    assertf(sQueued == sFinished, "backend: the order is set between frames");
    sTail = tail;
}

void s64_backend_tail(void) {
    if (sFinished == sQueued)
        return;
    frame_rec_t *rec = &sRec[sQueued & 1];
    if (rec->tail_pending) {
        queue_tail(rec);
        rspq_flush();
    }
}

/* libdragon's deferred calls (rdplist's buffer releases) run only when polled; see rdplist.c. */
extern bool __rspq_deferred_poll(void);

/*
 * The watchdog's report, sent on the link before its assertion stops the console. The RDP's and RSP's registers say
 * which of them stopped and where; DP_CURRENT is placed in our lists (rdplist_base) or rdpq's two dynamic buffers, and
 * the command words around it are sent as they are in RDRAM.
 */
extern void *rspq_rdp_dynamic_buffers[2];
static void hang_report(void) {
    uint32_t start = *DP_START, end = *DP_END, cur = *DP_CURRENT, st = *DP_STATUS;
    uint32_t clk = *DP_CLOCK, busy = *DP_BUSY, pipe = *DP_PIPE_BUSY, tmem = *DP_TMEM_BUSY;
    uint32_t sp = *SP_STATUS, pc = *SP_PC;
    uint32_t lists = rdplist_base();
    uint32_t d0 = PhysicalAddr(rspq_rdp_dynamic_buffers[0]), d1 = PhysicalAddr(rspq_rdp_dynamic_buffers[1]);
    link_printf("H hang: frame %lu queued, %lu drawn (layers %lu); DP start %08lx end %08lx current %08lx status %08lx clock %08lx "
                "busy %08lx pipe %08lx tmem %08lx; SP status %08lx pc %03lx", (unsigned long)sQueued,
                (unsigned long)sDrawn, (unsigned long)sLayers, (unsigned long)start, (unsigned long)end, (unsigned long)cur, (unsigned long)st,
                (unsigned long)clk, (unsigned long)busy, (unsigned long)pipe, (unsigned long)tmem, (unsigned long)sp,
                (unsigned long)pc);
    uint32_t c = cur & 0x00FFFFFF;
    const uint32_t buf = RDPLIST_BUF_WORDS * 8;
    if (c >= lists && c < lists + RDPLIST_NBUF * buf)
        link_printf("H current in our lists: buffer %lu offset %lu (words)", (unsigned long)((c - lists) / buf),
                    (unsigned long)(((c - lists) % buf) / 8));
    else if (c >= d0 && c < d0 + 0x4000)
        link_printf("H current in rdpq's dynamic buffer 0 at %08lx, offset %lu", (unsigned long)d0, (unsigned long)(c - d0));
    else if (c >= d1 && c < d1 + 0x4000)
        link_printf("H current in rdpq's dynamic buffer 1 at %08lx, offset %lu", (unsigned long)d1, (unsigned long)(c - d1));
    else
        link_printf("H current outside our lists (%08lx) and rdpq's buffers (%08lx, %08lx)", (unsigned long)lists,
                    (unsigned long)d0, (unsigned long)d1);
    uint32_t from = (c & ~7u) >= 24 * 8 ? (c & ~7u) - 24 * 8 : 0;
    for (uint32_t a = from; a < (c & ~7u) + 8 * 8; a += 4 * 8) {
        const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)(0xA0000000u | a);
        link_printf("H %08lx: %08lx%08lx %08lx%08lx %08lx%08lx %08lx%08lx", (unsigned long)a, (unsigned long)w[0],
                    (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3], (unsigned long)w[4],
                    (unsigned long)w[5], (unsigned long)w[6], (unsigned long)w[7]);
    }
    link_flush();
}

bool s64_backend_drawn(void) {
    if (OVERLAP) {
        const frame_rec_t *rec = &sRec[sQueued & 1];
        return sFinished == sQueued || (!rec->tail_pending && rspq_syncpoint_check(rec->done));
    }
    return sDrawn == sQueued;
}

/* Frame n's closing SYNC_FULL has completed (frame numbers wrap). */
static bool frame_drawn(uint32_t n) {
    return (int32_t)(sDrawn - n) >= 0;
}

bool s64_backend_layers_done(void) {
    if (sFinished == sQueued)
        return true;
    const frame_rec_t *rec = &sRec[sQueued & 1];
    if (rec->tail_pending)
        return false;                               /* its syncpoint is in the tail */
    __rspq_deferred_poll();
    return OVERLAP || rec->fenced ? rspq_syncpoint_check(rec->layers) : frame_drawn(sQueued);
}

void s64_backend_wait_layers(void) {
    if (sFinished == sQueued)
        return;                                     /* finished already (it is drawn) */
    s64_backend_tail();                             /* its syncpoint is in the tail */
    const frame_rec_t *rec = &sRec[sQueued & 1];
    uint64_t t0 = get_ticks();
    while (OVERLAP || rec->fenced ? !rspq_syncpoint_check(rec->layers) : !frame_drawn(sQueued)) {
        __rspq_deferred_poll();
        if (get_ticks() - t0 >= TICKS_FROM_MS(500)) {
            hang_report();
            assertf(0, "backend: frame %lu's layers not drawn after 500 ms (RDP done to %lu)",
                    (unsigned long)sQueued, (unsigned long)sDrawn);
        }
    }
}

void s64_backend_finish(surface_t *shown) {
    assertf(sFinished != sQueued, "backend: no frame to finish");
    uint32_t n = sFinished + 1;
    if (n == sQueued)
        s64_backend_tail();                         /* the newest frame: its tail may still be held */
    const frame_rec_t *rec = &sRec[n & 1];
    ftr_mark(n, FTR_FINWAIT);
    uint64_t t0 = get_ticks();
    while (OVERLAP ? !rspq_syncpoint_check(rec->done) : !frame_drawn(n)) {
        __rspq_deferred_poll();
        if (get_ticks() - t0 >= TICKS_FROM_MS(500)) {
            hang_report();
            assertf(0, "backend: frame %lu not drawn after 500 ms (RDP done to %lu, layers to %lu, queued %lu; RSP "
                    "passes %d, queued %d; SP status %08lx pc %03lx, DP status %08lx)", (unsigned long)n,
                    (unsigned long)sDrawn, (unsigned long)sLayers, (unsigned long)sQueued, rec->rsp_tail,
                    !rec->tail_pending, (unsigned long)*SP_STATUS, (unsigned long)*SP_PC, (unsigned long)*DP_STATUS);
        }
    }
    sFinished = n;
    ftr_finished(n);
    (void)shown;
}
