#pragma once
/*
 * The emux profiler (ares v148 implements it): counts of cache misses, writebacks, instructions and cycles between
 * a start and a stop, read back by the ROM. Unused COP0 opcodes: the console ignores them, so xp_detect() is 0
 * there and nothing else here is called. libdragon's emux.h has these as preview API; the same encodings here.
 */
#include <stdbool.h>
#include <stdint.h>
#include <emux.h>

static inline bool xp_detect(void) {
    register uint64_t r asm("t0") = 0;
    __asm__ __volatile__(" .word %1\n" : "+r"(r) : "i"(EMUX_XDETECT(8, 1)) : "memory");
    return (r & EMUX_FEAT1_DETECT) && (r & EMUX_FEAT1_PROFILER);
}

static inline void xp_op_clear(int slot) {
    register int s asm("t0") = slot;
    __asm__ __volatile__(" .word %1\n" :: "r"(s), "i"(EMUX_XPROF(8, EMUX_PROF_CLEAR)) : "memory");
}

static inline void xp_start(int slot) {
    register int s asm("t0") = slot;
    __asm__ __volatile__(" .word %1\n" :: "r"(s), "i"(EMUX_XPROF(8, EMUX_PROF_START)) : "memory");
}

static inline void xp_stop(int slot) {
    register int s asm("t0") = slot;
    __asm__ __volatile__(" .word %1\n" :: "r"(s), "i"(EMUX_XPROF(8, EMUX_PROF_STOP)) : "memory");
}

static inline uint64_t xp_read(int slot, uint32_t metric) {
    register int s asm("t0") = slot;
    register uint64_t m asm("t1") = metric;
    __asm__ __volatile__(" .word %2\n" : "+r"(m) : "r"(s), "i"(EMUX_XPROFREAD(8, 9)) : "memory");
    return m;
}

/* The sound's parts in their own slots (replay.c reads them): 2 the driver, 3 the plan's walk, 4 the RSP calls'
 * setup; 5 s64_build_frame, 6 s64_build_finish (the cells decoded after the wait). g_xp_on: the replay test found
 * the profiler and logs the sound (sndlog=F) or slow frames (spikes=N). */
extern bool g_xp_on;
enum { XP_SOUND = 1, XP_DRIVER = 2, XP_PLAN = 3, XP_RSPSET = 4, XP_BUILD = 5, XP_FINISH = 6, XP_SLOTS = 7 };

static inline void xp_part_start(int slot) {
    if (g_xp_on)
        xp_start(slot);
}

static inline void xp_part_stop(int slot) {
    if (g_xp_on)
        xp_stop(slot);
}
