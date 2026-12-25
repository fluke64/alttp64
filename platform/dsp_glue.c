/*
 * zelda3's DSP (engine/snes/dsp.c) replaced at link time by the shared, exact one in snes64/audio/s64dsp.c. Shared by
 * the console build and the PC harness's S64DSP build; both link with --wrap=dsp_reset --wrap=dsp_write
 * --wrap=dsp_read --wrap=dsp_run --wrap=dsp_getSamples --wrap=dsp_saveload
 *
 * The sound driver (spc_player.c) only resets, writes, runs and reads out its Dsp, and the game saves and loads it
 * in snapshots; nothing reads its fields. So the shared DSP's state is the one that counts, and zelda3's Dsp is
 * brought up to date only around a snapshot (dsp_saveload: exported before, imported after, which serves saving and
 * loading alike). Its sampleOffset alone is kept current, since SpcPlayer_GenerateSamples reads it.
 *
 * With g_zn_s64dsp false every call goes to zelda3's own DSP, so the two can be timed in one binary.
 *
 * With g_zn_dspsplit as well, the job is made in its two halves (s64dsp_render_voices, then s64dsp_post), and with
 * g_zn_dsprsp (the console only) the second half on the RSP (snes64/n64/dsppost.h).
 *
 * With g_zn_dspplan the voices' half is planned (s64dsp_plan_voices) and its arithmetic made by the C model of the
 * RSP's (s64dsp_exec_voices), or with g_zn_dsprspv by the RSP (snes64/n64/dspvoices.h), queued before the echo and
 * output; a job the plan refuses is made as before (s64dsp_render_voices), counted by reason.
 *
 * With g_zn_dspasync as well, dsp_getSamples starts the frame's job and returns at once: the RSP makes the echo and
 * output while the CPU goes on, and zn_dsp_collect() waits for it and writes the samples into the buffer dsp_getSamples
 * was given. Every other way in (a write, a run, a read, a reset) collects first, so the DSP's state is whole whenever
 * anything uses it. The platform's loop collects before it pushes the samples, and before anything that can touch the
 * sound RAM: the game's logic (song uploads, snapshots). dsp_saveload stops the console if a job is still out, since
 * zelda3 copies the sound RAM before it calls it.
 *
 * With g_zn_dspjob (the frame as one job) the writes are logged with their sample position and dsp_run only counts; the
 * frame is made in one s64dsp_render when its samples are taken, or earlier when anything needs the DSP's state (a
 * read, a reset, a snapshot) or the log is full. The DSP's side sees the same writes and runs in the same order. What
 * moves is the driver's reading of the sound RAM (its song data) against the frame's echo writes: they would differ
 * only if the song data were inside the echo buffer, which the echo would wreck on a SNES too; the replays check it.
 */
#include <stddef.h>
#include <string.h>

#include "snes/dsp.h"
#include "dsp_glue.h"

#ifdef N64
#include <libdragon.h>
#include "dsppost.h"
#include "dspvoices.h"
#include "n64/xprof.h"
#define XP_START(s) xp_part_start(s)     /* the emux profiler's slots (replay test, ares) */
#define XP_STOP(s) xp_part_stop(s)
extern uint64_t g_zn_ticks_dsp, g_zn_ticks_out;
#define TICKS_BEGIN() uint64_t t0_ = get_ticks()
#define TICKS_END(acc) ((acc) += get_ticks() - t0_)
#else
#define XP_START(s) do { } while (0)
#define XP_STOP(s) do { } while (0)
#define TICKS_BEGIN() do { } while (0)
#define TICKS_END(acc) do { } while (0)
#endif

bool g_zn_s64dsp = true;
bool g_zn_dspjob;
bool g_zn_dspsplit;
bool g_zn_dspplan;
bool g_zn_dsprsp;
bool g_zn_dsprspv;
bool g_zn_dspasync;
uint32_t g_zn_dsp_plans[S64DSP_PLAN_REASONS];
uint64_t g_zn_ticks_rspwait;
uint64_t g_zn_ticks_job[ZN_JOB_TICKS];
uint32_t g_zn_dsp_reset_mismatch;
uint32_t g_zn_dsp_log_max, g_zn_dsp_log_flushes;
/* At the start of the 8 KB data cache, so that the stack of the voices' plan falls on g_dsp's interpolation table, which
 * the plan never reads. Placed anywhere else, the walk's busiest stack slots can meet its own counters (ptick) and
 * evict each other at every stretch: 0.5 to 0.75 ms a frame on the console. job_render checks it: g_zn_dsp_stack_met. */
