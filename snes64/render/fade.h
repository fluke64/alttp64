/*
 * The master brightness, applied after drawing: the reference's 8-bit output is a
 * function of a pixel's final 5-bit colour and the level alone (zelda3 snes/ppu.c PpuBeginDrawing:
 * `((c << 3) | (c >> 2)) * brightness / 15` a channel, colour math's result included). So the picture can be drawn
 * at brightness 15 and faded afterwards, line by line. Portable: the C reference for the console's RSP pass
 * (snes64/n64/rsp/rsp_fade.S, which must match it on every pixel) and the PC model's BRIGHTNESS op.
 *
 * The RSP's arithmetic, proven equal for every channel value and level by snes64/tests/fade_test.c:
 *   v = (c * 33) >> 2                    the widening, (c << 3) | (c >> 2)
 *   o = (v * 4370 * L) >> 16             for L = 0..14 (4370 * 14 fits an unsigned 16-bit lane); v at L = 15
 * and the 5-bit output is o >> 3, which the RSP takes in one multiply: (v * ceil(65536 * L / 120)) >> 16 for
 * L = 0..15 (also proven there; at 15 it is c).
 */
#ifndef SNES64_RENDER_FADE_H
#define SNES64_RENDER_FADE_H

#include <stdint.h>

#define S64_FADE_32     1       /* 32-bit output, 0xRRGGBBFF (RGBA8888, 8 bits a channel); else RGBA5551 */
#define S64_FADE_TWICE  2       /* each pixel twice, side by side ("4:3 SNES") */

/* A 5-bit channel at brightness level 0-15, as 8 bits. */
static inline int s64_fade8(int c, int level) {
    return ((c << 3) | (c >> 2)) * level / 15;
}

/*
 * One line of `width` RGBA5551 pixels (the N64's framebuffer order: r << 11 | g << 6 | b << 1 | a) at `level`, into
 * dst: 32-bit pixels (S64_FADE_32), or RGBA5551 cut to 5 bits a channel with bit 0 set (at level 15 the same
 * colour; bit 0, which the video interface ignores, set); `width` or twice that many (S64_FADE_TWICE).
 */
void s64_fade_line(const uint16_t *src, void *dst, int width, int level, int flags);

#endif
