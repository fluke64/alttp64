/*
 * The N64 backend of the shared renderer: a draw list (snes64/render/drawlist.h) drawn by the RDP and the RSP, each
 * step measured to be exact on the console.
 *
 *   FILL         the RDP's fill mode, the op's bit in bit 0 of the pixel
 *   PLANE        rdplist_plane_rect: 8-row strips of the retained plane, one load of the visible columns each
 *   IMAGE        rdplist_blit (sprites, mode 7 and mosaic lines)
 *   MATH         the RSP overlay rsp_cmath (snes64/n64/cmath.h), after an rdpq_fence; skipped where the builder
 *                says it changes nothing, and then the sub screen is not drawn at all
 *   BRIGHTNESS   levels 1-14, cut to 5 bits a channel: a fade without RSP colour math through the TLUT and the fill
 *                colours; any other by the RSP's fade pass after the colour math (snes64/n64/fade.h, rsp_fade: in 4:3
 *                it writes the doubled picture, the RDP's doubling then skipped)
 *
 * Textures are CGRAM indices through one 256-entry TLUT (RGBA5551, entry 0 transparent). Layers draw in copy mode,
 * which writes bit 0 = 1; where a band's colour math needs a layer marked 0 (math does not apply to it), the layer
 * is drawn in the 1-cycle mode that writes 0, 27% slower.
 *
 * The fills and draws go in the order of snes64/render/schedule.h, not the list's: each render mode and target once
 * for as many bands as can use it, ops that continue each other down the screen as one (a mode 7 scene: one fill and
 * one image, where each band had its own fill, mode change and list). Colour math and the doubling come after a
 * fence; the doubling is a hand-built list too (rdplist_double16). An RSP syncpoint right after the fence tells the
 * CPU the layers are drawn (s64_backend_wait_layers).
 */
#ifndef SNES64_N64_BACKEND_H
#define SNES64_N64_BACKEND_H

#include <libdragon.h>
#include "../render/drawlist.h"

void s64_backend_init(void);

/*
 * Queue the frame and start it: main and sub are 16-bit surfaces of 256 x (the list's rows), or 320 x (its rows) for a frame
 * built that wide (s64_view_t; out is then NULL). It runs on while the
 * CPU goes on (the next frame's logic, sound and build): nothing the list points to (the planes' and images'
 * texels) may change until s64_backend_wait_layers returns, and the picture may not be shown until
 * s64_backend_finish returns. The list itself may be reused at once (the brightness steps are kept here).
 *
 * out: NULL, and main is the picture shown; or a 16-bit surface of 512 x (the list's rows), which receives the
 * picture doubled (every pixel twice, side by side, by the RDP after the colour math): "4:3 SNES" (video.c).
 *
 * At most one frame may be unfinished when the next is queued: the next frame can be queued as soon as the last
 * one's layers are drawn (s64_backend_wait_layers), while its colour math and doubling still run, and the last one
 * finished after. The queue runs in order, so the next frame's drawing into main and sub waits for the last one's
 * colour math and doubling to read them. main must stay valid until the frame is finished (rdpq's attach keeps the
 * pointer); sub and out are copied.
 *
 * The frame's tail is what follows its layers. Three orders (s64_backend_set_tail, payload.cfg tail=):
 *
 *   S64_TAIL_NOW      a chain: a fence (SYNC_FULL, the RSP waiting for the RDP), the RSP's colour math, the fade
 *                     pass or the RDP's doubling, the closing SYNC_FULL, all queued with the layers. The next
 *                     frame's layers wait for all of it: the frame takes the sum of its stages.
 *   S64_TAIL_LATE     the same tail queued only by s64_backend_tail (or the next call that needs it), so RSP work
 *                     queued meanwhile (the next frame's sound) runs while the RDP draws the layers.
 *   S64_TAIL_OVERLAP  the stages overlap: the layers' list ends with the SYNC_FULL that tells the CPU they are drawn,
 *                     and that is all the RDP does for the frame. Its tail is RSP work only: a wait for the RDP to
 *                     finish the layers, the colour math, the fade pass (which also writes the doubled picture: no RDP
 *                     doubling). The caller queues it with s64_backend_tail after the next frame's sound, so it starts
 *                     the moment the layers end, with no word from the CPU (and s64_backend_wait_layers waits for the
 *                     RSP to be past that wait). The next frame's layers go to the RDP through the RSP's high-priority
 *                     queue, ahead of whatever passes are still running, so neither waits for the other: for that the
 *                     caller gives consecutive frames different main and sub surfaces (two sets, alternating). The
 *                     frame is finished as in the other orders, after the next one is queued: pad to picture stays two
 *                     retraces if the caller starts each frame at a retrace.
 */
