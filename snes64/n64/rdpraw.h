/*
 * Raw RDP command encoders for the renderer's hand-built command lists (rdplist.c).
 *
 * Packed as libdragon's rdpq.h / rdpq_rect.h pack them (n64brew "Reality Display Processor/Commands"), but written
 * straight into a buffer, without rdpq's per-call RSP fixups and autosync. That makes the caller responsible for:
 *   - syncs: SYNC_LOAD before a load that follows a primitive reading TMEM, SYNC_TILE before changing a tile
 *     descriptor a pending primitive uses, SYNC_PIPE before a mode change;
 *   - the cycle mode: rectangles in copy (and fill) mode have inclusive lower-right corners and, in copy mode,
 *     DsDx 4.0 (rdpq's RDPQCmd_RectEx does this on the RSP).
 * Coordinates here are whole pixels and texels.
 */
#ifndef SNES64_N64_RDPRAW_H
#define SNES64_N64_RDPRAW_H

#include <stdint.h>
#include <surface.h>

static inline uint64_t rdpraw_cmd(uint32_t hi, uint32_t lo) {
    return ((uint64_t)hi << 32) | lo;
}

/* Opcodes as libdragon's rdpq.h (RDPQ_CMD_SYNC_*). (SYNC_LOAD is 0x26; 0x31 is a slot the RDP ignores.) */
static inline uint64_t rdpraw_sync_load(void) { return (uint64_t)0x26 << 56; }
static inline uint64_t rdpraw_sync_pipe(void) { return (uint64_t)0x27 << 56; }
static inline uint64_t rdpraw_sync_tile(void) { return (uint64_t)0x28 << 56; }

/*
 * SET_PRIM_DEPTH: the depth (0..0x7FFF) and delta (a power of two, or 0) that primitives use when the render mode
 * takes Z from the primitive (rectangles have no other Z). Needs no sync (libdragon's rdpq_set_prim_depth_raw).
 */
static inline uint64_t rdpraw_set_prim_depth(uint16_t z, uint16_t dz) {
    return rdpraw_cmd(0x2Eu << 24, ((uint32_t)(z & 0x7FFF) << 16) | dz);
}

/* SET_COLOR_IMAGE: the RDRAM image the RDP draws into; width in pixels (the row stride). After a SYNC_PIPE. */
static inline uint64_t rdpraw_set_color_image(tex_format_t fmt, uint32_t width, uint32_t phys) {
    return rdpraw_cmd((0x3Fu << 24) | (((uint32_t)fmt & 0x1F) << 19) | ((width - 1) & 0x3FF), phys & 0x3FFFFFF);
}

/* SET_TEXTURE_IMAGE: the RDRAM image later loads read from; width in texels (the row stride). */
static inline uint64_t rdpraw_set_texture_image(tex_format_t fmt, uint32_t width, uint32_t phys) {
    return rdpraw_cmd((0x3Du << 24) | (((uint32_t)fmt & 0x1F) << 19) | ((width - 1) & 0x3FF), phys & 0x3FFFFFF);
}

/*
 * SET_TILE: tmem and line in bytes (multiples of 8). mask_s / mask_t: 0 clamps (to the tile size), n > 0 wraps
 * every 2^n texels.
 */
static inline uint64_t rdpraw_set_tile(int tile, tex_format_t fmt, uint32_t tmem, uint32_t line, int palette, int mask_s,
                                       int mask_t) {
    uint32_t hi = (0x35u << 24) | (((uint32_t)fmt & 0x1F) << 19) | (((line / 8) & 0x1FF) << 9) | ((tmem / 8) & 0x1FF);
    uint32_t lo = ((uint32_t)tile << 24) | (((uint32_t)palette & 15) << 20) | ((uint32_t)(mask_t == 0) << 19) |
                  (((uint32_t)mask_t & 15) << 14) | ((uint32_t)(mask_s == 0) << 9) | (((uint32_t)mask_s & 15) << 4);
    return rdpraw_cmd(hi, lo);
}

/* LOAD_TILE: texels [s0, s1) x [t0, t1) of the texture image into the tile's TMEM. */
static inline uint64_t rdpraw_load_tile(int tile, int s0, int t0, int s1, int t1) {
    return rdpraw_cmd((0x34u << 24) | (((uint32_t)(s0 << 2) & 0xFFF) << 12) | ((uint32_t)(t0 << 2) & 0xFFF),
                      ((uint32_t)tile << 24) | (((uint32_t)((s1 << 2) - 4) & 0xFFF) << 12) |
                          ((uint32_t)((t1 << 2) - 4) & 0xFFF));
}

/* SET_TILE_SIZE: the tile's [s0, s1) x [t0, t1); texture coordinates are taken relative to (s0, t0). */
static inline uint64_t rdpraw_set_tile_size(int tile, int s0, int t0, int s1, int t1) {
    return rdpraw_cmd((0x32u << 24) | (((uint32_t)(s0 << 2) & 0xFFF) << 12) | ((uint32_t)(t0 << 2) & 0xFFF),
                      ((uint32_t)tile << 24) | (((uint32_t)((s1 << 2) - 4) & 0xFFF) << 12) |
                          ((uint32_t)((t1 << 2) - 4) & 0xFFF));
}

/*
 * TEXTURE_RECTANGLE, 1:1: the screen's [x0, x1) x [y0, y1) (non-negative, already clipped) from texel (s, t) at the
 * top-left. copy: copy-mode form. Writes two words, returns the next free one.
 */
static inline uint64_t *rdpraw_texrect(uint64_t *p, int tile, int x0, int y0, int x1, int y1, int s, int t, int copy) {
    uint32_t xr = (uint32_t)x1 << 2, yr = (uint32_t)y1 << 2, dsdx = 1u << 10;
    if (copy) {
        xr -= 4;
        yr -= 4;
        dsdx <<= 2;
    }
    p[0] = rdpraw_cmd((0x24u << 24) | ((xr & 0xFFF) << 12) | (yr & 0xFFF),
                      ((uint32_t)tile << 24) | ((((uint32_t)x0 << 2) & 0xFFF) << 12) | (((uint32_t)y0 << 2) & 0xFFF));
    p[1] = rdpraw_cmd((((uint32_t)(s << 5) & 0xFFFF) << 16) | ((uint32_t)(t << 5) & 0xFFFF), (dsdx << 16) | (1u << 10));
    return p + 2;
}

/*
 * TEXTURE_RECTANGLE in the 1- or 2-cycle mode, scaled: the screen's [x0, x1) x [y0, y1) from texel (s, t) at the
 * top-left, stepping dsdx and dtdy texels a pixel (s5.10: 1 << 10 is one texel). Writes two words.
 */
static inline uint64_t *rdpraw_texrect_scaled(uint64_t *p, int tile, int x0, int y0, int x1, int y1, int s, int t,
                                              uint32_t dsdx, uint32_t dtdy) {
    uint32_t xr = (uint32_t)x1 << 2, yr = (uint32_t)y1 << 2;
    p[0] = rdpraw_cmd((0x24u << 24) | ((xr & 0xFFF) << 12) | (yr & 0xFFF),
                      ((uint32_t)tile << 24) | ((((uint32_t)x0 << 2) & 0xFFF) << 12) | (((uint32_t)y0 << 2) & 0xFFF));
    p[1] = rdpraw_cmd((((uint32_t)(s << 5) & 0xFFFF) << 16) | ((uint32_t)(t << 5) & 0xFFFF),
                      ((dsdx & 0xFFFF) << 16) | (dtdy & 0xFFFF));
    return p + 2;
}

#endif
