/*
 * What the shared renderer needs from its machine. On the N64 the RDP reads textures the CPU wrote, so the CPU's
 * data cache must be written back first; on the PC there is nothing to do.
 */
#ifndef SNES64_RENDER_PORT_H
#define SNES64_RENDER_PORT_H

#include <stdint.h>

/* Bit counts. The VR4300 has no count-zeros or population-count instruction: GCC's builtins become calls to
 * __ctzdi2 and __popcountdi2. On the N64 these are inline: the lowest set bit times a de Bruijn constant indexes a
 * table; a SWAR sum. x != 0 for the count-zeros. */
#ifdef N64
static const uint8_t s64_kDeBruijn64[64] = {
    0, 1, 48, 2, 57, 49, 28, 3, 61, 58, 50, 42, 38, 29, 17, 4, 62, 55, 59, 36, 53, 51, 43, 22, 45, 39, 33, 30, 24, 18,
    12, 5, 63, 47, 56, 27, 60, 41, 37, 16, 54, 35, 52, 21, 44, 32, 23, 11, 46, 26, 40, 15, 34, 20, 31, 10, 25, 14, 19,
    9, 13, 8, 7, 6 };
static inline int s64_ctz64(uint64_t x) { return s64_kDeBruijn64[((x & -x) * 0x03f79d71b4cb0a89ull) >> 58]; }
static inline int s64_popcount64(uint64_t x) {
    x -= (x >> 1) & 0x5555555555555555ull;
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
    return (int)((x * 0x0101010101010101ull) >> 56);
}
#else
static inline int s64_ctz64(uint64_t x) { return __builtin_ctzll(x); }
static inline int s64_popcount64(uint64_t x) { return __builtin_popcountll(x); }
#endif
static inline int s64_ctz32(uint32_t x) { return s64_ctz64(x); }

#ifdef N64
#include <libdragon.h>
static inline void s64_writeback(const void *p, unsigned long n) { data_cache_hit_writeback(p, n); }
/* A clock for the builder's own breakdown, in microseconds. */
static inline uint32_t s64_now_us(void) { return (uint32_t)TICKS_TO_US(get_ticks()); }
/* The CPU's tick counter, for breakdowns finer than a microsecond (s64_ticks_us converts a sum). */
static inline uint32_t s64_ticks(void) { return (uint32_t)get_ticks(); }
static inline uint32_t s64_ticks_us(uint64_t t) { return (uint32_t)TICKS_TO_US(t); }
/* Claim the data cache lines of p .. p + n (16-byte aligned, n a multiple of 16) without reading them from RAM
 * (VR4300 CACHE "Create Dirty Exclusive", op 0x0D): for a buffer about to be overwritten whole. A byte left
 * unwritten would carry whatever the line held before. */
static inline void s64_claim(void *p, unsigned long n) {
    for (char *a = p, *e = a + n; a < e; a += 16)
        __asm__ volatile("cache 0x0D, 0(%0)" : : "r"(a) : "memory");
}
/* Eight texels (s64_store8's order) straight into RAM, past the data cache: for texels only the RDP reads (the
 * planes' cells, plane.c), so none takes a cache line. dst 8-byte aligned. A CPU reader of such texels must invalidate
 * its lines first (s64_invalidate). */
static inline void s64_store8_ram(uint8_t *dst, uint64_t v) { *(volatile uint64_t *)UncachedAddr(dst) = v; }
static inline void s64_invalidate(const void *p, unsigned long n) { data_cache_hit_invalidate((void *)(uintptr_t)p, n); }
/* Stop with a message (libdragon's assertion screen). */
static inline void s64_fail(const char *what) { assertf(0, "%s", what); __builtin_unreachable(); }
#else
#include <stdio.h>
#include <stdlib.h>
static inline void s64_writeback(const void *p, unsigned long n) { (void)p; (void)n; }
static inline uint32_t s64_now_us(void) { return 0; }
static inline uint32_t s64_ticks(void) { return 0; }
static inline uint32_t s64_ticks_us(uint64_t t) { (void)t; return 0; }
static inline void s64_claim(void *p, unsigned long n) { (void)p; (void)n; }
static inline void s64_invalidate(const void *p, unsigned long n) { (void)p; (void)n; }
static inline void s64_fail(const char *what) { fprintf(stderr, "%s\n", what); abort(); }
#endif

#endif
