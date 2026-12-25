// PPU census helpers. This file compiles the renderer itself (the census build leaves snes/ppu.c out), so the
// census can use the renderer's own static helpers and evaluate colour math exactly as PpuDrawWholeLine does.
#include "snes/ppu.c"
#include "census_internal.h"

// After PpuDrawWholeLine(ppu, y) has run: bgBuffers[0] holds the main screen and, when the renderer drew it,
// bgBuffers[1] the sub screen. Classify every pixel's colour math the way PpuDrawWholeLine does.
void CensusMathLine(Ppu *ppu, int y, CensusMathStats *st) {
  if (ppu->forcedBlank || ppu->mode == 7 && (ppu->renderFlags & kPpuRenderFlags_4x4Mode7))
    return;
  uint32 math_enabled = ppu->mathEnabled;
  bool rendered_subscreen = ppu->preventMathMode != 3 && ppu->addSubscreen && math_enabled && ppu->screenEnabled[1] != 0;
  PpuWindows cwin;
  PpuWindows_Calc(&cwin, ppu, 5);
  static const uint8 kCwBitsMod[8] = { 0x00, 0xff, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00 };
  uint32 cw_clip_math = ((cwin.bits & kCwBitsMod[ppu->clipMode]) ^ kCwBitsMod[ppu->clipMode + 4]) |
                        ((cwin.bits & kCwBitsMod[ppu->preventMathMode]) ^ kCwBitsMod[ppu->preventMathMode + 4]) << 8;
  uint32 fixed_color = ppu->fixedColorR | ppu->fixedColorG << 5 | ppu->fixedColorB << 10;
  uint32 windex = 0;
  do {
    uint32 left = cwin.edges[windex] + kPpuExtraLeftRight, right = cwin.edges[windex + 1] + kPpuExtraLeftRight;
    uint32 clip_color_mask = (cw_clip_math & 1) ? 0x1f : 0;
    uint32 math_enabled_cur = (cw_clip_math & 0x100) ? math_enabled : 0;
    if (!clip_color_mask)
      st->clipped_pixels += right - left;
    for (uint32 i = left; i < right; i++) {
      uint32 color = ppu->cgram[ppu->bgBuffers[0].data[i] & 0xff];
      uint8 main_layer = (ppu->bgBuffers[0].data[i] >> 8) & 0xf;
      if (!(math_enabled_cur & (1 << main_layer)))
        continue;
      int r = color & clip_color_mask, g = (color >> 5) & clip_color_mask, b = (color >> 10) & clip_color_mask;
      uint32 color2;
      bool from_sub = false, half = false;
      if (ppu->addSubscreen) {
        if (rendered_subscreen && (ppu->bgBuffers[1].data[i] & 0xff) != 0)
          color2 = ppu->cgram[ppu->bgBuffers[1].data[i] & 0xff], from_sub = true, half = ppu->halfColor;
        else
          color2 = fixed_color;  // backdrop on the sub screen: fixed colour, never halved
      } else {
        color2 = fixed_color, half = ppu->halfColor;
      }
      int r2 = color2 & 0x1f, g2 = (color2 >> 5) & 0x1f, b2 = (color2 >> 10) & 0x1f;
      int kind = (ppu->subtractColor ? 2 : 0) + (from_sub ? 0 : 1);  // 0 add-sub, 1 add-fixed, 2 sub-sub, 3 sub-fixed
      if (half) kind += 4;
      CensusMathKind *k = &st->kind[kind];
      k->pixels++;
      int m2 = IntMax(r2, IntMax(g2, b2));
      if (m2 > k->max_operand) k->max_operand = m2;
      if (!ppu->subtractColor) {
        int s = IntMax(r + r2, IntMax(g + g2, b + b2));
        if (s > k->max_result) k->max_result = s;
        if (s > 31) k->over31++;
        if (s > 47) k->over47++;
      } else {
        int d = IntMax(r2 - r, IntMax(g2 - g, b2 - b));  // how far below zero before the clamp
        if (d > k->max_result) k->max_result = d;
        if (d > 0) k->over31++;   // clamped at 0
        if (d > 15) k->over47++;  // below -0.5 of full scale
      }
    }
  } while (cw_clip_math >>= 1, ++windex < cwin.nr);
}

