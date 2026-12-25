/*
 * The windows (snes64/render/window.c) against the SNES's rule for a single column: window 1 or 2 holds a column if it is on and
 * the column is between its positions, both included; its invert bit turns that around; two windows are joined by OR, AND, XOR or
 * XNOR. Every setting of the enable, invert and logic bits, on every layer, with window positions at and around the edges
 * and at random, in the SNES's view and in wide ones. The regions must follow each other, and an edge between two of them must be one
 * of a window's.
 *
 * Built and run on the PC (WSL):
 *   gcc -O2 -I snes64/render snes64/tests/window_test.c -o /tmp/window_test && /tmp/window_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include "../render/window.c"

/* Column c of the picture in a window at [left, right] of the SNES's screen. */
static bool holds(int c, int left, int right, int on_left, int on_right, const s64_view_t *v) {
    int s = c - v->ox;
    if (left > right)
        return false;
    if (s < 0)
        return left == 0 && (!on_left || -s <= on_left - 1);
    if (s > 255)
        return right == 255 && (!on_right || s - 256 < on_right - 1);
    return s >= left && s <= right;
}

static bool hidden(const s64_line_t *l, int layer, const s64_view_t *v, int c) {
    static const int kShift[6] = { 0, 4, 0, 4, 0, 4 };
    int sel = (layer < 2 ? l->w12sel : layer < 4 ? l->w34sel : l->wobjsel) >> kShift[layer];
    int logic = (layer < 4 ? l->wbglog >> layer * 2 : l->wobjlog >> (layer - 4) * 2) & 3;
    bool in1 = holds(c, l->wh0, l->wh1, l->w1_left, l->w1_right, v) != (sel & 1);
    bool in2 = holds(c, l->wh2, l->wh3, 0, 0, v) != (sel >> 2 & 1);
    bool on1 = sel & 2, on2 = sel & 8;
    if (on1 && on2)
        return logic == 0 ? in1 || in2 : logic == 1 ? in1 && in2 : logic == 2 ? in1 != in2 : in1 == in2;
    return on1 ? in1 : on2 ? in2 : false;
}

static long g_lines, g_columns;

static void check(const s64_line_t *l, const s64_view_t *v) {
    for (int layer = 0; layer < 6; layer++) {
        for (int full = 0; full < 2; full++) {
            s64_win_t w;
            int a = v->x0, b = v->x1;
            if (layer == 2 && !full)
                a = v->bg3_x0 > a ? v->bg3_x0 : a, b = v->bg3_x1 < b ? v->bg3_x1 : b;
            (full ? s64_window_calc_full : s64_window_calc)(l, layer, v, &w);
            bool good = w.n >= 1 && w.n <= 5 && w.edges[0] == a && w.edges[w.n] == b && !(w.masked >> w.n);
            for (int r = 0; good && r < w.n; r++) {
                good = w.edges[r] < w.edges[r + 1];
                for (int c = w.edges[r]; good && c < w.edges[r + 1]; c++, g_columns++)
                    good = hidden(l, layer, v, c) == ((w.masked >> r) & 1);
            }
            g_lines++;
            if (!good) {
                printf("WRONG: layer %d full %d, sel %02x %02x %02x, log %02x %02x, window 1 %d-%d (%d, %d), window 2 %d-%d, view %d from %d\n", layer, full,
                       l->w12sel, l->w34sel, l->wobjsel, l->wbglog, l->wobjlog, l->wh0, l->wh1, l->w1_left, l->w1_right, l->wh2, l->wh3, v->width, v->ox);
                exit(1);
            }
        }
    }
}

int main(void) {
    static const s64_view_t kViews[] = {
        { 256, 0, 256, 0, 256, 0, 224, 0, 0 },
        { 320, 0, 320, 32, 288, 0, 240, 32, 8 },
        { 320, 8, 304, 40, 280, 0, 240, 40, 8 },
        { 304, 0, 304, 0, 304, 0, 240, 24, 0 },
    };
    static const uint8_t kAt[] = { 0, 1, 8, 100, 128, 254, 255 };
    enum { VIEWS = sizeof(kViews) / sizeof(kViews[0]), ATS = sizeof(kAt) };
    s64_line_t l;
    s64_line_clear(&l);
    srand(1);
    for (int sel = 0; sel < 16; sel++) for (int logic = 0; logic < 4; logic++) {
        l.w12sel = l.w34sel = l.wobjsel = (uint8_t)(sel * 17);
        l.wbglog = (uint8_t)(logic * 0x55), l.wobjlog = (uint8_t)(logic * 5);
        for (int i = 0; i < ATS * ATS * ATS * ATS + 600; i++) {
            bool at = i < ATS * ATS * ATS * ATS;
            l.wh0 = at ? kAt[i % ATS] : rand();
            l.wh1 = at ? kAt[i / ATS % ATS] : rand();
            l.wh2 = at ? kAt[i / (ATS * ATS) % ATS] : rand();
            l.wh3 = at ? kAt[i / (ATS * ATS * ATS)] : rand();
            const s64_view_t *v = &kViews[i % VIEWS];
            l.w1_left = v->width == 256 || rand() % 3 ? 0 : rand() % (v->ox + 1) + 1;
            l.w1_right = v->width == 256 || rand() % 3 ? 0 : rand() % (v->width - 256 - v->ox + 1) + 1;
            check(&l, v);
        }
    }
    printf("windows: %ld lines, %ld columns, all as the SNES's rule has them\n", g_lines, g_columns);
    return 0;
}
