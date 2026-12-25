/*
 * The voices' arithmetic of the shared DSP's job on the RSP (s64dsp_exec_voices, snes64/audio/s64dsp.h):
 * snes64/n64/rsp/rsp_dspvoices.S, exact to the C model.
 *
 *     if (s64dsp_plan_voices(d, log, nlog, n, &frame, &plan, S64DSP_PLAN_EDL8) == S64DSP_PLAN_OK) {
 *         dspvoices_begin(&plan, &frame);                 // queued: the frame's sums
 *         dsppost_begin(d, &frame);                       // queued after it: the echo and output (dsppost.h)
 *         ... dsppost_wait() ...
 *         dspvoices_end(d, &plan);                        // the voices' end state into d
 *         dsppost_end(d, &frame, NULL);
 *     }
 *
 * While the job is queued nothing may touch the plan or the frame's sums. dspvoices_begin writes the CPU's data
 * cache of the plan back and drops its lines of the sums and of the plan's results; dspvoices_end drops the
 * results' lines again before it reads them.
 */
#ifndef SNES64_N64_DSPVOICES_H
#define SNES64_N64_DSPVOICES_H

#include "../audio/s64dsp.h"

void dspvoices_init(void);
void dspvoices_begin(s64dsp_plan_t *p, s64dsp_frame_t *f);
void dspvoices_end(s64dsp_t *d, s64dsp_plan_t *p);

#endif
