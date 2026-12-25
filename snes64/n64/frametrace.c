/* Frame trace: see frametrace.h. */
#include <libdragon.h>
#include <stdlib.h>
#include <rspq_constants.h>
#include "frametrace.h"
#include <stdio.h>

extern volatile int __rspq_syncpoints_done[4];     /* rspq.c: syncpoints passed */
#define SP_STATUS_REG (*(volatile uint32_t *)0xA4040010)
#define DP_BUSY_REG (*(volatile uint32_t *)0xA4100014)

static uint32_t sFirst, sFrames, sLast;             /* the window: frames sFirst .. sLast */
static uint32_t (*sRec)[FTR_N];
static uint32_t *sVi, sViN, sViMax;
static volatile bool sOn, sFull, sDumped;
static uint32_t sTop;                               /* the last loop top, not yet given to a frame */
static uint32_t sNextFrame;                         /* the next frame drawn (s64_backend_draw's FTR_DRAW) */

/* Syncpoints waited for: up to 8 at once. */
static struct { int id; uint32_t frame; uint8_t stage; bool used; } sWant[8];

/* Frames shown and not yet put up, in libdragon's order (0: not a traced frame). */
static volatile uint32_t sShowQ[4], sShowHead, sShowTail;
static uint32_t sFinishedFrame;

static uint32_t *slot(uint32_t frame) {
    if (!sRec || frame < sFirst || frame > sLast)
        return NULL;
    return sRec[frame - sFirst];
}

static void stamp(uint32_t frame, ftr_stage_t stage, uint32_t t) {
    uint32_t *r = slot(frame);
    if (r && !r[stage])
        r[stage] = t ? t : 1;
}

static void on_sp(void) {
    if (!(SP_STATUS_REG & SP_STATUS_SIG_SYNCPOINT))
        return;
    int id = __rspq_syncpoints_done[0] + 1;         /* the one being passed: rspq's handler counts it next */
    uint32_t t = TICKS_READ();
    for (int i = 0; i < 8; i++) {
        if (sWant[i].used && sWant[i].id == id) {
            stamp(sWant[i].frame, (ftr_stage_t)sWant[i].stage, t);
            sWant[i].used = false;
        }
    }
}

static void on_vi(void) {
    uint32_t t = TICKS_READ();
    if (sOn && sViN < sViMax)
        sVi[sViN++] = t;
    if (sShowHead != sShowTail) {
        uint32_t f = sShowQ[sShowHead++ & 3];
        if (f)
            stamp(f, FTR_UP, t);
    }
}

static void (*sOut)(const char *line);

void ftr_init(uint32_t first_frame, uint32_t frames, void (*out)(const char *line)) {
    sOut = out;
    sFirst = first_frame ? first_frame : 1;
    sFrames = frames;
    sLast = sFirst + frames - 1;
    sRec = calloc(frames, sizeof(*sRec));
    sViMax = frames + frames / 2 + 64;
    sVi = calloc(sViMax, sizeof(uint32_t));
    assertf(sRec && sVi, "frametrace: no room for %lu frames", (unsigned long)frames);
    sNextFrame = 1;
    register_SP_handler(on_sp);                     /* after rspq's: runs first (interrupt.c adds to the front) */
    register_VI_handler(on_vi);
    char line[96];
    snprintf(line, sizeof(line), "@R trace of frames %lu..%lu (%lu KB)", (unsigned long)sFirst, (unsigned long)sLast,
             (unsigned long)((frames * sizeof(*sRec) + sViMax * 4) / 1024));
    sOut(line);
}

bool ftr_on(void) {
    return sOn;
}

void ftr_top(void) {
    if (sRec && !sFull && sNextFrame >= sFirst)
        sOn = true;
    sTop = TICKS_READ();
}

