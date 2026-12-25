#pragma once
/*
 * Frame trace: when each drawn frame passed each stage, for a window of frames, dumped over the link
 * once the window is full (the dump stalls the game once; nothing is printed while frames are traced).
 *
 * Off unless ftr_init is called (payload.cfg trace=N, tracefrom=F). Times are the CPU's tick counter (TICKS_READ,
 * 46.875 MHz); a stage not passed is 0. Frames are the backend's numbers (s64_backend_draw's first frame is 1).
 * The SP stages are stamped by an SP interrupt handler registered after rspq's, so it runs first and sees the
 * syncpoint's signal still set; the DP stage by the frame's closing SYNC_FULL callback; the display's by a VI
 * handler kept in step with libdragon's display queue as frametime's is.
 *
 * The dump: "@R n" lines, one a frame, each stage in us from the frame's TOP ("-" when not passed), then "@V" lines with the
 * retraces' times in us from the window's first TOP. tools/frame-trace.py reads them.
 */
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FTR_TOP,        /* the loop's top: the pad read (given to the next frame drawn) */
    FTR_LOGIC,      /* the CPU's marks before the hand-over (ftr_cpu): the game's logic done */
    FTR_PPU,        /*   the PPU pass and its line capture done */
    FTR_BUILT,      /*   s64_build_frame done (the video RAM sync, sprites, bands) */
    FTR_WAITED,     /*   s64_backend_wait_layers done: the frame before's layers drawn */
    FTR_DECODED,    /*   s64_build_finish done: the cells left for after the wait decoded */
    FTR_FB,         /*   zn_fb_begin done: a framebuffer free */
    FTR_DRAW,       /* s64_backend_draw entered: the frame built */
    FTR_QUEUED,     /* s64_backend_draw left: its layers handed to the RDP */
    FTR_TAILQ,      /* its tail queued (late: after the next frame's sound) */
    FTR_LAYERS,     /* the RSP past the fence: the RDP has drawn its layers (SP) */
    FTR_PASSES,     /* the RSP past its colour math and fade pass (SP; a syncpoint added in trace builds only) */
    FTR_DRAWN,      /* its closing SYNC_FULL done: the doubling too (DP) */
    FTR_FINWAIT,    /* s64_backend_finish entered: the CPU waits for it */
    FTR_FINISHED,   /* s64_backend_finish left */
    FTR_SHOWN,      /* display_show */
    FTR_UP,         /* the retrace that puts it up (VI) */
    FTR_DPBUSY,     /* the RDP's busy counter (DP_BUSY, RDP clocks, 24 bits) at FTR_DRAWN: a raw value, not a time */
    FTR_N
} ftr_stage_t;

void ftr_init(uint32_t first_frame, uint32_t frames, void (*out)(const char *line));
bool ftr_on(void);                                  /* tracing now (inside the window) */
void ftr_top(void);                                 /* the loop's top: kept for the next frame drawn */
void ftr_mark(uint32_t frame, ftr_stage_t stage);   /* stamped now */
void ftr_cpu(ftr_stage_t stage);                    /* stamped now, for the frame being built (the next drawn) */
void ftr_expect(uint32_t frame, ftr_stage_t stage, int syncpoint);  /* stamped when the RSP passes the syncpoint */
void ftr_drawn(uint32_t frame);                     /* from the DP interrupt: FTR_DRAWN and FTR_DPBUSY */
void ftr_finished(uint32_t frame);                  /* FTR_FINISHED; the next display_show is this frame's */
void ftr_shown(void);                               /* right after display_show, interrupts off (video.c) */
void ftr_shown_frame(uint32_t frame, bool up_now);  /* the same for a frame shown before it was finished; up_now: from a VI
                                                     * handler, up at this very retrace */
void ftr_poll(void);                                /* once a frame: dumps the window once it is full */
