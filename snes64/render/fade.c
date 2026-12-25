/* The master brightness after drawing: see fade.h. */
#include "fade.h"

void s64_fade_line(const uint16_t *src, void *dst, int width, int level, int flags) {
    uint8_t m[32];                              /* s64_fade8 at this level, for each channel value */
    for (int c = 0; c < 32; c++)
        m[c] = (uint8_t)s64_fade8(c, level);
    uint16_t *d16 = dst;
    uint32_t *d32 = dst;
    int step = (flags & S64_FADE_TWICE) ? 2 : 1;
    for (int x = 0; x < width; x++) {
        uint16_t p = src[x];
        int r = m[p >> 11], g = m[(p >> 6) & 31], b = m[(p >> 1) & 31];
        if (flags & S64_FADE_32) {
            uint32_t q = (uint32_t)r << 24 | (uint32_t)g << 16 | (uint32_t)b << 8 | 0xFF;
            for (int k = 0; k < step; k++)
                d32[x * step + k] = q;
        } else {
            uint16_t q = (uint16_t)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1);
            for (int k = 0; k < step; k++)
                d16[x * step + k] = q;
        }
    }
}
