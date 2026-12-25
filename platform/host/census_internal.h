// Shared between census.c and census_ppu.c (the census build only).
#pragma once
#include <stdint.h>

typedef struct Ppu Ppu;

// Colour math, by kind: 0 add sub-screen, 1 add fixed colour, 2 subtract sub-screen, 3 subtract fixed colour;
// +4 for the halved form. Values are in SNES 5-bit units.
enum { kMathKinds = 8 };
typedef struct CensusMathKind {
  uint64_t pixels;       // pixels where the math applied
  int max_operand;       // brightest channel of the colour added or subtracted
  int max_result;        // add: largest channel sum before clamping (31 = full scale, 47 = 1.5x); sub: deepest deficit
  uint64_t over31;       // add: pixels whose sum clamped; sub: pixels clamped at 0
  uint64_t over47;       // add: pixels past 1.5x full scale; sub: pixels more than half scale below 0
} CensusMathKind;

typedef struct CensusMathStats {
  CensusMathKind kind[kMathKinds];
  uint64_t clipped_pixels;  // main-screen colour forced to black by the colour window
} CensusMathStats;

typedef struct CensusSpriteStats {
  uint64_t pixels_later_higher;  // a later (higher-numbered) opaque sprite pixel with a higher priority
  uint64_t pixels_different;     // a later opaque sprite pixel with any different priority
  uint32_t lines_later_higher;
  uint32_t lines_at_sprite_limit;
  uint32_t lines_at_tile_limit;
  uint32_t max_sprites_on_line;
} CensusSpriteStats;

void CensusMathLine(Ppu *ppu, int y, CensusMathStats *st);
void CensusSpriteLine(Ppu *ppu, int line, CensusSpriteStats *st);
