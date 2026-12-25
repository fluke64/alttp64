/*
 * The early show (early=1): a frame shown from the DP interrupt that says it is drawn (s64_backend_on_drawn), not when
 * the loop comes back to it after building the next frame. Frames stay in order: one is shown early only if the one
 * before is shown; otherwise the loop shows both. A frame is never put up before the second retrace after its top
 * (top_vi + 2): one drawn sooner is held and shown from a VI handler at that retrace. tail=overlap has no such
 * interrupt: early does nothing there. Used by game.c and replay.c.
 */
#ifndef ZN_EARLY_H
#define ZN_EARLY_H

#include <stdbool.h>
#include <stdint.h>
#include "zelda_n64.h"

typedef struct {
    zn_fb_t *fb;
    uint32_t frame;         /* its backend number (s64_backend_queued() + 1 when armed) */
    uint32_t pad_read;      /* ft_pad_read at its pad read (frametime.h) */
    uint32_t top_vi;        /* ft_retraces at its top */
    volatile bool drawn;    /* drawn, held for its retrace */
    volatile bool shown;
} zn_early_t;

/* Before ft_init (its VI handler must run after frametime's). Off: frames are only numbered, the loop shows them. */
void zn_early_init(bool on);
/* Before s64_backend_draw: its interrupt may come before the draw returns. */
void zn_early_arm(zn_early_t *e, zn_fb_t *fb, uint32_t pad_read, uint32_t top_vi);
/* After s64_backend_finish: shows the frame unless an interrupt has. */
void zn_early_finish(zn_early_t *e);
/* The paced loop's wait (game.c, replay.c), at a retrace: is the frame before `last` (the last one queued) still to be
 * put up? `last` itself may be shown already and waiting for its own retrace: that is no reason to wait. (A frame drawn
 * within ~0.1 ms after the retrace is shown by its interrupt before the loop looks.) */
bool zn_early_must_wait(uint32_t last);

#endif
