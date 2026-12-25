/* SNES windows: see window.h. */
#include "window.h"

/* The columns [*a, *b) of the picture in which the view shows the layer. */
static void span(int layer, const s64_view_t *v, int *a, int *b) {
    *a = v->x0;
    *b = v->x1;
    if (layer == 2) {
        if (v->bg3_x0 > *a) *a = v->bg3_x0;
        if (v->bg3_x1 < *b) *b = v->bg3_x1;
        if (*b < *a) *b = *a;
    }
}

void s64_window_none(int layer, const s64_view_t *v, s64_win_t *out) {
    int a, b;
    span(layer, v, &a, &b);
    out->edges[0] = (int16_t)a;
    out->edges[1] = (int16_t)b;
    out->n = 1;
    out->masked = a >= b;
}

static int layer_flags(const s64_line_t *l, int layer) {
    switch (layer) {
    case 0: return l->w12sel & 15;
    case 1: return l->w12sel >> 4;
    case 2: return l->w34sel & 15;
    case 3: return l->w34sel >> 4;
    case 4: return l->wobjsel & 15;
    default: return l->wobjsel >> 4;
    }
}

static int layer_logic(const s64_line_t *l, int layer) {
    return layer < 4 ? (l->wbglog >> (layer * 2)) & 3 : (l->wobjlog >> ((layer - 4) * 2)) & 3;
}

int s64_window_config(const s64_line_t *l, int layer) {
    int flags = layer_flags(l, layer);
    return (flags & 10) == 10 ? flags | layer_logic(l, layer) << 4 : flags;     /* the logic only joins two windows */
}

/* Columns [from, to) of the picture; none of them if the two are equal. */
typedef struct { int from, to; } cols_t;

/* Which of [a, b) a window covers, from its positions on the SNES's screen, both of them inside it. One that touches that screen's
 * edge goes on past it, on_left or on_right less one columns if not 0 (ppu_state.h, w1_left). */
static cols_t covered(int left, int right, int on_left, int on_right, const s64_view_t *v, int a, int b) {
    cols_t c = { a, a };
    if (left > right)
        return c;
    int from = left + v->ox, to = right + 1 + v->ox;
    if (v->width != 256) {
        if (left == 0)
            from = on_left ? v->ox - (on_left - 1) : a;
        if (right == 255)
            to = on_right ? v->ox + 256 + (on_right - 1) : b;
    }
    if (from < a) from = a;
    if (to > b) to = b;
    if (from < to)
        c = (cols_t){ from, to };
    return c;
}

/* Where a window hides the layer. A column is in neither window (0), in window 1 (1), in window 2 (2) or in both (3): bit n of these
 * says whether the layer is hidden in columns of kind n. */
enum { HIDE_NEVER = 0x0, HIDE_IN_1 = 0xa, HIDE_IN_2 = 0xc };
static const uint8_t kJoined[4] = { 0xe, 0x8, 0x6, 0x9 };       /* both windows on: OR, AND, XOR, XNOR */

static unsigned hidden_kinds(int flags, int logic) {
    return (flags & 10) == 10 ? kJoined[logic] : flags & 2 ? HIDE_IN_1 : flags & 8 ? HIDE_IN_2 : HIDE_NEVER;
}

/* The nearer of end and edge, if the edge is still ahead of x. */
static inline int up_to(int end, int edge, int x) { return edge > x && edge < end ? edge : end; }

/* The line is walked from x0 to x1, each region up to the nearest edge of a window that is on: within it every column is of one
 * kind. Four edges make five regions at most. */
static void calc(const s64_line_t *l, int layer, const s64_view_t *v, int x0, int x1, s64_win_t *out) {
    int flags = layer_flags(l, layer);
    cols_t w1 = { x0, x0 }, w2 = { x0, x0 };
    if (flags & 2)
        w1 = covered(l->wh0, l->wh1, l->w1_left, l->w1_right, v, x0, x1);
    if (flags & 8)
        w2 = covered(l->wh2, l->wh3, 0, 0, v, x0, x1);
    unsigned hidden = hidden_kinds(flags, layer_logic(l, layer)), masked = 0;
    unsigned outside = (flags & 1) | (flags >> 1 & 2);           /* a window's invert bit: what is outside it counts as in it */
    int n = 0, x = x0;
    do {
        unsigned kind = (x >= w1.from && x < w1.to) | (unsigned)(x >= w2.from && x < w2.to) << 1;
        masked |= (hidden >> (kind ^ outside) & 1) << n;
        out->edges[n++] = (int16_t)x;
        x = up_to(up_to(up_to(up_to(x1, w1.from, x), w1.to, x), w2.from, x), w2.to, x);
    } while (x < x1);
    out->edges[n] = (int16_t)x1;
    out->n = (uint8_t)n;
    out->masked = (uint8_t)masked;
}

void s64_window_calc(const s64_line_t *l, int layer, const s64_view_t *v, s64_win_t *out) {
    int a, b;
    span(layer, v, &a, &b);
    calc(l, layer, v, a, b, out);
}

void s64_window_calc_full(const s64_line_t *l, int layer, const s64_view_t *v, s64_win_t *out) {
    calc(l, layer, v, v->x0, v->x1, out);
}
