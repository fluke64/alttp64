/*
 * Sprites for the frame builder.
 *
 * Each sprite is decoded into an image of CGRAM indices (128 + 16 * palette + colour, 0 transparent), flips
 * applied. On the SNES a sprite-layer pixel belongs to the first sprite, in evaluation order, that is opaque there,
 * and each line evaluates at most 32 sprites and 34 eight-pixel slivers; only then does the owner's priority place
 * the pixel among the backgrounds. The builder finds each line's owners as zelda3's reference does
 * (snes/ppu.c ppu_evaluateSprites, including its range rules), and gives a sprite a private, masked copy of its
 * image wherever it lost pixels to another sprite or to a line limit. Drawn by priority class, the images then
 * give exactly the reference's sprite layer.
 *
 * Within a class the sprites are drawn in reverse evaluation order (the builder's lists): the first opaque one ends
 * on top, as on the SNES. Where a sprite overlaps only later sprites of its own or a lower class, that order alone
 * gives the owner's pixel (a lower class is beneath it, whatever lies between), and no line needs evaluating. Only
 * the lines where an earlier sprite of a lower class meets a later one of a higher class, or where a limit is
 * reached, are evaluated and the losers' images cleared.
 */
#ifndef SNES64_RENDER_SPRITES_H
#define SNES64_RENDER_SPRITES_H

#include <stdbool.h>
#include <stdint.h>
#include "ppu_state.h"

typedef struct {
    int16_t x;              /* the picture's column of the image's left edge: OAM x, -256..255, or moved by the view */
    uint8_t y;              /* OAM y, moved by the view: the image's first row is picture row y (rows wrap at 256) */
    uint8_t size;           /* 8, 16, 32 or 64 */
    uint8_t cls;            /* priority class 0-3 */
    uint8_t math;           /* palettes 4-7 take part in colour math */
    bool shown;             /* opaque on a visible line, owning the pixel there on the lines evaluated */
    bool masked;            /* `image` has pixels removed */
    uint8_t *image;         /* size * size texels (NULL for a frame with no line drawn) */
} s64_sprite_t;

typedef struct {
    s64_sprite_t spr[128];
    /* The images: 128 slots of the frame's largest sprite size, in one of two arenas used in turn, so that a frame
     * is built while the RDP still draws the one before from the other (32 KB each for 8 and 16 pixel sprites).
     * 16-byte aligned: the RDP loads from 8-byte aligned rows, and each image is claimed in whole cache lines. */
    uint8_t *arena[2];
    uint32_t arena_bytes[2];
    /* Each decoded sprite's rows as opacity masks, column c at bit 63 - c (stride: the frame's larger size): the
     * line passes work on these, and touch an image only where it loses a pixel. */
    uint64_t *rowmask;
    uint32_t rowmask_bytes;
    int bank;
    int lines;
    uint8_t first;          /* the frame's first sprite in evaluation order (OAM's, the same on every line) */
    /* statistics for the last frame */
    int masked_count, limit_lines, decoded;
    int eval_lines;         /* lines evaluated (a lower class's sprite meets a later one of a higher class, or a
                             * limit is reached) */
    uint32_t us_decode, us_lines;               /* time in decoding and in the line passes (console only) */
} s64_sprites_t;

/*
 * Evaluate the frame's sprites. Lines whose state has forced blank are skipped (the reference evaluates none).
 * The sprite sizes and name bases come from each line's OBSEL, which this builder takes from the first
 * non-blank line; a frame whose lines differ there is refused (returns false).
 *
 * In the wide view (ppu_state.h, s64_view_t) a sprite at OAM y 240 is hidden, unless the frame's oam_above has a y for it: games put
 * there the ones they do not use, and rows above the SNES's screen show in the picture. The limits of 32 sprites and 34 slivers a line do not hold there (there is more
 * on a line than the SNES ever had).
 */
bool s64_sprites_build(s64_sprites_t *s, const s64_frame_t *f);

#endif
