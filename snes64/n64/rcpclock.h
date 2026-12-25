/*
 * Frame-time measurement helpers for libdragon ROMs: CPU ticks and the RDP's own counters.
 *
 * The RDP counters (DP_CLOCK, DP_BUSY, DP_PIPE_BUSY, DP_TMEM_BUSY at 0xA4100010..1C) count RDP clock cycles,
 * 62.5 MHz, 24 bits wide (268 ms). Clear them at the start of a measured stretch, read them after rspq_wait().
 */
#ifndef SNES64_N64_RCPCLOCK_H
#define SNES64_N64_RCPCLOCK_H

#include <stdint.h>
#include <rdp.h>
#include <n64sys.h>

#define RDP_HZ 62500000u

typedef struct {
    uint32_t clock, busy, pipe, tmem;
} rdp_counters_t;

static inline void rdp_counters_clear(void) {
    *DP_STATUS = DP_WSTATUS_RESET_CLOCK_COUNTER | DP_WSTATUS_RESET_CMD_COUNTER | DP_WSTATUS_RESET_PIPE_COUNTER |
                 DP_WSTATUS_RESET_TMEM_COUNTER;
}

static inline rdp_counters_t rdp_counters_read(void) {
    rdp_counters_t c;
    c.clock = *DP_CLOCK & 0xFFFFFF;
    c.busy = *DP_BUSY & 0xFFFFFF;
    c.pipe = *DP_PIPE_BUSY & 0xFFFFFF;
    c.tmem = *DP_TMEM_BUSY & 0xFFFFFF;
    return c;
}

/* RDP cycles to microseconds. */
static inline uint32_t rdp_us(uint32_t cycles) {
    return (uint32_t)(((uint64_t)cycles * 1000000u) / RDP_HZ);
}

/* CPU ticks (get_ticks(), 46.875 MHz) to microseconds. */
static inline uint32_t cpu_us(uint64_t ticks) {
    return (uint32_t)TICKS_TO_US(ticks);
}

#endif
