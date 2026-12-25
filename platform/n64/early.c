/* The early show: see early.h. */
#include <libdragon.h>
#include "early.h"
#include "frametime.h"
#include "backend.h"

static zn_early_t *volatile sEarly[2];      /* the frames queued and not yet shown, by frame number & 1 */
static volatile uint32_t sShownTo;          /* the last frame shown (from either side) */

static void show_early(zn_early_t *e, bool in_vi) {
    zn_fb_show_now(e->fb, e->pad_read, e->frame, in_vi);
    e->shown = true;
    sShownTo = e->frame;
}

static void on_drawn(uint32_t n) {
    zn_early_t *e = sEarly[n & 1];
    if (!e || e->frame != n || e->shown)
        return;
    e->drawn = true;
    if (sShownTo != n - 1)
        return;                             /* the one before not shown yet: early_vi, or the loop, shows it after */
    /* Past the retrace after its top: display_show now puts it up at the next one (top_vi + 2). Before that,
     * libdragon would put it up at top_vi + 1: held for early_vi. */
    if (ft_retraces() - e->top_vi >= 1)
        show_early(e, false);
}

/* At each retrace (registered before ft_init: runs after frametime's count and before libdragon's display callback,
 * which then puts the frame up at this very retrace). It counts as up at once (ft_shown_in_vi): counted as waiting for
 * the next retrace, it would make the paced loop sit that one out (zn_early_must_wait), and a frame just over a retrace
 * long would come out late for nothing. */
static void early_vi(void) {
    uint32_t n = sShownTo + 1;
    zn_early_t *e = sEarly[n & 1];
    if (e && e->frame == n && e->drawn && !e->shown && ft_retraces() - e->top_vi >= 2)
        show_early(e, true);
}

void zn_early_init(bool on) {
    if (!on)
        return;
    s64_backend_on_drawn(on_drawn);
    register_VI_handler(early_vi);
}

void zn_early_arm(zn_early_t *e, zn_fb_t *fb, uint32_t pad_read, uint32_t top_vi) {
    e->fb = fb;
    e->pad_read = pad_read;
    e->top_vi = top_vi;
    e->frame = s64_backend_queued() + 1;
    e->drawn = false;
    e->shown = false;
    sEarly[e->frame & 1] = e;
}

void zn_early_finish(zn_early_t *e) {
    disable_interrupts();
    bool mine = !e->shown;                  /* claimed here: the interrupts show it no more */
    e->shown = true;
    enable_interrupts();
    if (mine) {
        ft_showing(e->pad_read);
        zn_fb_show(e->fb);
        sShownTo = e->frame;
    }
}

bool zn_early_must_wait(uint32_t last) {
    disable_interrupts();                   /* the count and the queue as one: an interrupt's show changes both */
    uint32_t shown = sShownTo, waiting = ft_shows_waiting();
    enable_interrupts();
    if (shown + 1 < last)
        return true;                        /* the frame before the last one queued is not even shown */
    return waiting > (shown == last ? 1u : 0u);
}
