/* The PC rasteriser: see raster.h. */
#include <string.h>
#include "raster.h"
#include "../render/fade.h"
#include "../render/plane.h"
#include "../render/port.h"

enum { W = 320, H = 240 };             /* the largest picture */
static uint16_t g_buf[2][H][W];         /* main, sub: BGR555 | the op's bit in bit 15 */

/* zelda3's brightness table (snes/ppu.c PpuBeginDrawing): a 5-bit channel to 8 bits at brightness b, as the
 * console's RSP pass computes it (fade.h): applied after colour math, as there. */
static uint8_t bright8(int c, int b) { return (uint8_t)s64_fade8(c, b); }

static void do_math(const s64_op_t *op) {
    const s64_math_t *m = &op->math;
    for (int y = op->y0; y < op->y1; y++) {
        uint16_t *mainp = g_buf[0][y], *subp = g_buf[1][y];
        for (int r = 0; r < m->win.n; r++) {
            int keep = (m->win.keep >> r) & 1, allow = (m->win.allow >> r) & 1;
            uint32_t cmask = keep ? 0x1f : 0;
            for (int x = m->win.edges[r]; x < m->win.edges[r + 1]; x++) {
                uint16_t p = mainp[x];
                int cr = p & cmask, cg = (p >> 5) & cmask, cb = (p >> 10) & cmask;
                bool half = false;
                if (allow && (p & 0x8000)) {
                    uint16_t c2 = subp[x];              /* a sub layer's colour, or the fixed colour */
                    half = m->half && (c2 & 0x8000);
                    int r2 = c2 & 31, g2 = (c2 >> 5) & 31, b2 = (c2 >> 10) & 31;
                    if (m->subtract) {
                        cr = cr >= r2 ? cr - r2 : 0;
                        cg = cg >= g2 ? cg - g2 : 0;
                        cb = cb >= b2 ? cb - b2 : 0;
                    } else {
                        cr += r2, cg += g2, cb += b2;
                    }
                }
                if (half) {
                    cr >>= 1, cg >>= 1, cb >>= 1;
                } else {
                    cr = cr > 31 ? 31 : cr, cg = cg > 31 ? 31 : cg, cb = cb > 31 ? 31 : cb;
                }
                mainp[x] = (uint16_t)(cr | cg << 5 | cb << 10);
            }
        }
    }
}

void s64_raster_samples(const s64_drawlist_t *dl) {
    for (int k = 0; k < dl->nsamples; k++) {
        const s64_sample_t *j = &dl->samples[k];
        const s64_plane_t *p = j->plane;
        if ((uintptr_t)j->texels & 63 || j->stride & 7 || j->x1 > j->stride)
            s64_fail("raster: a sample image the RDP could not draw into");
        for (int y = j->y0; y < j->y1; y++) {
            uint8_t *out = j->texels + y * j->stride;
            if (j->x0 == 0 || k == 0 || j[-1].texels != j->texels || j[-1].y0 != j->y0)
                memset(out, 0xEE, (size_t)j->stride);   /* a sample drawn and not made shows, here */
            const uint8_t *row = p->texels + ((j->v + (y - j->y0) * j->step) & (p->h - 1)) * p->w;
            for (int x = j->x0; x < j->x1; x++)
                out[x] = row[(j->u + (x - j->x0) * j->step) & (p->w - 1)];
        }
    }
}

void s64_raster(const s64_drawlist_t *dl, const uint16_t *cgram, int width, int lines, uint32_t *out) {
    s64_raster_samples(dl);
    memset(out, 0, sizeof(uint32_t) * width * lines);
    for (int k = 0; k < dl->n; k++) {
        const s64_op_t *op = &dl->ops[k];
        uint16_t bit = (uint16_t)(op->mark ? 0x8000 : 0);
        switch (op->kind) {
        case S64_OP_FILL:
            for (int y = op->y0; y < op->y1; y++)
                for (int x = op->x0; x < op->x1; x++)
                    g_buf[op->target][y][x] = (uint16_t)((op->fill.color & 0x7fff) | bit);
            break;
        case S64_OP_PLANE: {
            const s64_plane_t *p = op->plane.plane;
            for (int y = op->y0; y < op->y1; y++) {
                const uint8_t *row = p->texels + ((op->plane.v + y - op->y0) & (p->h - 1)) * p->w;
                int u = op->plane.u + (op->plane.lines ? op->plane.lines[y - op->y0] : 0), xa, xb;
                if (!s64_plane_span(p, u, op->plane.v + y - op->y0, op->x0, op->x1, &xa, &xb))
                    continue;
                for (int x = xa; x < xb; x++) {
                    uint8_t t = row[(u + x - op->x0) & (p->w - 1)];
                    if (t)
                        g_buf[op->target][y][x] = (uint16_t)((cgram[t] & 0x7fff) | bit);
                }
            }
            break;
        }
        case S64_OP_IMAGE:
            for (int y = op->y0; y < op->y1; y++) {
                const uint8_t *row = op->image.texels + (op->image.v + y - op->y0) * op->image.stride;
                for (int x = op->x0; x < op->x1; x++) {
                    uint8_t t = row[op->image.u + x - op->x0];
                    if (t)
                        g_buf[op->target][y][x] = (uint16_t)((cgram[t] & 0x7fff) | bit);
                }
            }
            break;
        case S64_OP_SCALED:
            for (int x = op->x0; x < op->x1; x++) {
                int col = (op->scaled.s + (x - op->x0) * op->scaled.ds) >> 8;
                if (col < 0 || col >= op->scaled.w)
                    continue;           /* never, by the op's contract; the console would read a clamped texel */
                uint8_t t = op->scaled.texels[col];
                if (t)
                    g_buf[op->target][op->y0][x] = (uint16_t)((cgram[t] & 0x7fff) | bit);
            }
            break;
        case S64_OP_MOSAIC:         /* the RDP's stepping: texel floor(S + k * DsDx), floor(T + j * DtDy) */
            for (int y = op->y0; y < op->y1; y++) {
                int row = (op->mosaic.t + (y - op->y0) * op->mosaic.dt) >> 10;
                if (row < 0 || row >= op->mosaic.h)
                    s64_fail("raster: a mosaic op reads outside its rows");
                const uint8_t *r = op->mosaic.texels + row * op->mosaic.stride;
                for (int x = op->x0; x < op->x1; x++) {
                    int col = (op->mosaic.s + (x - op->x0) * op->mosaic.ds) >> 10;
                    if (col < 0 || col >= op->mosaic.w)
                        s64_fail("raster: a mosaic op reads outside its columns");
                    uint8_t t = r[col];
                    if (t)
                        g_buf[op->target][y][x] = (uint16_t)((cgram[t] & 0x7fff) | bit);
                }
            }
            break;
        case S64_OP_MATH:           /* skipped where the builder says it changes nothing, as the console skips it */
            if (op->math.effect)
                do_math(op);
            break;
        case S64_OP_BRIGHTNESS:
            for (int y = op->y0; y < op->y1; y++) {
                for (int x = 0; x < width; x++) {
                    uint16_t p = g_buf[0][y][x];
                    int b = op->brightness.level;
                    out[y * width + x] = (uint32_t)bright8(p & 31, b) << 16 | (uint32_t)bright8((p >> 5) & 31, b) << 8 |
                                     bright8((p >> 10) & 31, b);
                }
            }
            break;
        default:
            break;      /* FALLBACK: nothing to draw */
        }
    }
}
