/*
 * The echo and output half of the shared DSP's job on the RSP (dsppost.h): the CPU side of rsp_dsppost.S.
 */
#include <libdragon.h>
#include <stddef.h>
#include <string.h>

#include "dsppost.h"

DEFINE_RSP_UCODE(rsp_dsppost);

#define CMD_POST  0x0
#define CMD_STATS 0x1

/* A segment as the RSP reads it (rsp_dsppost.S): the coefficients split for its multiplies. */
typedef struct {
    int16_t fir_hi[8];
    uint16_t fir_lo[8];
    int16_t vol_hi[8];          /* mvol_l, mvol_r, evol_l, evol_r, efb, efb, keep, 0 */
    uint16_t vol_lo[8];
    uint16_t start, n, esa, edl, flags, pad[3];
} rsp_seg_t;
_Static_assert(sizeof(rsp_seg_t) == 80, "rsp_dsppost.S reads 80-byte segment records");

/* The job's state as the RSP reads and writes it. */
typedef struct {
    int16_t hl[8], hr[8];       /* the last eight filter inputs, oldest first */
    uint16_t echo_index, echo_remain;
    uint16_t pad[6];
} rsp_state_t;
_Static_assert(sizeof(rsp_state_t) == 48, "rsp_dsppost.S moves the state in 32 + 16 bytes");

/* rsp_dsppost.S reads a window of 64 samples from each of the four sums arrays, SUMS_PITCH bytes apart. */
_Static_assert(sizeof(((s64dsp_frame_t *)0)->sums[0]) == 1152, "rsp_dsppost.S: SUMS_PITCH");
_Static_assert(offsetof(s64dsp_frame_t, sums) == 0, "the frame's sums at its start (8-byte aligned)");

static rsp_seg_t sSeg[S64DSP_SEGS] __attribute__((aligned(16)));
static rsp_state_t sState __attribute__((aligned(16)));
static int16_t sOut[S64DSP_SUMS_GROUPS][2][8] __attribute__((aligned(16)));
static uint32_t sOvl;
static rspq_syncpoint_t sSync;
uint32_t g_dsppost_cpu_jobs, g_dsppost_edge_jobs;

void dsppost_init(void) {
    if (sOvl == 0) {
        rspq_init();
        sOvl = rspq_overlay_register(&rsp_dsppost);
    }
}

/* The sound RAM's echo bytes the job reads and writes, as the RSP walks them (index, remain, the wrap to the
 * segment's delay), each span given to fn. */
static void echo_spans(const s64dsp_t *d, const s64dsp_frame_t *f, void (*fn)(volatile void *, unsigned long)) {
    unsigned idx = d->echo_index, rem = d->echo_remain;
    for (int g = 0; g < f->nseg; g++) {
        const s64dsp_post_t *p = &f->seg[g];
        unsigned left = p->n;
        while (left > 0) {
            unsigned k = rem == 0 ? 0x10000 : rem;
            if (k > left)
                k = left;
            unsigned a = (p->esa + idx * 4) & 0xffff;
            unsigned len = k * 4;
            if (a + len > 0x10000) {        /* past the end of sound RAM: on at its start */
                fn(d->aram + a, 0x10000 - a);
                fn(d->aram, a + len - 0x10000);
            } else {
                fn(d->aram + a, len);
            }
            idx = (idx + k) & 0xffff;
            rem = (rem - k) & 0xffff;
            if (rem == 0) {
                rem = p->edl;
                idx = 0;
            }
            left -= k;
        }
    }
}

/* Whether an echo span's cache lines reach past the sound RAM (dsppost.h: DSPPOST_EDGE). */
static uintptr_t sRamBase;
static bool sEdge;

static void edge_check(volatile void *p, unsigned long len) {
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)15, b = ((uintptr_t)p + len + 15) & ~(uintptr_t)15;
    if (a < sRamBase || b > sRamBase + 0x10000)
        sEdge = true;
}

/* c << (16 - k) as hi << 16 + lo: hi = c >> k (signed), lo = (c mod 2^k) << (16 - k) (unsigned). */
static void split(int c, int k, int16_t *hi, uint16_t *lo) {
    *hi = (int16_t)(c >> k);
    *lo = (uint16_t)((c & ((1 << k) - 1)) << (16 - k));
}

