/*
 * The abstract drawing operations: the contract between the frame builder (builder.c) and its backends, the PC
 * rasteriser (snes64/host/raster.c) and the N64's RDP and RSP.
 *
 * Two 256-wide targets, the main and the sub screen, of 16-bit pixels: a BGR555 colour and one more bit, as the
 * console keeps them:
 *   main  bit 15: colour math applies to the layer that owns the pixel
 *   sub   the second operand of colour math: a sub-screen layer's colour, or the fixed colour where the sub screen
 *         shows its backdrop (or where colour math does not read the sub screen at all); bit 15: halve the result
 *         here when colour math halves (the SNES does not halve against the sub screen's backdrop)
 * Each op names its target and the bit it writes. Textures hold CGRAM indices (CI8); index 0 is transparent and
 * never a colour, because a SNES layer's colour 0 is transparent and CGRAM 0 is the backdrop, drawn by FILL.
 * Draws are opaque copies of their non-zero texels: the builder orders them back to front and has already removed
 * from each sprite the pixels another sprite owns, so no op blends.
 *
 * After the layers, MATH combines main with sub in place by the SNES colour-math rule, and BRIGHTNESS applies the
 * master brightness. Rows the builder cannot express (BG modes 0 and 2-6, hires) come as FALLBACK with a reason.
 */
#ifndef SNES64_RENDER_DRAWLIST_H
#define SNES64_RENDER_DRAWLIST_H

#include <stdint.h>

enum {
    S64_OP_FILL = 1,        /* the rectangle <- colour */
    S64_OP_PLANE,           /* the rectangle <- a retained plane's texels, wrapping (plane.h) */
    S64_OP_IMAGE,           /* the rectangle <- an image's texels, no wrap (sprites) */
    S64_OP_MATH,            /* rows y0..y1: main <- colour math (main, sub) */
    S64_OP_BRIGHTNESS,      /* rows y0..y1: the master brightness, the last step */
    S64_OP_FALLBACK,        /* rows y0..y1 the builder cannot express; reason in fallback.reason */
    S64_OP_SCALED,          /* one row <- a texel row sampled at a fixed step (unrotated mode 7 lines) */
    S64_OP_MOSAIC,          /* the rectangle <- an image of samples, each stretched over a mosaic block (builder.c) */
};

enum { S64_MAIN = 0, S64_SUB = 1 };

enum {                      /* S64_OP_FALLBACK reasons */
    S64_FB_MODE = 1,        /* a BG mode other than 1 */
    S64_FB_MOSAIC,
    S64_FB_MIDFRAME_MEMORY, /* VRAM, CGRAM or OAM written while lines were drawn */
    S64_FB_UNSUPPORTED,     /* a register setting the builder does not handle yet (16x16 tiles, hires, ...) */
};

typedef struct s64_plane s64_plane_t;

/* The colour window as regions: edges[0] = 0 < edges[1] < ... < edges[n] = 256. */
typedef struct {
    int16_t edges[6];
    uint8_t n;              /* regions */
    uint8_t keep;           /* bit r: region r keeps the main colour (else clipped to black) */
    uint8_t allow;          /* bit r: colour math may apply in region r */
} s64_cwin_t;

typedef struct {
    uint8_t subtract, half;
    uint8_t add_sub;        /* the second operand is the sub screen (else the fixed colour everywhere); for reference */
    uint8_t effect;         /* 0: the op changes no pixel (no clip, and math adds or subtracts nothing): skip it */
    uint8_t clip_only;      /* effect, but only by clipping: the regions whose keep bit is 0 turn black, the rest
                             * stays as drawn (the math adds or subtracts black, without halving) */
    uint16_t fixed;         /* BGR555; for reference, the sub screen already holds it */
    s64_cwin_t win;
} s64_math_t;

