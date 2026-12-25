/*
 * The master brightness after drawing on the RSP (rsp_fade.S): a band of 16-bit lines,
 * drawn at brightness 15 (colour math included), into the picture shown at the band's level, exactly as
 * snes64/render/fade.h's s64_fade_line computes it: RGBA5551 at 5 bits a channel, or 32-bit at 8; once or each pixel
 * twice side by side ("4:3 SNES", in place of the RDP's doubling).
 */
#ifndef SNES64_N64_FADE_H
#define SNES64_N64_FADE_H

#include <stdint.h>
#include "../render/fade.h"

void fade_init(void);

/*
 * Queue a band: `lines` lines of 256 RGBA5551 pixels (320 with FADE_WIDE: 16-bit output, once) from src (stride src_stride bytes) to dst (stride dst_stride),
 * at level 0-15, flags S64_FADE_32 and/or S64_FADE_TWICE (fade.h). Addresses 8-byte aligned, strides multiples of 8.
 * src and dst may be the same lines for 16-bit output once (in place). It runs in queue order: after the RDP's work
 * only behind a fence (rdpq_fence).
 */
void fade_band(const void *src, int src_stride, void *dst, int dst_stride, int lines, int level, int flags);

/* Queue the overlay's counters to out (16-byte aligned, 16 bytes; read them after rspq_wait), then clear them:
 * RSP cycles in BAND (62.5 MHz), bands, lines. */
void fade_stats(uint32_t *out);

#define FADE_WIDE       4

/* Diagnostics for timing only: bits in fade_band's flags. */
#define FADE_NO_DMA     8
#define FADE_NO_PIXELS  16

#endif