// The sprite evaluation of ppu_evaluateSprites (same order, limits and skips), but keeping, per pixel, the
// priority of the first opaque sprite and checking every later opaque sprite pixel against it. The SNES gives a
// pixel to the lowest-numbered opaque sprite and only then weighs its priority against the backgrounds; drawing
// sprites by priority class gives a different picture where a later sprite has a higher priority.
void CensusSpriteLine(Ppu *ppu, int line, CensusSpriteStats *st) {
  if (ppu->forcedBlank)
    return;
  int8 first_prio[kPpuXPixels];
  memset(first_prio, -1, sizeof(first_prio));
  int index = 0, index_end = index;
  int spritesLeft = 32 + 1, tilesLeft = 34 + 1;
  uint8 spriteSizes[2] = { kSpriteSizes[ppu->objSize][0], kSpriteSizes[ppu->objSize][1] };
  int extra_left_right = ppu->extraLeftRight;
  if (ppu->renderFlags & kPpuRenderFlags_NoSpriteLimits)
    spritesLeft = tilesLeft = 1024;
  uint32 hi = 0, any = 0, sprites_on_line = 0;
  do {
    int yy = ppu->oam[index] >> 8;
    if (yy == 0xf0)
      continue;
    int row = (line - yy) & 0xff;
    int highOam = ppu->oam[0x100 + (index >> 4)] >> (index & 15);
    int spriteSize = spriteSizes[(highOam >> 1) & 1];
    if (row >= spriteSize)
      continue;
    int x = (ppu->oam[index] & 0xff) + (highOam & 1) * 256;
    x -= (x >= 256 + extra_left_right) * 512;
    if (x <= -(spriteSize + extra_left_right))
      continue;
    if (--spritesLeft == 0) {
      st->lines_at_sprite_limit++;
      break;
    }
    sprites_on_line++;
    int oam1 = ppu->oam[index + 1];
    int objAdr = (oam1 & 0x100) ? ppu->objTileAdr2 : ppu->objTileAdr1;
    if (oam1 & 0x8000)
      row = spriteSize - 1 - row;
    int prio = (oam1 & 0x3000) >> 12;
    for (int col = 0; col < spriteSize; col += 8) {
      if (col + x > -8 - extra_left_right && col + x < 256 + extra_left_right) {
        if (--tilesLeft == 0) {
          st->lines_at_tile_limit++;
          goto done;
        }
        int usedCol = oam1 & 0x4000 ? spriteSize - 1 - col : col;
        int usedTile = ((((oam1 & 0xff) >> 4) + (row >> 3)) << 4) | (((oam1 & 0xf) + (usedCol >> 3)) & 0xf);
        uint16 *addr = &ppu->vram[(objAdr + usedTile * 16 + (row & 0x7)) & 0x7fff];
        uint32 plane = addr[0] | addr[8] << 16;
        int px_left = IntMax(-(col + x + kPpuExtraLeftRight), 0);
        int px_right = IntMin(256 + kPpuExtraLeftRight - (col + x), 8);
        int8 *dst = first_prio + col + x + px_left + kPpuExtraLeftRight;
        for (int px = px_left; px < px_right; px++, dst++) {
          int shift = oam1 & 0x4000 ? px : 7 - px;
          uint32 bits = plane >> shift;
          int pixel = (bits >> 0) & 1 | (bits >> 7) & 2 | (bits >> 14) & 4 | (bits >> 21) & 8;
          if (pixel == 0)
            continue;
          if (dst[0] < 0) {
            dst[0] = prio;
          } else {
            // only pixels that are on screen count
            int sx = (int)(dst - first_prio) - kPpuExtraLeftRight;
            if (sx >= 0 && sx < 256) {
              if (prio != dst[0]) any++;
              if (prio > dst[0]) hi++;
            }
          }
        }
      }
    }
  } while ((index = (index + 2) & 0xff) != index_end);
done:
  st->pixels_later_higher += hi;
  st->pixels_different += any;
  if (hi) st->lines_later_higher++;
  if (sprites_on_line > st->max_sprites_on_line) st->max_sprites_on_line = sprites_on_line;
}
