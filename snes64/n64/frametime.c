/* Frame-time readout: see frametime.h. */
#include <libdragon.h>
#include <string.h>
#include "frametime.h"
#include "link.h"
#include "rcpclock.h"

#define SP_STATUS_REG (*(volatile uint32_t *)0xA4040010)
#define AI_STATUS_REG (*(volatile uint32_t *)0xA450000C)
#define AI_BUSY (1u << 30)

static const char *const *sNames;
static int sSections;
static volatile uint32_t sRetraces;
static volatile uint32_t sRspAwake, sRspSamples;
static timer_link_t *sTimer;

static bool sInFrame;
static uint64_t sFrameStart, sMarkAt;
static int sCurSection;
static uint32_t sLastBusy, sLastRetrace;
static bool sHaveLast;

/* the window being accumulated */
static uint32_t sN;
static uint64_t sCpuSum, sSecSum[FT_SECTIONS], sRdpSum;
static uint32_t sCpuMax, sRdpMax, sLate, sRetraceSum;
static uint32_t sAwakeAt, sSamplesAt;

static ft_report_t sReady;
static bool sHaveReady;

/* The sound output: idle after it had started is a gap in the sound. */
static volatile uint32_t sAiGaps, sAiIdle;
static volatile bool sAiStarted, sAiDry;
static uint32_t sAiGapsAt, sAiIdleAt, sAiMin = 0xFFFFFFFFu, sAiMost;

static bool (*sAiIdleNow)(void);

void ft_audio_idle(bool (*idle)(void)) {
    sAiIdleNow = idle;
}

static void ai_look(void) {
    if (sAiIdleNow ? !sAiIdleNow() : (AI_STATUS_REG & AI_BUSY) != 0) {
        sAiStarted = true;
        sAiDry = false;
    } else if (sAiStarted) {
        sAiIdle++;
        if (!sAiDry) {
            sAiGaps++;
            sAiDry = true;
        }
    }
}

/* Pad to picture: the frames given to display_show and not yet put up (their pad reads, 0 for one not counted), in
 * the order libdragon puts them up: one a retrace, in its VI handler, which runs in the same interrupt as on_vi. */
static volatile uint32_t sLagQ[4], sLagHead, sLagTail;
static uint32_t sLagNext;
static volatile uint64_t sLagSum;
static volatile uint32_t sLagN, sLagMax;
static volatile bool sUpNow;        /* this retrace puts up a frame of the queue */
/* Pictures held for a retrace more, for want of the next: counted at the retrace after, when an interrupt's show
 * (ft_shown_in_vi) has had its turn. sUpLit: the picture on screen is not black (ft_pad_lit). */
static volatile uint32_t sHeld, sHeldLit;
static volatile bool sUpAny, sUpLit;

static void lag_up(uint32_t t) {
    sUpAny = true;
    sUpLit = (t & 1) != 0;
    if (!t)
        return;
    uint32_t lag = TICKS_READ() - t;
    sLagSum += lag;
    sLagN++;
    if (lag > sLagMax)
        sLagMax = lag;
}

static void on_vi(void) {
    sRetraces++;
    ai_look();
    if (sUpAny && !sUpNow) {
        sHeld++;
        if (sUpLit)
            sHeldLit++;
    }
    sUpNow = sLagHead != sLagTail;
    if (sUpNow)
        lag_up(sLagQ[sLagHead++ & 3]);
}

uint32_t ft_pad_read(void) {
    uint32_t t = TICKS_READ() & ~1u;
    return t ? t : 2;
}

uint32_t ft_pad_lit(uint32_t pad_read, bool lit) {
    return pad_read | (lit ? 1 : 0);
}

uint32_t ft_held(uint32_t *lit) {
    disable_interrupts();
    uint32_t n = sHeld;
    *lit = sHeldLit;
    enable_interrupts();
    return n;
}

void ft_showing(uint32_t pad_read) {
    sLagNext = pad_read;
}

void ft_shown_pad(uint32_t pad_read) {
    disable_interrupts();
    if (sLagTail - sLagHead == 4)       /* out of step (cannot happen with 3 framebuffers): the oldest dropped */
        sLagHead++;
    sLagQ[sLagTail++ & 3] = pad_read;
    enable_interrupts();
}

bool ft_shown_in_vi(uint32_t pad_read) {
    if (sUpNow) {
        ft_shown_pad(pad_read);     /* the one before goes up now, this one at the next retrace */
        return false;
    }
    sUpNow = true;
    lag_up(pad_read);
    return true;
}

void ft_shown(void) {
    disable_interrupts();
    ft_shown_pad(sLagNext);
    sLagNext = 0;
    enable_interrupts();
}

uint32_t ft_shows_waiting(void) {
    return sLagTail - sLagHead;
}

uint32_t ft_retraces(void) {
    return sRetraces;
}

void ft_audio_push(int queued, int most) {
    disable_interrupts();
    ai_look();
    enable_interrupts();
    uint32_t q = (uint32_t)queued;
    sAiMost = (uint32_t)most;
    if (q < sAiMin)
        sAiMin = q;
}

uint32_t ft_retrace_left_us(void) {
    uint32_t line = *(volatile uint32_t *)0xA4400010 & 0x3FF;       /* VI_V_CURRENT, half lines of 525; the interrupt's at 2 */
    return line < 525 ? (525 - line) * 16710 / 525 : 0;
}

uint32_t ft_ai_gaps(void) {
    return sAiGaps;
}

static void on_sample(int ovfl) {
    (void)ovfl;
    sRspSamples++;
    if (!(SP_STATUS_REG & 1)) {          /* not halted */
        sRspAwake++;
    }
}

