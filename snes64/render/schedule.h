/*
 * The drawing pass's order: a draw list's ops (drawlist.h) put in an
 * order that changes the drawing state seldom, with ops that continue each other down the screen merged into one.
 * Portable: the N64 backend draws this order, and the PC model rasterises the same order to check it.
 *
 * Bands are rows apart (the list's band[]), so their ops may be interleaved in any way that keeps each band's own
 * order. The schedule takes, in the current state, every op it can from the bands in turn, and changes state only
 * when no band's next op runs in it; the next state is the first unfinished band's. An op that continues the one
 * just taken (the same kind, target, mark and columns, starting on the row after it ends, and its texels or colour
 * where the earlier one's would go on) is merged into it: a sprite cut by bands, consecutive mode 7 lines, a layer
 * across bands with the same scroll and window, equal backdrops.
 *
 * The state of an op (s64_sched_need), given its band's colour math:
 *   0                    not drawn in this pass: colour math, brightness, fallback rows, and the sub screen's ops in
 *                        bands whose colour math does not read it (no RSP pass there)
 *   target << 3 | pass   pass S64_PASS_FILL (a fill), S64_PASS_DRAW (texels; the pixels' mark may be 1),
 *                        S64_PASS_MARK0 (texels in a band with colour math on the RSP, mark 0 kept), or
 *                        S64_PASS_SCALE (a scaled mode 7 row or a mosaic op, stretched by the 1-cycle mode: SCALE
 *                        writes mark 1, as copy mode does, and MARK0 0, both measured)
 */
#ifndef SNES64_RENDER_SCHEDULE_H
#define SNES64_RENDER_SCHEDULE_H

#include <stdint.h>
#include "drawlist.h"
#include "ppu_state.h"

enum { S64_PASS_DRAW = 1, S64_PASS_MARK0, S64_PASS_FILL, S64_PASS_SCALE };

/* One step of the pass: ops[op], drawn down to row y1 (beyond its own y1 when later ops were merged into it). */
typedef struct {
    uint16_t op;
    int16_t y1;
    uint8_t need;                   /* its state */
} s64_step_t;

typedef struct {
    s64_step_t *steps;
    int n, cap;                     /* cap: at least the list's ops */
    int merged;                     /* ops merged into the step before them */
    int states;                     /* state changes, the first one included */
    int32_t at[S64_MAX_LINES];      /* scratch: each band's next op drawn in the pass */
    uint8_t at_need[S64_MAX_LINES]; /* and its state (0: the band has none left) */
} s64_schedule_t;

/* The pass's steps for dl. */
void s64_schedule(s64_schedule_t *s, const s64_drawlist_t *dl);

/* An op's state (0: not drawn in this pass); band_math: its band's (S64_BAND_MATH_*). */
static inline int s64_sched_need(const s64_op_t *op, int band_math) {
    if (op->kind != S64_OP_FILL && op->kind != S64_OP_PLANE && op->kind != S64_OP_IMAGE && op->kind != S64_OP_SCALED &&
        op->kind != S64_OP_MOSAIC)
        return 0;
    int full = band_math == S64_BAND_MATH_FULL;
    if (op->target == S64_SUB && !full)
        return 0;                   /* only colour math on the RSP reads the sub screen */
    int mark0 = op->target == S64_MAIN && full && !op->mark;
    int pass = op->kind == S64_OP_FILL ? S64_PASS_FILL : op->kind == S64_OP_SCALED || op->kind == S64_OP_MOSAIC ? (mark0 ? S64_PASS_MARK0 : S64_PASS_SCALE)
             : mark0 ? S64_PASS_MARK0 : S64_PASS_DRAW;
    return op->target << 3 | pass;
}

#endif
