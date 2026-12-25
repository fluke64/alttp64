/*
 * The voices' arithmetic on the RSP (dspvoices.h): the CPU side of rsp_dspvoices.S.
 */
#include <libdragon.h>
#include <stddef.h>

#include "dspvoices.h"

DEFINE_RSP_UCODE(rsp_dspvoices);

#define CMD_VOICES 0x0

/* The plan's layout as rsp_dspvoices.S reads it. */
_Static_assert(offsetof(s64dsp_plan_t, span) == 0 && sizeof(s64dsp_vspan_t) == 8 && S64DSP_VSPANS == 536,
               "SPN_STRIDE");
_Static_assert(sizeof(((s64dsp_frame_t *)0)->sums[0]) == 1152, "SUMS_PITCH");
_Static_assert(offsetof(s64dsp_plan_t, entry) == 34304 && sizeof(s64dsp_ventry_t) == 16 && S64DSP_VENTRIES == 160,
               "ENT_OFF");
_Static_assert(offsetof(s64dsp_ventry_t, data) == 8, "the entry's data at 8");
_Static_assert(offsetof(s64dsp_plan_t, piece) == 54784 && sizeof(s64dsp_vpiece_t) == 16 && S64DSP_VPIECES == 64,
               "PCS_OFF");
_Static_assert(offsetof(s64dsp_vpiece_t, vl_hi) == 8, "the piece's volumes at 8");
_Static_assert(offsetof(s64dsp_plan_t, hdr) == 62976 && sizeof(s64dsp_vhdr_t) == 4, "HDR_OFF");
_Static_assert(offsetof(s64dsp_plan_t, state) == 63520 && sizeof(s64dsp_vstate_t) == 48, "VST_OFF");
_Static_assert(offsetof(s64dsp_vstate_t, old) == 38 && offsetof(s64dsp_vstate_t, older) == 40, "old, older");
_Static_assert(offsetof(s64dsp_plan_t, lastout) == 63904 && offsetof(s64dsp_plan_t, lastg) == 64032, "LOUT_OFF");
_Static_assert(S64DSP_VWIN == 32 && S64DSP_VSTATES == 23 && S64DSP_VPIECES_WIN == 8 && S64DSP_VKON_WIN == 7,
               "rsp_dspvoices.S's buffers: DEC 752, ENT 256, PCS 128, SPN 256 bytes");

static uint32_t sOvl;

void dspvoices_init(void) {
    if (sOvl == 0) {
        rspq_init();
        sOvl = rspq_overlay_register(&rsp_dspvoices);
    }
}

void dspvoices_begin(s64dsp_plan_t *p, s64dsp_frame_t *f) {
    assertf(sOvl != 0, "dspvoices_init() first");
    assertf(((uintptr_t)p & 15) == 0 && ((uintptr_t)f & 7) == 0, "dspvoices: plan 16-, frame 8-byte aligned");
    assertf(p->nsamples >= 1 && p->nsamples <= S64DSP_FRAME_GROUPS * 8, "dspvoices: a planned job");
    /* The spans, entries and pieces: written uncached by the walk (s64dsp.c): none in the cache to write back. */
    const int nwin = (p->nsamples + S64DSP_VWIN - 1) / S64DSP_VWIN;
    data_cache_hit_writeback(p->hdr, nwin * sizeof(p->hdr[0]));
    /* The RSP reads the states and writes them, the last outputs and the sums: no CPU line of them may stay. */
    data_cache_hit_writeback_invalidate(p->state, sizeof(p->state) + sizeof(p->lastout) + sizeof(p->lastg));
    data_cache_hit_writeback_invalidate(f->sums, sizeof(f->sums));
    rspq_write(sOvl, CMD_VOICES, PhysicalAddr(p), PhysicalAddr(f->sums), p->nsamples);
}

void dspvoices_end(s64dsp_t *d, s64dsp_plan_t *p) {
    data_cache_hit_invalidate(p->state, sizeof(p->state) + sizeof(p->lastout) + sizeof(p->lastg));
    s64dsp_voices_end(d, p);
}