int dsppost_begin(s64dsp_t *d, const s64dsp_frame_t *f) {
    assertf(sOvl != 0, "dsppost_init() first");
    assertf(((uintptr_t)f & 7) == 0, "dsppost: the frame 8-byte aligned");
    for (int g = 0; g < f->nseg; g++) {
        if (f->seg[g].edl < 8) {
            g_dsppost_cpu_jobs++;
            s64dsp_post(d, f);
            return DSPPOST_CPU;
        }
    }
    for (int g = 0; g < f->nseg; g++) {
        const s64dsp_post_t *p = &f->seg[g];
        rsp_seg_t *r = &sSeg[g];
        for (int k = 0; k < 8; k++)
            split(p->fir[k], 6, &r->fir_hi[k], &r->fir_lo[k]);
        const int vols[6] = { p->mvol_l, p->mvol_r, p->evol_l, p->evol_r, p->efb, p->efb };
        for (int k = 0; k < 6; k++)
            split(vols[k], 7, &r->vol_hi[k], &r->vol_lo[k]);
        r->vol_hi[6] = (p->flags & S64DSP_POST_MUTE) ? 0 : (int16_t)-1;
        r->vol_lo[6] = 0;
        r->vol_hi[7] = 0;
        r->vol_lo[7] = 0;
        r->start = p->start;
        r->n = p->n;
        r->esa = p->esa;
        r->edl = p->edl;
        r->flags = p->flags;
        r->pad[0] = r->pad[1] = r->pad[2] = 0;
    }
    /* The ring at fir_index holds the oldest of the last eight. */
    for (int j = 0; j < 8; j++) {
        sState.hl[j] = d->fir_l[(d->fir_index + j) & 7];
        sState.hr[j] = d->fir_r[(d->fir_index + j) & 7];
    }
    sState.echo_index = d->echo_index;
    sState.echo_remain = d->echo_remain;

    data_cache_hit_writeback(sSeg, sizeof(sSeg[0]) * f->nseg);
    data_cache_hit_writeback(&sState, sizeof(sState));
    data_cache_hit_writeback(f->sums, sizeof(f->sums));
    data_cache_hit_writeback_invalidate(sOut, sizeof(sOut));
    echo_spans(d, f, data_cache_hit_writeback_invalidate);
    sRamBase = (uintptr_t)d->aram;
    sEdge = false;
    echo_spans(d, f, edge_check);
    rspq_write(sOvl, CMD_POST, PhysicalAddr(f->sums), PhysicalAddr(sSeg), PhysicalAddr(d->aram),
               PhysicalAddr(&sState), PhysicalAddr(sOut), ((uint32_t)f->nsamples << 16) | f->nseg);
    sSync = rspq_syncpoint_new();
    rspq_flush();                       /* the RSP starts on it now, not at the next wait */
    if (sEdge) {
        g_dsppost_edge_jobs++;
        return DSPPOST_EDGE;
    }
    return DSPPOST_QUEUED;
}

bool dsppost_done(void) {
    return rspq_syncpoint_check(sSync);
}

void dsppost_wait(void) {
    rspq_syncpoint_wait(sSync);
}

/* The first n samples of sOut (eight of the left, eight of the right, ...) as pairs, left first: two samples a pass. */
typedef uint32_t __attribute__((may_alias)) pair_t;
_Static_assert(offsetof(s64dsp_t, samples) % 4 == 0, "a stereo sample stored as one word");
static void interleave(pair_t *o, int n) {
    int i = 0;
    for (; i + 8 <= n; i += 8, o += 8) {
        const pair_t *l = (const pair_t *)(const void *)sOut[i >> 3][0], *r = l + 4;
        for (int k = 0; k < 4; k++) {
            uint32_t a = l[k], b = r[k];
            o[k * 2] = (a & 0xFFFF0000u) | b >> 16;
            o[k * 2 + 1] = a << 16 | (b & 0xFFFF);
        }
    }
    for (; i < n; i++)
        *o++ = (uint32_t)sOut[i >> 3][0][i & 7] << 16 | (uint16_t)sOut[i >> 3][1][i & 7];
}

bool dsppost_end(s64dsp_t *d, const s64dsp_frame_t *f, int16_t *direct) {
    data_cache_hit_invalidate(&sState, sizeof(sState));
    data_cache_hit_invalidate(sOut, sizeof(sOut));
    /* d's echo index is still the job's start. The CPU wrote none of these lines while the job ran (dsppost.h):
     * writing back is a no-op and the invalidate needs no alignment. */
    echo_spans(d, f, data_cache_hit_writeback_invalidate);
    int n = f->nsamples;
    int room = S64DSP_FRAME - d->nsamples;
    int keep = n < room ? n : (room > 0 ? room : 0);
    if (d->nsamples != 0 || keep != S64DSP_FRAME)
        direct = NULL;
    interleave((pair_t *)(void *)(direct ? direct : d->samples + d->nsamples * 2), keep);
    d->nsamples = (uint16_t)(d->nsamples + keep);
    const unsigned fn = (d->fir_index + n) & 7;
    for (int j = 0; j < 8; j++) {
        d->fir_l[(fn + j) & 7] = sState.hl[j];
        d->fir_r[(fn + j) & 7] = sState.hr[j];
    }
    d->fir_index = (uint8_t)fn;
    d->echo_index = sState.echo_index;
    d->echo_remain = sState.echo_remain;
    d->even_cycle ^= n & 1;
    return direct != NULL;
}

void dsppost_stats(uint32_t *out) {
    assertf(((uintptr_t)out & 15) == 0, "dsppost_stats: out must be 16-byte aligned");
    data_cache_hit_writeback_invalidate(out, 16);
    rspq_write(sOvl, CMD_STATS, PhysicalAddr(out));
}
