/*
 * SNES colour math on the RSP (cmath.h): the CPU side of rsp_cmath.S.
 */
#include <libdragon.h>
#include "cmath.h"

DEFINE_RSP_UCODE(rsp_cmath);
DEFINE_RSP_UCODE(rsp_cmathf);                       /* the same source, with the fade in it */

#define CMD_BAND  0x0
#define CMD_STATS 0x1

static uint32_t sOvl, sOvlFade;

void cmath_init(void) {
    if (sOvl == 0) {
        sOvl = rspq_overlay_register(&rsp_cmath);
        sOvlFade = rspq_overlay_register(&rsp_cmathf);
    }
}

void cmath_band_faded(void *main, int main_stride, const void *sub, int sub_stride, int lines, int flags,
                      const cmath_window_t *win, int level) {
    assertf(sOvl != 0, "cmath_init() first");
    assertf(((uintptr_t)main & 7) == 0 && ((uintptr_t)sub & 7) == 0, "cmath: buffers must be 8-byte aligned");
    assertf((main_stride & 7) == 0 && (sub_stride & 7) == 0 && main_stride < 65536 && sub_stride < 65536,
            "cmath: strides must be multiples of 8 bytes");
    assertf(lines >= 0 && lines < 65536 && (flags & ~63) == 0, "cmath: bad band");
    const uint16_t *e = win->edge;
    assertf(e[0] <= e[1] && e[1] <= e[2] && e[2] <= e[3] && e[3] <= (flags & CMATH_WIDE ? 320 : 256),
            "cmath: window edges out of order");
    assertf(level >= 0 && level <= 15 && (level == 15 || !(flags & CMATH_INVERT)), "cmath: bad level");
    uint32_t bits = flags & CMATH_WIDE ? 1u << 15 : 0;
    flags &= ~CMATH_WIDE;
    for (int i = 0; i < 5; i++) {
        bits |= (uint32_t)(win->region[i] & 3) << (2 * i);
    }
    rspq_write(level < 15 ? sOvlFade : sOvl, CMD_BAND, ((uint32_t)flags << 16) | (uint32_t)lines, PhysicalAddr(main),
               PhysicalAddr(sub), ((uint32_t)main_stride << 16) | (uint32_t)sub_stride,
               (uint32_t)e[0] | ((uint32_t)e[1] << 9) | ((uint32_t)e[2] << 18) | (level < 15 ? (uint32_t)level << 27 : 0),
               (uint32_t)e[3] | (bits << 16));
}

void cmath_band(void *main, int main_stride, const void *sub, int sub_stride, int lines, int flags,
                const cmath_window_t *win) {
    cmath_band_faded(main, main_stride, sub, sub_stride, lines, flags, win, 15);
}

void cmath_stats(uint32_t *out) {
    assertf(((uintptr_t)out & 15) == 0, "cmath_stats: out must be 16-byte aligned");
    data_cache_hit_writeback_invalidate(out, 16);
    rspq_write(sOvl, CMD_STATS, PhysicalAddr(out));
}