void ft_rsp_sampling(bool on) {
    if (on && sTimer == NULL) {
        sTimer = new_timer(TICKS_FROM_US(250), TF_CONTINUOUS, on_sample);
    } else if (!on && sTimer != NULL) {
        delete_timer(sTimer);
        sTimer = NULL;
    }
}

void ft_init(const char *const *section_names, int sections) {
    sNames = section_names;
    sSections = sections > FT_SECTIONS ? FT_SECTIONS : sections;
    register_VI_handler(on_vi);
    timer_init();
    ft_rsp_sampling(true);
}

static void close_window(void) {
    ft_report_t *r = &sReady;
    memset(r, 0, sizeof(*r));
    r->frames = sN;
    r->cpu_avg_us = cpu_us(sCpuSum / sN);
    r->cpu_max_us = sCpuMax;
    for (int i = 0; i < FT_SECTIONS; i++) {
        r->sec_avg_us[i] = cpu_us(sSecSum[i] / sN);
    }
    r->rdp_avg_us = rdp_us(sRdpSum / sN);
    r->rdp_max_us = sRdpMax;
    uint32_t awake = sRspAwake - sAwakeAt, samples = sRspSamples - sSamplesAt;
    r->rsp_samples = samples;
    r->rsp_permille = samples ? awake * 1000u / samples : 0;
    r->late = sLate;
    r->retraces = sRetraceSum;
    disable_interrupts();
    uint64_t lag_sum = sLagSum;
    uint32_t lag_n = sLagN, lag_max = sLagMax;
    sLagSum = 0;
    sLagN = sLagMax = 0;
    enable_interrupts();
    r->lag_avg_us = lag_n ? (uint32_t)(lag_sum * 1000000 / lag_n / TICKS_PER_SECOND) : 0;
    r->lag_max_us = (uint32_t)((uint64_t)lag_max * 1000000 / TICKS_PER_SECOND);
    r->ai_gaps = sAiGaps - sAiGapsAt;
    r->ai_idle = sAiIdle - sAiIdleAt;
    r->ai_min = sAiMin == 0xFFFFFFFFu ? 0 : sAiMin;
    r->ai_bufs = sAiMost;
    sAiGapsAt = sAiGaps;
    sAiIdleAt = sAiIdle;
    sAiMin = 0xFFFFFFFFu;
    sHaveReady = true;
    sN = 0;
    sCpuSum = sRdpSum = 0;
    memset(sSecSum, 0, sizeof(sSecSum));
    sCpuMax = sRdpMax = sLate = sRetraceSum = 0;
    sAwakeAt = sRspAwake;
    sSamplesAt = sRspSamples;
}

void ft_frame_begin(void) {
    uint64_t now = get_ticks();
    uint32_t busy = *DP_BUSY & 0xFFFFFF;
    uint32_t retrace = sRetraces;
    if (sHaveLast) {
        /* the frame that just ended: RDP busy and retraces since the previous frame_begin */
        uint32_t rdp = (busy - sLastBusy) & 0xFFFFFF;
        uint32_t frames = retrace - sLastRetrace;
        sRdpSum += rdp;
        if (rdp_us(rdp) > sRdpMax) {
            sRdpMax = rdp_us(rdp);
        }
        sRetraceSum += frames;
        if (frames > 1) {
            sLate++;
        }
        if (++sN == FT_WINDOW) {
            close_window();
        }
    } else {
        sAwakeAt = sRspAwake;
        sSamplesAt = sRspSamples;
    }
    sLastBusy = busy;
    sLastRetrace = retrace;
    sHaveLast = true;
    sFrameStart = sMarkAt = now;
    sCurSection = -1;
    sInFrame = true;
}

void ft_mark(int section) {
    uint64_t now = get_ticks();
    if (sCurSection >= 0 && sCurSection < FT_SECTIONS) {
        sSecSum[sCurSection] += now - sMarkAt;
    }
    sCurSection = section;
    sMarkAt = now;
}

void ft_frame_end(void) {
    if (!sInFrame) {
        return;
    }
    ft_mark(-1);
    uint64_t cpu = get_ticks() - sFrameStart;
    sCpuSum += cpu;
    if (cpu_us(cpu) > sCpuMax) {
        sCpuMax = cpu_us(cpu);
    }
    sInFrame = false;
}

bool ft_report_ready(ft_report_t *out) {
    if (!sHaveReady) {
        return false;
    }
    *out = sReady;
    sHaveReady = false;
    return true;
}

void ft_report_link(const ft_report_t *r) {
    char sec[160];
    int n = 0;
    sec[0] = 0;
    for (int i = 0; i < sSections && n < (int)sizeof(sec) - 32; i++) {
        n += snprintf(sec + n, sizeof(sec) - n, " %s=%lu", sNames ? sNames[i] : "s", (unsigned long)r->sec_avg_us[i]);
    }
    link_printf("T frames=%lu cpu=%lu/%lu%s rdp=%lu/%lu rsp=%lu.%lu%% (%lu samples) late=%lu retraces=%lu (us avg/max) "
                "ai gaps=%lu idle=%lu queued=%lu/%lu lag=%lu/%lu",
                (unsigned long)r->frames, (unsigned long)r->cpu_avg_us, (unsigned long)r->cpu_max_us, sec,
                (unsigned long)r->rdp_avg_us, (unsigned long)r->rdp_max_us, (unsigned long)(r->rsp_permille / 10),
                (unsigned long)(r->rsp_permille % 10), (unsigned long)r->rsp_samples, (unsigned long)r->late,
                (unsigned long)r->retraces, (unsigned long)r->ai_gaps, (unsigned long)r->ai_idle,
                (unsigned long)r->ai_min, (unsigned long)r->ai_bufs, (unsigned long)r->lag_avg_us,
                (unsigned long)r->lag_max_us);
}
