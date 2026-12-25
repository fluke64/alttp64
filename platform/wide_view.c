// The wide view's camera: see wide_view.h.
#include "src/types.h"
#include "src/zelda_rtl.h"
#include "src/variables.h"
#include "src/load_gfx.h"
#include "src/sprite.h"
#include "snes/ppu.h"
#include "wide_view.h"

enum { V_WORLD, V_FULL, V_BORDER };             // a place in the world; a picture that fills the view; the SNES's alone

typedef struct { int at, off; } Glide;          // the last target, and how far from it the view still is

static struct {
  int kind, waited;
  bool fresh;
  Glide ox, oy, x0, x1;
  zn_wide_t out;
} V = { .fresh = true };

void zn_wide_reset(void) { V.fresh = true, zelda_wide_text_x = zelda_wide_text_y = 0; }

// What the screen shows now.
static int Kind(void) {
  int m = main_module_index;
  if (g_zenv.ppu->mode == 7)
    return V_FULL;                              // the maps, the introduction's
  if (m == 14) {
    if (submodule_index == 3)                   // the dungeon's map: four layers drawn for the SNES's screen
      return V_BORDER;
    m = saved_module_for_menu;
  }
  switch (m) {
  case 0: case 1: case 20:                      // the title, the file select, the introduction: as zelda3
    return V_FULL;
  case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 15: case 16: case 17: case 18: case 19: case 21: case 22:
  case 23: case 24:
    return V_WORLD;
  default:
    return V_BORDER;
  }
}

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// One axis: the SNES screen's corner in the view, for a screen at `at` that the game moves between lo and hi, with `room` more to
// show in all, of which the TV hides cut0 at the low end and cut1 at the high one. False: the place is too small for more.
static bool Axis(int at, int lo, int hi, int room, int cut0, int cut1, int *out) {
  if (hi - lo < room)
    return false;
  *out = Clamp(at - Clamp(at - room / 2, lo - cut0, hi - room + cut1), 0, room);
  return true;
}

// The scroll into the area next to this one: the area's edges change at its end, where the game's screen stands at the new area's
// edge, with all of `room` on the other side of it than at the start. On the way there in step with the scroll (256 pixels), so
// that nothing beyond either area shows. left: a negative-going scroll, into the area on the left or above.
static int Crossing(int at, int end, bool left, int room) {
  int rest = Clamp(at > end ? at - end : end - at, 0, 256) * room >> 8;
  return left ? room - rest : rest;
}

// The target may jump (into a room of another width): the view then goes there two pixels a frame, on top of the target's own way.
static int Follow(Glide *g, int target, bool cut) {
  int d = g->at - target;
  if (cut) g->off = 0;
  else if (d > 12 || d < -12) g->off += d;
  g->off = g->off > 2 ? g->off - 2 : g->off < -2 ? g->off + 2 : 0;
  g->at = target;
  return target + g->off;
}

// The game's scroll with the PPU's own low 10 bits: what is on the screen is a frame behind the game's variable, and may shake.
static int OnScreen(uint16 copy, uint16 ppu) { return copy + ((int)((ppu - copy + 0x200) & 0x3ff) - 0x200); }