typedef struct {
    uint8_t kind, target;
    uint8_t mark;           /* 0 or 1: bit 15 of every pixel written */
    uint8_t reserved;
    int16_t x0, y0, x1, y1; /* target rectangle; x1 and y1 exclusive */
    union {
        struct { uint16_t color; } fill;
        /* texel at ((u + x - x0) mod w, (v + y - y0) mod h) of the plane; with lines (a scroll band, builder.c), at
         * ((u + lines[y - y0] + x - x0) mod w, ...): each row its own horizontal scroll */
        struct { const s64_plane_t *plane; int16_t u, v; const uint16_t *lines; } plane;
        /* texel at (u + x - x0, v + y - y0) of the image */
        struct { const uint8_t *texels; int16_t stride, u, v; } image;
        /* (one row, y1 = y0 + 1) texel floor((s + (x - x0) * ds) / 256) of the w texels, s and ds in 1/256 texel;
         * every texel read lies in [0, w). Within what an RDP texture rectangle holds: w at most 1024 and a multiple
         * of 8, 0 <= s < 1024 * 256 with its low 3 bits 0 (s10.5), |ds| < 8192 (s5.10) */
        struct { const uint8_t *texels; int16_t w, ds; int32_t s; } scaled;
        /* texel (floor((s + (x - x0) * ds) / 1024), floor((t + (y - y0) * dt) / 1024)) of the image, s, t, ds and dt
         * in 1/1024 texel: as an RDP texture rectangle steps them (S and T s10.5: s and t multiples of 32 below
         * 1024 * 1024; DsDx and DtDy s5.10), so the console draws it exactly. Every texel read lies in [0, w) x
         * [0, h); the rows are 8-byte aligned (stride a multiple of 8) and h * stride fits TMEM's 2 KB. Drawn in a
         * 1-cycle mode that writes the op's mark where the band's colour math reads it (schedule.h). */
        struct { const uint8_t *texels; int16_t stride, w, h, ds, dt; int32_t s, t; } mosaic;
        s64_math_t math;
        struct { uint8_t level; } brightness;      /* 0-15 */
        struct { uint8_t reason; } fallback;
    };
} s64_op_t;

/* A band: a run of rows drawn alike, and its ops. */
typedef struct {
    int32_t first;          /* its first op; its ops end where the next band's begin (band[nbands].first = n) */
    int16_t y0, y1;         /* its rows */
    uint8_t math;           /* its colour math: S64_BAND_MATH_* */
    uint8_t level;          /* its brightness, 0-15 */
} s64_band_t;

enum {
    S64_BAND_MATH_NONE = 0, /* changes no pixel: the sub screen is not read */
    S64_BAND_MATH_CLIP,     /* only clips (the MATH op's clip_only): the sub screen is not read */
    S64_BAND_MATH_FULL,     /* adds, subtracts or halves: reads the sub screen */
};

/*
 * A mosaic's samples, made before any op is drawn: the image's texel (x, y), x0 <= x < x1, y0 <= y < y1, <- the plane's
 * texel ((u + (x - x0) * step) mod w, (v + (y - y0) * step) mod h), step 2 to 16. The console's RDP draws the plane so
 * shrunk into the image (rdplist_sample). Texels of an op's image that no sample made are the last frame's.
 */
typedef struct {
    const s64_plane_t *plane;
    uint8_t *texels;        /* the image: 64-byte aligned, */
    int16_t stride;         /* its rows this many bytes apart (a multiple of 8) */
    int16_t u, v, step;
    int16_t x0, y0, x1, y1;
} s64_sample_t;

typedef struct {
    s64_op_t *ops;
    int n, cap;
    const s64_sample_t *samples;
    int nsamples;
    int overflow;           /* ops that did not fit (the list is then not the frame) */
    int fallback_rows;
    /* Bands: band[i]'s ops draw rows of their own, which no other band's ops touch, so a backend may interleave the
     * bands' ops in any way that keeps each band's own order (schedule.h). band[nbands].first = n. */
    const s64_band_t *band;
    int nbands;
} s64_drawlist_t;

#endif
