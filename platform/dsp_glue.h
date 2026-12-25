/* zelda3's DSP replaced by snes64/audio's exact one (dsp_glue.c). */
#ifndef PLATFORM_DSP_GLUE_H
#define PLATFORM_DSP_GLUE_H

#include <stdbool.h>
#include <stdint.h>

#include "../snes64/audio/s64dsp.h"

extern bool g_zn_s64dsp;                /* true (default): the shared DSP; false: zelda3's own */
extern bool g_zn_dspjob;                /* the shared DSP: the frame as one job (logged writes, one render) */
extern bool g_zn_dspsplit;              /* the job: in two halves, the voices and the echo and output */
extern bool g_zn_dspplan;               /* the voices' half planned (s64dsp_plan_voices), its arithmetic by the C model */
extern bool g_zn_dsprsp;                /* the second half on the RSP (the console only) */
extern bool g_zn_dsprspv;               /* ... and the planned voices' arithmetic too (the console only) */
extern uint32_t g_zn_dsp_plans[S64DSP_PLAN_REASONS];    /* jobs planned [0], and not planned by reason */
extern bool g_zn_dspasync;              /* ... running on after dsp_getSamples, until zn_dsp_collect() */
extern uint64_t g_zn_ticks_rspwait;     /* the CPU's wait for it */
/* The job's RSP calls on the CPU, in clock ticks (the console only): their setup and cache work. */
enum { ZN_JOB_VBEGIN, ZN_JOB_PBEGIN, ZN_JOB_VEND, ZN_JOB_PEND, ZN_JOB_TICKS };
extern uint64_t g_zn_ticks_job[ZN_JOB_TICKS];
extern uint32_t g_zn_dsp_log_max;       /* job: the most writes in one job */
extern uint32_t g_zn_dsp_log_flushes;   /* job: renders forced by a full log (still exact) */
extern uint32_t g_zn_dsp_reset_mismatch;    /* resets where s64dsp_reset differed from zelda3's (0 expected) */
extern bool g_zn_dsp_stack_met;         /* the console: the plan's stack met its data in the cache (false expected) */
const s64dsp_t *zn_s64dsp(void);        /* for its counters: echo_overlaps, bad_writes */
/* async: the frame's job finished and its samples written where dsp_getSamples was asked for them (dsp_glue.c).
 * Call it before using those samples and before the game's logic runs again. Nothing to do otherwise. */
void zn_dsp_collect(void);
/* true: zn_dsp_collect() would not wait for the RSP (no job out, or it has finished). */
bool zn_dsp_ready(void);

/* dsp_convert.c: every field of zelda3's Dsp to the shared DSP's state and back (the sound RAM pointer included on
 * import; the Dsp keeps its own). */
struct Dsp;
void zn_dsp_import(s64dsp_t *d, const struct Dsp *z);
void zn_dsp_export(struct Dsp *z, const s64dsp_t *d);

#endif
