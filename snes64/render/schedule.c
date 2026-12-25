/* The drawing pass's order: see schedule.h. */
#include <stdbool.h>
#include "schedule.h"
#include "plane.h"
#include "port.h"

/* Does b continue p, drawn down to row y1, so that one op draws both? */
static bool continues(const s64_op_t *p, int y1, const s64_op_t *b) {
    if (b->kind != p->kind || b->target != p->target || b->mark != p->mark || b->x0 != p->x0 || b->x1 != p->x1 ||
        b->y0 != y1)
        return false;
    int h = y1 - p->y0;
    switch (p->kind) {
    case S64_OP_FILL:
        return b->fill.color == p->fill.color;
    case S64_OP_PLANE:
        return !b->plane.lines && !p->plane.lines && b->plane.plane == p->plane.plane && b->plane.u == p->plane.u &&
               ((p->plane.v + h - b->plane.v) & (p->plane.plane->h - 1)) == 0;
    case S64_OP_IMAGE:
        return b->image.stride == p->image.stride && b->image.u == p->image.u &&
               (uintptr_t)(b->image.texels + b->image.v * b->image.stride) ==
                   (uintptr_t)(p->image.texels + (p->image.v + h) * p->image.stride);
    default:
        return false;
    }
}

/* Band c's next op drawn in the pass from op k on, and its state. */
static void advance(s64_schedule_t *s, const s64_drawlist_t *dl, int c, int k) {
    int end = dl->band[c + 1].first, math = dl->band[c].math, need = 0;
    while (k < end && !(need = s64_sched_need(&dl->ops[k], math)))
        k++;
    s->at[c] = k;
    s->at_need[c] = (uint8_t)need;
}

void s64_schedule(s64_schedule_t *s, const s64_drawlist_t *dl) {
    int nb = dl->nbands;
    s->n = 0;
    s->merged = 0;
    s->states = 0;
    if (dl->n > s->cap || dl->n > 65536)
        s64_fail("schedule: more ops than steps");
    for (int c = 0; c < nb; c++)
        advance(s, dl, c, dl->band[c].first);
    int state = -1;         /* no state yet */
    int first = 0;          /* bands before it are done */
    int scan = 0;           /* bands before it have no next op in this state */
    int run = -1, run_band = 0;     /* the last step, while ops may still merge into it, and the band it came from */
    for (;;) {
        if (run >= 0) {
            /* The run goes on with its band's next op, or with the next band's first (it starts on the row after) */
            s64_step_t *st = &s->steps[run];
            const s64_op_t *p = &dl->ops[st->op];
            int c = run_band;
            if (!(s->at_need[c] == state && continues(p, st->y1, &dl->ops[s->at[c]])) &&
                !(++c < nb && s->at_need[c] == state && continues(p, st->y1, &dl->ops[s->at[c]])))
                c = -1;
            if (c >= 0) {
                int k = s->at[c];
                st->y1 = dl->ops[k].y1;
                run_band = c;
                advance(s, dl, c, k + 1);
                s->merged++;
                continue;
            }
            run = -1;
        }
        while (scan < nb && s->at_need[scan] != state)
            scan++;
        if (scan < nb) {
            int k = s->at[scan];
            s64_step_t *st = &s->steps[s->n];
            st->op = (uint16_t)k;
            st->y1 = dl->ops[k].y1;
            st->need = (uint8_t)state;
            run = s->n++;
            run_band = scan;
            advance(s, dl, scan, k + 1);
            continue;
        }
        /* Nothing more in this state: the first unfinished band's next op chooses the next. */
        while (first < nb && !s->at_need[first])
            first++;
        if (first == nb)
            break;
        state = s->at_need[first];
        s->states++;
        scan = first;
    }
}