void ftr_mark(uint32_t frame, ftr_stage_t stage) {
    if (!sRec)
        return;
    if (stage == FTR_DRAW) {
        sNextFrame = frame + 1;
        stamp(frame, FTR_TOP, sTop);
    }
    stamp(frame, stage, TICKS_READ());
    if (stage == FTR_QUEUED && frame >= sLast)
        sFull = true;                               /* the window's frames are all queued: dumped once finished */
}

void ftr_cpu(ftr_stage_t stage) {
    if (sRec)
        stamp(sNextFrame, stage, TICKS_READ());
}

void ftr_expect(uint32_t frame, ftr_stage_t stage, int syncpoint) {
    if (!slot(frame))
        return;
    disable_interrupts();
    for (int i = 0; i < 8; i++) {
        if (!sWant[i].used) {
            sWant[i].id = syncpoint;
            sWant[i].frame = frame;
            sWant[i].stage = (uint8_t)stage;
            sWant[i].used = true;
            break;
        }
    }
    enable_interrupts();
}

void ftr_drawn(uint32_t frame) {
    uint32_t t = TICKS_READ();
    stamp(frame, FTR_DRAWN, t);
    uint32_t *r = slot(frame);
    if (r)
        r[FTR_DPBUSY] = DP_BUSY_REG & 0xFFFFFF;
}

void ftr_finished(uint32_t frame) {
    stamp(frame, FTR_FINISHED, TICKS_READ());
    sFinishedFrame = frame;
}

void ftr_shown(void) {
    uint32_t f = sFinishedFrame;
    sFinishedFrame = 0;
    ftr_shown_frame(f, false);
}

void ftr_shown_frame(uint32_t f, bool up_now) {
    if (!sRec)
        return;
    stamp(f, FTR_SHOWN, TICKS_READ());
    if (up_now) {
        stamp(f, FTR_UP, TICKS_READ());
        return;
    }
    if (sShowTail - sShowHead == 4)
        sShowHead++;
    sShowQ[sShowTail++ & 3] = slot(f) ? f : 0;
}

static uint32_t us(uint32_t t, uint32_t t0) {
    return (uint32_t)((uint64_t)(t - t0) * 1000000 / TICKS_PER_SECOND);
}

void ftr_poll(void) {
    if (!sFull || sDumped)
        return;
    uint32_t *last = slot(sLast);
    if (!last[FTR_UP])
        return;                                     /* the window's last frame not up yet */
    sOn = false;
    sDumped = true;
    uint32_t t0 = sRec[0][FTR_TOP];
    char line[200];
    snprintf(line, sizeof(line), "@R frames %lu..%lu, stages in us from each frame's top: top logic ppu built waited decoded fb "
             "draw queued tailq layers passes drawn finwait finished shown up | dpbusy", (unsigned long)sFirst, (unsigned long)sLast);
    sOut(line);
    for (uint32_t i = 0; i < sFrames; i++) {
        uint32_t *r = sRec[i];
        int n = snprintf(line, sizeof(line), "@R %lu %lu", (unsigned long)(sFirst + i),
                         (unsigned long)(r[FTR_TOP] ? us(r[FTR_TOP], t0) : 0));
        for (int s = FTR_LOGIC; s <= FTR_UP; s++)
            n += snprintf(line + n, sizeof(line) - n, r[s] && r[FTR_TOP] ? " %lu" : " -",
                          (unsigned long)(r[s] && r[FTR_TOP] ? us(r[s], r[FTR_TOP]) : 0));
        snprintf(line + n, sizeof(line) - n, " | %lu", (unsigned long)r[FTR_DPBUSY]);
        sOut(line);
    }
    for (uint32_t i = 0; i < sViN; i += 16) {
        int n = snprintf(line, sizeof(line), "@V");
        for (uint32_t j = i; j < sViN && j < i + 16; j++)
            n += snprintf(line + n, sizeof(line) - n, " %lu", (unsigned long)us(sVi[j], t0));
        sOut(line);
    }
    sOut("@R end");
}