void s64_backend_draw(const s64_drawlist_t *dl, const uint16_t *cgram, surface_t *main, surface_t *sub,
                      surface_t *out);

typedef enum { S64_TAIL_NOW, S64_TAIL_LATE, S64_TAIL_OVERLAP } s64_tail_t;
/* The order of a frame's tail (above); the default is S64_TAIL_NOW. Set with no frame unfinished. */
void s64_backend_set_tail(s64_tail_t tail);

/* pieces=1: in tail=now and late, a 4:3 frame's colour math and the RDP's doubling go in pieces of 32 lines, each
 * piece doubled as soon as its colour math is done (the same pixels). Default off. Set between frames. */
void s64_backend_set_pieces(bool on);

/* Queue the newest frame's tail, if it is not queued yet (LATE and OVERLAP: call it after the next frame's sound is
 * queued). s64_backend_draw, s64_backend_wait_layers and s64_backend_finish call it themselves where they need
 * the tail. */
void s64_backend_tail(void);

/* Totals since boot, for the replay test's report: what the frames asked of the RDP and the RSP. */
typedef struct {
    uint32_t frames;
    uint32_t draws;         /* PLANE and IMAGE draws (ops that continue each other drawn as one: schedule.h) */
    uint32_t merged;        /* ops merged into the one before them (fills included) */
    uint32_t fills;         /* fill rectangles (backdrops, sub screens, clipped regions) */
    uint32_t lists;         /* hand-built lists started (rdplist_begin) */
    uint32_t handovers;     /* buffers of list commands handed to the RDP (one a frame unless a list outgrows its buffer) */
    uint32_t words;         /* 8-byte RDP command words in them */
    uint32_t modes;         /* render mode changes (work for rdpq's microcode on the RSP) */
    uint32_t targets;       /* colour image changes */
    uint32_t clip_bands;    /* colour math done as black fills (it only clipped) */
    uint32_t math_bands;    /* colour math done on the RSP (rsp_cmath bands) */
    uint32_t fade_bands;    /* the RSP's fade pass (rsp_fade runs of rows) */
    /* CPU ticks in s64_backend_draw by part: before the schedule (the TLUT), the schedule, rdpq's mode and fill
     * calls (attach and TLUT upload included), lists begun and ended (rdpq_exec), the lists' commands, and the rest
     * (colour math, the doubling, detach) */
    uint64_t t_prep, t_sched, t_rdpq, t_lists, t_emit, t_tail, t_all;
} s64_backend_stats_t;
s64_backend_stats_t s64_backend_stats(void);

/* Has the last frame queued finished on the RDP and the RSP? */
bool s64_backend_drawn(void);
/* Called from the DP interrupt when frame n's closing SYNC_FULL is done (tail=now and late: the frame is drawn, its
 * colour math and doubling included), before s64_backend_finish sees it. Frames are numbered from 1 in the order
 * s64_backend_draw queued them; s64_backend_queued gives the last one queued. */
void s64_backend_on_drawn(void (*cb)(uint32_t n));
uint32_t s64_backend_queued(void);

/* Wait until the RDP has drawn the last queued frame's layers (the fence before its colour math and doubling, or
 * its end if it has neither): from then on nothing reads what its list points to (the planes', sprite images' and
 * mode 7 and mosaic lines' texels, the TLUT), and the builder may write them. Its colour math and doubling may
 * still run. */
void s64_backend_wait_layers(void);
/* s64_backend_wait_layers would not wait: the last frame queued has its layers drawn, and no earlier one is drawing. */
bool s64_backend_layers_done(void);

/* Wait for the oldest unfinished frame to finish on the RDP and the RSP (its closing SYNC_FULL): its picture, shown
 * (draw's main, or its out), is then complete. Frames are finished in the order they were queued. */
void s64_backend_finish(surface_t *shown);

#endif