static s64dsp_t g_dsp __attribute__((aligned(8192)));
bool g_zn_dsp_stack_met;

/* The job being logged: writes since the last render, and the samples counted since (g_pos). */
#define LOG_MAX 512
static s64dsp_write_t g_log[LOG_MAX];
static int g_nlog, g_pos, g_npos;     /* g_npos: write positions in the log (a split job takes S64DSP_SEGS - 1) */
static s64dsp_frame_t g_frame __attribute__((aligned(16)));
static s64dsp_plan_t g_plan __attribute__((aligned(16)));

#ifdef N64
/* The plan's records, spans to pieces, side by side (s64dsp.h): the walk writes them uncached. */
#define PLAN_RECORDS (offsetof(s64dsp_plan_t, hdr) - offsetof(s64dsp_plan_t, span))
_Static_assert(offsetof(s64dsp_plan_t, span) == 0 && offsetof(s64dsp_plan_t, entry) < offsetof(s64dsp_plan_t, piece) &&
               offsetof(s64dsp_plan_t, piece) < offsetof(s64dsp_plan_t, hdr), "the records side by side, first");
#endif

static bool g_queued;           /* a job's second half on the RSP, not yet taken into g_dsp */
static bool g_vqueued;          /* ... and its voices' arithmetic before it (g_zn_dsprspv) */

/* A dsp_getSamples whose samples are still on the RSP (async): where they go. */
static struct {
    bool on;
    Dsp *dsp;
    int16_t *data;
    int spf, nch;
    bool there;                 /* already in data (dsppost_end's direct) */
} g_out;

/* The second half on the RSP, if queued: waited for and taken into g_dsp. */
static void job_wait(void) {
#ifdef N64
    if (!g_queued)
        return;
    uint64_t t0 = get_ticks();
    dsppost_wait();
    uint64_t t1 = get_ticks();
    g_zn_ticks_rspwait += t1 - t0;
    if (g_vqueued)
        dspvoices_end(&g_dsp, &g_plan);
    uint64_t t2 = get_ticks();
    /* The output at the samples' own rate is a copy (out_samples): made here in one, straight from the RSP's. */
    bool plain = g_out.on && g_out.spf == S64DSP_FRAME && g_out.nch == 2 && ((uintptr_t)g_out.data & 3) == 0;
    g_out.there = dsppost_end(&g_dsp, &g_frame, plain ? g_out.data : NULL);
    g_zn_ticks_job[ZN_JOB_VEND] += t2 - t1;
    g_zn_ticks_job[ZN_JOB_PEND] += get_ticks() - t2;
    g_queued = g_vqueued = false;
#endif
}

/* The job logged since the last render. With run_on (dsp_getSamples, async) its second half may still be on the RSP
 * when this returns (g_queued); otherwise the job is whole in g_dsp. */
