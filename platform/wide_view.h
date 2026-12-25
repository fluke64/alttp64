/*
 * The wide view's camera: which 320 x 240 of the world to show around the SNES's 256 x 224, portable, for the console
 * and the PC harness.
 *
 * The game keeps its own camera and knows nothing of this one, apart from two of zelda3's own switches (kFeatures0_ExtendScreen64,
 * so that it draws sprites up to 64 columns beside its screen, and kFeatures0_WidescreenVisualFixes) and zelda_wide_view.
 *   Outdoors, and in rooms wider than a screen: 32 columns and 8 rows more on every side, but never past the area's or the
 *     room's edge: near one the view stays and only the game's screen moves on in it.
 *   The TV shows 300 of the 320 columns, 8 to 307 (kWideCutL, kWideCutR; platform/n64/video.c, wide_vblank, says why): an area's
 *     edge stands at the last column shown, and what lies past it is drawn where nobody sees it.
 *   Rooms one screen wide: 32 black columns on each side; all 240 rows of the room.
 *   The status bar, the item menu and the text (BG3) stay where they are on the TV, 32 columns and 8 rows in.
 *   Screens that are no place in the world: the title, the introduction and the maps in mode 7 fill the view, as zelda3 has
 *     them; the others keep a black border.
 */
#ifndef PLATFORM_WIDE_VIEW_H
#define PLATFORM_WIDE_VIEW_H

#include "../snes64/render/ppu_state.h"

enum { kWideW = 320, kWideH = 240, kWideX = 32, kWideY = 8, kWideCutL = 8, kWideCutR = 12 };

typedef struct {
    s64_view_t view;            /* for the frame */
    int16_t y0, y1;             /* the rows that show the picture; the others are black */
} zn_wide_t;

/* After the game's frame, before its picture is drawn: the view for that picture. Keeps its place from frame to frame. */
const zn_wide_t *zn_wide_view(void);
/* The next view starts afresh (the option switched on, a state loaded). */
void zn_wide_reset(void);

/* The frame's rows, once rows view.oy to view.oy + 223 hold the game's lines 1 to 224 (through zn_wide_line, their `same` marks
 * with them): the rows above and below, the black ones, the closing circle's true width; the view, the lines, oam_above. */
void zn_wide_finish(const zn_wide_t *w, s64_frame_t *f);

/* A line of the game's screen as the wide view's: the layers' scrolls counted from the picture's corner. */
static inline void zn_wide_line(const zn_wide_t *w, s64_line_t *l) {
    for (int i = 0; i < 4; i++) {
        l->bg[i].hofs = (uint16_t)((l->bg[i].hofs - (i == 2 ? kWideX : w->view.ox)) & 0x3ff);
        l->bg[i].vofs = (uint16_t)((l->bg[i].vofs - (i == 2 ? w->view.bg3_y0 : w->view.oy)) & 0x3ff);
    }
}

#endif
