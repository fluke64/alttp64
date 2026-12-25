/*
 * Frame-time readout: CPU, RSP and RDP time per frame, averaged over 60 frames.
 *
 *     ft_init(names, n);                       // once; names of up to FT_SECTIONS CPU sections
 *     for (;;) {
 *         ft_frame_begin();                    // top of the main loop
 *         ft_mark(0); game_logic();            // time from one mark to the next goes to the earlier section
 *         ft_mark(1); build_frame();
 *         ft_frame_end();                      // the CPU's work for the frame is done (before any vsync wait)
 *         ...
 *         ft_report_t r;
 *         if (ft_report_ready(&r)) ft_report_link(&r);
 *     }
 *
 * What each figure is:
 *   cpu    frame_begin to frame_end (get_ticks), sections likewise; average and worst over the window.
 *   rdp    DP_BUSY cycles counted between two frame_begins (the RDP's own counter, 62.5 MHz), average and worst.
 *          Nothing else may clear the RDP counters while this runs.
 *   rsp    the share of 4 kHz samples at which the RSP was not halted. libdragon's queue halts the RSP when it runs
 *          out of commands, so this is its working time, but it includes any time it waits for room in the RDP's
 *          FIFO. A sampled figure: about +-2% over 60 frames.
 *   late   frames that took more than one video retrace (frame_begin to frame_begin), and the retraces counted.
 *   lag    pad to picture: from the frame's pad read (ft_pad_read; the replay test: the frame's start) to the retrace
 *          at which libdragon puts the frame up, average and worst in us over the window's frames shown.
 *   ai     the sound output running dry: the audio interface found idle after it had started, looked at on every
 *          retrace and at every ft_audio_push (only a push starts it again, so no gap is missed): gaps begun in the
 *          window, the looks that found it idle, and the fewest samples queued at a push (its slack).
 */
#ifndef SNES64_N64_FRAMETIME_H
#define SNES64_N64_FRAMETIME_H

#include <stdint.h>
#include <stdbool.h>

#define FT_SECTIONS 6
#define FT_WINDOW 60

typedef struct {
    uint32_t frames;
    uint32_t cpu_avg_us, cpu_max_us;
    uint32_t sec_avg_us[FT_SECTIONS];
    uint32_t rdp_avg_us, rdp_max_us;
    uint32_t rsp_permille;              /* RSP awake, per thousand samples */
    uint32_t rsp_samples;
    uint32_t late, retraces;
    uint32_t lag_avg_us, lag_max_us;    /* pad to picture (ft_showing to the retrace that puts the frame up) */
    uint32_t ai_gaps, ai_idle;          /* the sound output dry: gaps begun, looks that found it idle */
    uint32_t ai_min, ai_bufs;           /* fewest samples queued at a push; of how many at most */
} ft_report_t;

void ft_init(const char *const *section_names, int sections);
void ft_frame_begin(void);
void ft_mark(int section);
void ft_frame_end(void);
/* Pad to picture. ft_pad_read: the time of the frame's pad read, kept with the frame. ft_showing: given it just
 * before the frame goes to display_show. ft_shown: called with interrupts off right after each display_show (video.c),
 * so a queue here stays in step with libdragon's, which puts up the frames shown in order, one a retrace; a frame shown
 * with no ft_showing before it is kept in the queue and not counted. */
uint32_t ft_pad_read(void);
/* The same time marked with whether the frame's picture is lit (not all black), for ft_held. */
uint32_t ft_pad_lit(uint32_t pad_read, bool lit);
void ft_showing(uint32_t pad_read);
void ft_shown(void);
void ft_shown_pad(uint32_t pad_read);               /* ft_shown with the pad's time given (an interrupt's show) */
/* The same from a VI handler that runs between this one's and libdragon's: the frame goes up at this very retrace, so it
 * is counted now and never waiting (true), unless this retrace already puts up one shown before it (false). */
bool ft_shown_in_vi(uint32_t pad_read);
/* Frames given to display_show and not yet put up (0 once the last one shown is on screen). */
uint32_t ft_shows_waiting(void);
/* Retraces that put up no new picture since the first, and those of them with a lit one on screen (ft_pad_lit): what a
 * player can see of a late frame. (The loop's own count, "late", books a black load's lost retrace on the light frame
 * after it, whose top comes late.) */
uint32_t ft_held(uint32_t *lit);
/* Video retraces counted since ft_init. */
uint32_t ft_retraces(void);
/* Is the sound output dry? The caller's (sndout.h), asked with interrupts off; until given, the hardware's busy flag. */
void ft_audio_idle(bool (*idle)(void));
/* Call right before samples are queued for the output: how many are queued now, of how many at most. */
void ft_audio_push(int queued, int most);
/* Microseconds to the next retrace, about (240p, NTSC). */
uint32_t ft_retrace_left_us(void);
/* Gaps begun since ft_init (the "ai gaps" figure, not cleared). */
uint32_t ft_ai_gaps(void);
bool ft_report_ready(ft_report_t *out);

/* "@T ..." on the USB link (link.h): one line per report. */
void ft_report_link(const ft_report_t *r);

/* The RSP sampling timer on or off (it costs a little CPU in interrupts). On after ft_init. */
void ft_rsp_sampling(bool on);

#endif