static void job_render(bool run_on) {
    if (g_nlog == 0 && g_pos == 0)
        return;
    if ((uint32_t)g_nlog > g_zn_dsp_log_max)
        g_zn_dsp_log_max = (uint32_t)g_nlog;
    if (g_zn_dspsplit) {
        bool planned = false;
        if (g_zn_dspplan) {
#ifdef N64
            /* The walk writes its records uncached (s64dsp.c: spans, entries, pieces): no line of them may be in the cache, where a
             * dirty one written back later would overwrite them (the array's lines from before the first plan). */
            static bool records_clean;
            if (!records_clean) {
                data_cache_hit_writeback_invalidate(g_plan.span, PLAN_RECORDS);
                records_clean = true;
            }
            /* The plan's frame and its lists of writes: from here down, about 1 KB. */
            uintptr_t sp;
            asm("move %0, $sp" : "=r"(sp));
            const uintptr_t top = sp & 8191, table = offsetof(s64dsp_t, gauss4);
            g_zn_dsp_stack_met = top < table + 1024 || top > table + sizeof(g_dsp.gauss4);
#endif
            /* The RSP's echo needs delays of 8 samples or more: a plan's jobs never fall to the CPU's. */
            XP_START(XP_PLAN);
            int why = s64dsp_plan_voices(&g_dsp, g_log, g_nlog, g_pos, &g_frame, &g_plan,
                                         g_zn_dsprsp ? S64DSP_PLAN_EDL8 : 0);
            XP_STOP(XP_PLAN);
            g_zn_dsp_plans[why]++;
            planned = why == S64DSP_PLAN_OK;
        }
        if (!planned) {
            s64dsp_render_voices(&g_dsp, g_log, g_nlog, g_pos, &g_frame);
        }
#ifdef N64
        if (planned && g_zn_dsprspv) {
            uint64_t t0 = get_ticks();
            XP_START(XP_RSPSET);
            dspvoices_begin(&g_plan, &g_frame);         /* the voices' arithmetic on the RSP, before the post */
            XP_STOP(XP_RSPSET);
            g_zn_ticks_job[ZN_JOB_VBEGIN] += get_ticks() - t0;
            g_vqueued = true;
        } else
#endif
        if (planned) {
#ifdef N64
            data_cache_hit_invalidate(g_plan.span, PLAN_RECORDS);  /* written uncached (s64dsp.c) */
#endif
            s64dsp_exec_voices(&g_plan, &g_frame);
            s64dsp_voices_end(&g_dsp, &g_plan);
        }
#ifdef N64
        if (g_zn_dsprsp) {
            /* The second half on the RSP (snes64/n64/dsppost.h). */
            uint64_t t0 = get_ticks();
            XP_START(XP_RSPSET);
            int q = dsppost_begin(&g_dsp, &g_frame);
            XP_STOP(XP_RSPSET);
            g_zn_ticks_job[ZN_JOB_PBEGIN] += get_ticks() - t0;
            assertf(q != DSPPOST_CPU || !g_vqueued, "a planned job's echo on the CPU");
            if (q != DSPPOST_CPU) {
                g_queued = true;
                if (!run_on || !g_zn_dspasync || q == DSPPOST_EDGE)
                    job_wait();
            }
        } else
#endif
        s64dsp_post(&g_dsp, &g_frame);
    } else {
        s64dsp_render(&g_dsp, g_log, g_nlog, g_pos);
    }
    g_nlog = 0;
    g_pos = 0;
    g_npos = 0;
}


const s64dsp_t *zn_s64dsp(void) {
    return &g_dsp;
}

/* The output step: the frame's samples into the caller's buffer, with dsp_getSamples' resampling (none at 534). */
static void out_samples(Dsp *dsp, int16_t *sampleData, int samplesPerFrame, int numChannels) {
    TICKS_BEGIN();
    const int16_t *buf = g_dsp.samples;
    if (samplesPerFrame == S64DSP_FRAME && numChannels == 2) {
        /* What the resampling below makes at 534: location steps by exactly 1.0 (534 is far below float's 24 bits),
         * so sample i is buf's i: a copy, without the float steps. Both the game and the replay test ask for this. */
        memcpy(sampleData, buf, S64DSP_FRAME * 2 * sizeof(int16_t));
        g_dsp.nsamples = 0;
        dsp->sampleOffset = 0;
        TICKS_END(g_zn_ticks_out);
        return;
    }
    float adder = 534.0f / samplesPerFrame;
    float location = 0.0f;
    for (int i = 0; i < samplesPerFrame; i++) {
        int sampleL = buf[((int)location) * 2];
        int sampleR = buf[((int)location) * 2 + 1];
        if (numChannels == 1) {
            sampleData[i] = (int16_t)((sampleL + sampleR) >> 1);
        } else {
            sampleData[i * 2] = (int16_t)sampleL;
            sampleData[i * 2 + 1] = (int16_t)sampleR;
        }
        location += adder;
    }
    g_dsp.nsamples = 0;
    dsp->sampleOffset = 0;
    TICKS_END(g_zn_ticks_out);
}

bool zn_dsp_ready(void) {
#ifdef N64
    return !g_out.on || !g_queued || dsppost_done();
#else
    return true;
#endif
}

void zn_dsp_collect(void) {
    if (!g_out.on)
        return;
    {
        TICKS_BEGIN();
        job_wait();
        TICKS_END(g_zn_ticks_dsp);
    }
    if (g_out.there) {
        g_dsp.nsamples = 0;             /* out_samples' end, the copy made */
        g_out.dsp->sampleOffset = 0;
    } else {
        out_samples(g_out.dsp, g_out.data, g_out.spf, g_out.nch);
    }
    g_out.on = g_out.there = false;
}

void __real_dsp_reset(Dsp *dsp);
void __real_dsp_write(Dsp *dsp, uint8_t adr, uint8_t val);
uint8_t __real_dsp_read(Dsp *dsp, uint8_t adr);
void __real_dsp_run(Dsp *dsp, int n);
void __real_dsp_getSamples(Dsp *dsp, int16_t *sampleData, int samplesPerFrame, int numChannels);
void __real_dsp_saveload(Dsp *dsp, SaveLoadFunc *func, void *ctx);

