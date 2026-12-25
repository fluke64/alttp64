/*
 * SNES windows: the regions of a line in which a layer is masked (W12SEL, W34SEL, WOBJSEL, WH0-WH3, WBGLOG,
 * WOBJLOG). Two windows have four edges, so a line has up to five regions; each is masked or not by the SNES's rule, with
 * the four ways of combining two windows (zelda3 has only OR, which its game always uses).
 */
#ifndef SNES64_RENDER_WINDOW_H
#define SNES64_RENDER_WINDOW_H

#include <stdint.h>
#include "ppu_state.h"

enum { S64_LAYER_OBJ = 4, S64_LAYER_COLOR = 5 };

typedef struct {
    int16_t edges[6];           /* region r is [edges[r], edges[r + 1]) */
    uint8_t n;                  /* regions */
    uint8_t masked;             /* bit r: region r is inside the (combined) window */
} s64_win_t;

/* layer: 0-3 BG1-BG4, 4 sprites, 5 the colour window. The regions are of the picture's columns v lets the layer show. */
void s64_window_calc(const s64_line_t *l, int layer, const s64_view_t *v, s64_win_t *out);
/* The same over all the columns the view shows, BG3's too. */
void s64_window_calc_full(const s64_line_t *l, int layer, const s64_view_t *v, s64_win_t *out);

/* What of the line's registers but WH0-WH3 decides layer's window: two layers with the same value have the same window
 * on a line, whatever the positions. */
int s64_window_config(const s64_line_t *l, int layer);

/* The layer's whole line as one unmasked region (masked, if the view shows none of the layer). */
void s64_window_none(int layer, const s64_view_t *v, s64_win_t *out);

#endif