const zn_wide_t *zn_wide_view(void) {
  const Ppu *ppu = g_zenv.ppu;
  bool dark = ppu->forcedBlank || ppu->brightness == 0, cut = V.fresh || dark;
  int kind = Kind();
  if (kind != V.kind) {                         // the old picture fades out first
    if (cut || kind == V_FULL || V.kind == V_FULL || ++V.waited > 90)
      V.kind = kind, V.waited = 0, cut = true;
  } else {
    V.waited = 0;
  }
  int ox = kWideX, oy = kWideY, x0 = 0, x1 = kWideW, y0 = 0, y1 = kWideH;
  if (V.kind == V_BORDER) {
    x0 = kWideX, x1 = kWideX + 256, y0 = kWideY, y1 = kWideY + 224;
  } else if (V.kind == V_WORLD) {
    int sx = OnScreen(BG2HOFS_copy2, ppu->bgLayer[1].hScroll), sy = OnScreen(BG2VOFS_copy2, ppu->bgLayer[1].vScroll);
    int xlo, xhi, ylo, yhi;
    bool dim = false;
    if (player_is_indoors) {
      int qx = quadrant_fullsize_x >> 1, qy = quadrant_fullsize_y >> 1;
      xlo = room_bounds_x.v[qx], xhi = room_bounds_x.v[qx + 2];
      ylo = room_bounds_y.v[qy], yhi = room_bounds_y.v[qy + 2];
      dim = hdr_dungeon_dark_with_lantern && TS_copy != 0;      // the lamp's light: a picture 256 wide over a dark room
    } else {
      xlo = ow_scroll_vars0.xstart, xhi = ow_scroll_vars0.xend;
      ylo = ow_scroll_vars0.ystart, yhi = ow_scroll_vars0.yend;
    }
    if (dim || !Axis(sx, xlo, xhi, 2 * kWideX, kWideCutL, kWideCutR, &ox))
      ox = kWideX, x0 = kWideX, x1 = kWideX + 256;
    if (!Axis(sy, ylo, yhi, 2 * kWideY, 0, 0, &oy))
      oy = kWideY;
    if (!player_is_indoors) {
      int d = overworld_screen_transition;      // 0 up, 1 down, 2 left, 3 right
      if (d >= 2 && d < 4 && (sx < xlo || sx > xhi)) ox = kWideCutL + Crossing(sx, LE16A(ADDR_up_down_scroll_target)[d], d == 2, 2 * kWideX - kWideCutL - kWideCutR);
      if (d < 2 && (sy < ylo || sy > yhi)) oy = Crossing(sy, LE16A(ADDR_up_down_scroll_target)[d], d == 0, 2 * kWideY);
    }
  }
  V.fresh = false;
  ox = Clamp(Follow(&V.ox, ox, cut), 0, 2 * kWideX);
  oy = Clamp(Follow(&V.oy, oy, cut), 0, 2 * kWideY);
  x0 = Clamp(Follow(&V.x0, x0, cut), 0, kWideX);
  x1 = Clamp(Follow(&V.x1, x1, cut), kWideX + 256, kWideW);
  // The bar, the item menu and the texts, all of layer 3: in play as far from the picture's top edge as on the SNES,
  // which has 8 rows less there, and the menu comes in from that edge; the 16 rows under the SNES's screen hold nothing
  // of the layer but the bar on its way out before the menu. Pictures that fill the SNES's screen stay whole.
  int ty = V.kind == V_WORLD ? 0 : kWideY, ty1 = V.kind == V_WORLD ? kWideH : kWideY + 224;
  zelda_wide_text_x = (int8)(kWideX - ox), zelda_wide_text_y = (int8)(ty - oy);
  V.out.view = (s64_view_t){ .width = kWideW, .x0 = (int16_t)x0, .x1 = (int16_t)x1, .bg3_x0 = kWideX, .bg3_x1 = kWideX + 256,
                             .bg3_y0 = (int16_t)ty, .bg3_y1 = (int16_t)ty1, .ox = (int16_t)ox, .oy = (int16_t)oy };
  V.out.y0 = (int16_t)y0, V.out.y1 = (int16_t)y1;
  return &V.out;
}

// The circle the game closes and opens around Link: the windows its table has are cut off at the SNES's screen.
static void Circle(const zn_wide_t *w, s64_frame_t *f) {
  int a, b;
  if (HDMAEN_copy != 0x80 || W12SEL_copy != 0x33 || !IrisSpotlight_Row(0, &a, &b))
    return;
  for (int r = 0; r < kWideH; r++) {
    s64_line_t *l = &f->line[r];
    int y = r - w->view.oy, k = IrisSpotlight_Row(y, &a, &b);
    int left = k == 2 ? Clamp(a, 0, 255) : 255, right = k == 2 ? Clamp(b, 0, 255) : 0;
    if (left == 255 && right == 255)
      right = 0;
    if (y < 0 || y >= 224)
      l->wh0 = (uint8)left, l->wh1 = (uint8)right;
    if (k == 2 && l->wh0 == left && l->wh1 == right) {      // (else another window)
      l->w1_left = (uint8)(a > 0 ? 0 : 1 + Clamp(-a, 0, 200));
      l->w1_right = (uint8)(b < 255 ? 0 : 1 + Clamp(b - 255, 0, 200));
    }
    // A row like the one above stays marked so: the closed ones, most of them, then cost the renderer nothing.
    if (r && (l->wh0 != l[-1].wh0 || l->wh1 != l[-1].wh1 || l->w1_left != l[-1].w1_left || l->w1_right != l[-1].w1_right))
      f->same[r] = 0;
  }
}

void zn_wide_finish(const zn_wide_t *w, s64_frame_t *f) {
  enum { ALL = S64_SAME_ALL | S64_SAME_BUT_M7 | S64_SAME_BUT_HOFS };
  int top = w->view.oy, end = top + 224;
  for (int r = 0; r < top; r++)
    f->line[r] = f->line[top], f->same[r] = r ? ALL : 0;
  if (top)
    f->same[top] = ALL;
  for (int r = end; r < kWideH; r++)
    f->line[r] = f->line[end - 1], f->same[r] = ALL;
  Circle(w, f);
  for (int r = 0; r < kWideH; r++)
    if (r < w->y0 || r >= w->y1)
      f->line[r].inidisp = 0x80;
  if (w->y0 > 0)
    f->same[w->y0] = 0;
  if (w->y1 < kWideH)
    f->same[w->y1] = 0;
  f->lines = kWideH;
  f->view = w->view;
  f->oam_above = zelda_oam_above_shown;
}