/* The reset state is zelda3's: s64dsp_reset is checked against it here (the replays reset once, at boot). */
void __wrap_dsp_reset(Dsp *dsp) {
    zn_dsp_collect();
    __real_dsp_reset(dsp);
    if (!g_zn_s64dsp)
        return;
    job_render(false);
    s64dsp_reset(&g_dsp, dsp->apu_ram);
    static Dsp check;
    check = *dsp;
    zn_dsp_export(&check, &g_dsp);
    if (memcmp(&check.ram, &dsp->ram, sizeof(Dsp) - offsetof(Dsp, ram)) != 0) {
        g_zn_dsp_reset_mismatch++;
        zn_dsp_import(&g_dsp, dsp);
    }
}

void __wrap_dsp_write(Dsp *dsp, uint8_t adr, uint8_t val) {
    if (!g_zn_s64dsp) {
        __real_dsp_write(dsp, adr, val);
        return;
    }
    zn_dsp_collect();
    if (g_zn_dspjob) {
        bool new_pos = g_nlog == 0 || g_log[g_nlog - 1].at != g_pos;
        if (g_nlog == LOG_MAX || (new_pos && g_npos == S64DSP_SEGS - 2)) {
            job_render(false);
            g_zn_dsp_log_flushes++;
            new_pos = true;
        }
        g_npos += new_pos;
        g_log[g_nlog].at = (uint16_t)g_pos;
        g_log[g_nlog].reg = adr;
        g_log[g_nlog].val = val;
        g_nlog++;
        return;
    }
    s64dsp_write(&g_dsp, adr, val);
}

uint8_t __wrap_dsp_read(Dsp *dsp, uint8_t adr) {
    if (!g_zn_s64dsp)
        return __real_dsp_read(dsp, adr);
    zn_dsp_collect();
    job_render(false);
    return s64dsp_read(&g_dsp, adr);
}

void __wrap_dsp_run(Dsp *dsp, int n) {
    zn_dsp_collect();
    TICKS_BEGIN();
    if (!g_zn_s64dsp) {
        __real_dsp_run(dsp, n);
    } else if (g_zn_dspjob) {
        g_pos += n;
        int made = g_dsp.nsamples + g_pos;     /* what zelda3's sampleOffset would be: stored samples, at most 534 */
        dsp->sampleOffset = (uint16_t)(made < S64DSP_FRAME ? made : S64DSP_FRAME);
    } else {
        s64dsp_run(&g_dsp, n);
        dsp->sampleOffset = g_dsp.nsamples;
    }
    TICKS_END(g_zn_ticks_dsp);
}

/* dsp_getSamples, reading the shared DSP's buffer. Async, with the job's second half on the RSP: the samples go
 * into sampleData at zn_dsp_collect(). */
void __wrap_dsp_getSamples(Dsp *dsp, int16_t *sampleData, int samplesPerFrame, int numChannels) {
    if (!g_zn_s64dsp) {
        TICKS_BEGIN();
        __real_dsp_getSamples(dsp, sampleData, samplesPerFrame, numChannels);
        TICKS_END(g_zn_ticks_out);
        return;
    }
    zn_dsp_collect();                   /* an earlier frame's, if it was never collected */
    {
        TICKS_BEGIN();
        job_render(true);               /* the frame's job, if any: the DSP's time, not the output's */
        TICKS_END(g_zn_ticks_dsp);
    }
    if (g_queued) {
        g_out.on = true;
        g_out.dsp = dsp;
        g_out.data = sampleData;
        g_out.spf = samplesPerFrame;
        g_out.nch = numChannels;
        dsp->sampleOffset = 0;          /* the driver's next frame starts from 0; g_dsp's count is cut at collection */
        return;
    }
    out_samples(dsp, sampleData, samplesPerFrame, numChannels);
}

void __wrap_dsp_saveload(Dsp *dsp, SaveLoadFunc *func, void *ctx) {
#ifdef N64
    /* zelda3 has already copied the sound RAM (InternalSaveLoad), which the job may still be writing. */
    assertf(!g_out.on, "dsp_saveload with the frame's sound still on the RSP: zn_dsp_collect() first");
#endif
    if (g_zn_s64dsp) {
        job_render(false);
        zn_dsp_export(dsp, &g_dsp);
    }
    __real_dsp_saveload(dsp, func, ctx);
    if (g_zn_s64dsp) {
        zn_dsp_import(&g_dsp, dsp);
        g_nlog = g_pos = 0;
    }
}
