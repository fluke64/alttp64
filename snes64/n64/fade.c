/*
 * The master brightness after drawing on the RSP (fade.h): the CPU side of rsp_fade.S.
 */
#include <libdragon.h>
#include "fade.h"

DEFINE_RSP_UCODE(rsp_fade);

#define CMD_BAND  0x0
#define CMD_STATS 0x1

static uint32_t sOvl;

void fade_init(void) {
    if (sOvl == 0) {
        sOvl = rspq_overlay_register(&rsp_fade);
    }
}

void fade_band(const void *src, int src_stride, void *dst, int dst_stride, int lines, int level, int flags) {
    assertf(sOvl != 0, "fade_init() first");
    assertf(((uintptr_t)src & 7) == 0 && ((uintptr_t)dst & 7) == 0, "fade: buffers must be 8-byte aligned");
    assertf((src_stride & 7) == 0 && (dst_stride & 7) == 0 && src_stride < 65536 && dst_stride < 65536,
            "fade: strides must be multiples of 8 bytes");
    assertf(lines >= 0 && lines < 65536 && level >= 0 && level <= 15 && (flags & ~31) == 0, "fade: bad band");
    assertf(!(flags & FADE_WIDE) || !(flags & (S64_FADE_32 | S64_FADE_TWICE)), "fade: 320 pixels only as they are");
    rspq_write(sOvl, CMD_BAND, ((uint32_t)flags << 16) | (uint32_t)lines, PhysicalAddr(src), PhysicalAddr(dst),
               ((uint32_t)src_stride << 16) | (uint32_t)dst_stride, (uint32_t)level);
}

void fade_stats(uint32_t *out) {
    assertf(((uintptr_t)out & 15) == 0, "fade_stats: out must be 16-byte aligned");
    data_cache_hit_writeback_invalidate(out, 16);
    rspq_write(sOvl, CMD_STATS, PhysicalAddr(out));
}
