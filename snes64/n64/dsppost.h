/*
 * The echo and output half of the shared DSP's job (s64dsp_post, snes64/audio/s64dsp.h) on the RSP:
 * snes64/n64/rsp/rsp_dsppost.S, exact to the C version.
 *
 *     s64dsp_render_voices(d, log, nlog, n, &frame);     // the CPU: the voices
 *     int q = dsppost_begin(d, &frame);                  // queued on the RSP, which starts on it at once
 *     if (q != DSPPOST_CPU) {
 *         ... other work (none when q is DSPPOST_EDGE) ...
 *         dsppost_wait();                                 // the RSP is past the job
 *         dsppost_end(d, &frame, NULL);                   // its samples and state into d
 *     }                                                   // DSPPOST_CPU: the job was made on the CPU (s64dsp_post)
 *
 * While a job is queued nothing may touch d's echo and output state, the frame, or the sound RAM (d->aram, which
 * the RSP reads and writes by DMA). dsppost_begin writes the CPU's data cache of the echo bytes the job touches
 * back and drops it; dsppost_end drops it again (the RSP wrote them). The RSP's DMA moves whole 8-byte blocks: the
 * up to 7 bytes beside a chunk's ends go back as they came, so the CPU must not write those either while the job
 * runs, nor anything else in the 16-byte cache lines the echo bytes share (a dirty line written back later would
 * undo the RSP's bytes). Inside the sound RAM that is the rule above. With a sound RAM that is not 16-byte aligned
 * (zelda3's is a field of its SpcPlayer) the first and last lines also hold bytes of whatever lies around it: a job
 * whose echo bytes reach into those lines is DSPPOST_EDGE, and the caller must wait for it before anything else runs.
 *
 * Jobs with an echo delay under 8 samples (EDL 0) in any segment are made on the CPU instead (counted): within
 * eight lanes a sample would read what another wrote.
 */
#ifndef SNES64_N64_DSPPOST_H
#define SNES64_N64_DSPPOST_H

#include <stdbool.h>
#include <stdint.h>

#include "../audio/s64dsp.h"

#define DSPPOST_CPU   0     /* made on the CPU (EDL 0): nothing to wait for */
#define DSPPOST_QUEUED 1    /* on the RSP */
#define DSPPOST_EDGE  2     /* on the RSP, its echo bytes in a cache line shared with memory beside the sound RAM */

void dsppost_init(void);
int dsppost_begin(s64dsp_t *d, const s64dsp_frame_t *f);
bool dsppost_done(void);        /* the queued job finished: dsppost_wait would not wait */
void dsppost_wait(void);
/* The job's samples and state into d. direct (NULL: none; 4-byte aligned, room for a frame's stereo samples): if the job made
 * a whole frame's samples, they go there and not into d->samples, a copy fewer, and it returns true. */
bool dsppost_end(s64dsp_t *d, const s64dsp_frame_t *f, int16_t *direct);

/* Jobs made on the CPU instead (EDL 0); jobs that were DSPPOST_EDGE. */
extern uint32_t g_dsppost_cpu_jobs, g_dsppost_edge_jobs;

/*
 * The overlay's counters since the last call, written by the RSP into out (16-byte aligned, read uncached):
 * out[0] RSP cycles in jobs (62.5 MHz), out[1] jobs, out[2] samples (unused, 0), out[3] pieces.
 * Call rspq_wait() before reading.
 */
void dsppost_stats(uint32_t *out);

#endif
