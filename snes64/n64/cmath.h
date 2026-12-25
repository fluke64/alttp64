/*
 * SNES colour math on the RSP, exact (snes64/n64/rsp/rsp_cmath.S has the rules and the command layout).
 *
 * The RDP draws the main screen and the sub screen into two RGBA5551 buffers; cmath_band() then combines a band
 * of lines in place over the main screen, as the SNES does: add or subtract, halved or not, with the colour
 * window's clip-to-black and prevent-math regions. It is exact for every pair of 5-bit values, where the RDP's
 * combiner wraps once a channel sum passes 46.
 *
 * The pixel's bit 0 carries what the colour depth cannot:
 *   - main screen: whether colour math applies to the layer that owns the pixel (CMATH_INVERT flips the meaning,
 *     so the drawing can mark whichever set of layers is cheaper to mark);
 *   - sub screen: 1 for a pixel of a sub-screen layer, 0 where the fixed colour shows (the backdrop): the SNES
 *     halves only the former.
 * Lines are 256 pixels, or 320 (CMATH_WIDE). Buffers and strides are multiples of 8 bytes. The RDP must have finished drawing both
 * buffers (rdpq_fence() orders that on the RSP), and the CPU must not hold their lines in its data cache.
 */
#ifndef SNES64_N64_CMATH_H
#define SNES64_N64_CMATH_H

#include <stdint.h>

#define CMATH_SUB    1      /* subtract instead of add */
#define CMATH_HALF   2      /* halve the result where the sub pixel is a layer */
#define CMATH_INVERT 4      /* main bit 0 = 0 marks the pixels colour math applies to */
#define CMATH_DIAG_NODMA    8   /* timing only: no DMA, the pixel work on whatever DMEM holds */
#define CMATH_DIAG_NOPIXELS 16  /* timing only: the DMA, no pixel work */
#define CMATH_WIDE   32     /* lines of 320 pixels */

/* A region's bits */
#define CMATH_CLIP    1     /* the main colour becomes black (math still applies) */
#define CMATH_PREVENT 2     /* no colour math */

/*
 * The colour window along a line: five regions [edge[i-1], edge[i]) with edge[-1] = 0 and edge[4] the line's end, 256 (or
 * 320), so 0 <= edge[0] <= ... <= edge[3] <= 256 (an empty region has equal edges).
 */
typedef struct {
    uint16_t edge[4];
    uint8_t region[5];
} cmath_window_t;

/* A window with one region, [0, 256), with these bits. */
static inline cmath_window_t cmath_window_whole(int bits) {
    cmath_window_t w = { { 256, 256, 256, 256 }, { (uint8_t)bits, 0, 0, 0, 0 } };
    return w;
}

void cmath_init(void);

/* Combine `lines` lines: main (in and out) and sub start at their first line. Queued on the RSP. */
void cmath_band(void *main, int main_stride, const void *sub, int sub_stride, int lines, int flags,
                const cmath_window_t *win);

/* The same and, in the same pass, the picture at master brightness `level`, as fade_band would make it afterwards (fade.h). 15: as
 * cmath_band. No CMATH_INVERT below 15. */
void cmath_band_faded(void *main, int main_stride, const void *sub, int sub_stride, int lines, int flags,
                      const cmath_window_t *win, int level);

/*
 * The overlay's (cmath_band's) counters since the last call, written by the RSP into out (16-byte aligned, uncached reads):
 * out[0] RSP cycles inside cmath_band (62.5 MHz), out[1] bands, out[2] lines, out[3] window masks built.
 * Call rspq_wait() before reading.
 */
void cmath_stats(uint32_t *out);

#endif
