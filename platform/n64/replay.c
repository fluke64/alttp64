/*
 * The replay test: play one of zelda3's reference replays on the console and check every frame's four hashes (state,
 * picture at 8 and at 5 bits a channel, sound) and the brightness against the golden ones from untouched upstream on
 * the PC (local/golden/upstream-<path>-rNN.txt, packed by tools/pack_golden.py into the payload's golden.bin). The
 * check runs on the console, so a lost link line loses nothing; the link carries progress, the first mismatches in
 * detail, and the summary.
 *
 * Sampling (payload.cfg check=N): every frame runs the game, the HDMA and the line-128 interrupt in
 * ZeldaDrawPpuFrame, and the sound, and its sound hash and brightness are checked. Every N-th frame (and the last)
 * the renderer also draws its pixels and the state and both picture hashes are checked; on the other frames
 * ppu_runLine is skipped (glue.c wraps it). That is safe because ppu_runLine changes nothing the game can read
 * (ppu_read answers only the multiply registers) and only caches the renderer rebuilds when they are stale; and
 * it checks itself, since any harm would show as a mismatch on a checked frame. check=1 checks everything.
 *
 * Link lines:
 *   @B ...        progress every 600 frames, mismatches (first 8, with the five state sub-hashes), summary;
 *                 the last is "@B RESULT replay N path: IDENTICAL to golden" or "...: MISMATCH"
 *   @H f s a b c x  the hashes of every checked frame as the PC harness prints them (payload.cfg hashlines=1)
 *   @T ...        frame times every 60 frames (frametime.h): logic, audio, ppu, hash, show
 *   @B TIMES ...  at the end, per-frame CPU times over the whole replay, average and worst (with its frame):
 *                 logic (ZeldaRunFrame) and sound (ZeldaRenderAudio) on every frame; the reference renderer
 *                 (ZeldaDrawPpuFrame) on the checked frames, which draw their pixels, and separately on the others,
 *                 which run only its HDMA and line-128 interrupt
 * Link letters: x (status again).
 *
 * The sound is made before the picture, as in game.c (the picture never touches it): with dsp=rsp its echo and
 * output run on the RSP while the CPU draws, and zn_dsp_collect() takes the samples before they are hashed.
 *
 * renderer=s64: the checked frames are drawn by the shared renderer instead (snes64/render's builder on the CPU,
 * snes64/n64/backend.c on the RDP and RSP) straight into the screen, and the framebuffer's 5-bit picture is hashed
 * against golden's frame15. frame24 is not checked: the framebuffer holds 5 bits a channel.
 *
 * As the game runs them: a frame's drawing runs on, on the RDP and RSP, while the CPU makes the next frame's
 * logic, sound, PPU capture and build; only then does the CPU wait for its layers (s64_backend_wait_layers), queue
 * the next frame's drawing, and then finish it (s64_backend_finish: its colour math and doubling ran meanwhile),
 * hash its picture against golden and show it. The state is hashed after that. "s64-frame" is the game's share of
 * a drawn frame: logic, sound, capture, the waits, the build and the draw's CPU side (with --check 1, every frame).
 * The test's hashing (picture and state) overlaps the next frame's drawing, and can hide part of the next wait for the
 * layers where they take longer than the CPU's work: with --check 1 the waits may read low. The game's own pace is the
 * drawall runs' @T lines (cpu, late). With drawall and pace=1, each frame starts at a video retrace with none waiting
 * to go up, as in game.c; early=1 shows a frame from the interrupt that says it is drawn (early.h).
 *
 * drawall=1 draws every frame, as the game does, and checks every `check`th: the @T lines' "late" then counts the
 * frames over one retrace (16.7 ms), but for the checked ones (their hashing). vmode=1 ("4:3 SNES") draws through
 * the RDP's doubling into a 512-wide framebuffer: its even columns are hashed, and each odd column must equal the
 * one before it; vmode=2 draws 256 wide, unfiltered. vmode=3, the wide view: golden has no such picture and no such state (the
 * engine's switches for it are on), so only the sound and the brightness are checked here; with hashlines the pictures' hashes
 * go out as "H15" lines, to compare with the PC harness's (WIDE_VIEW and WIDE_HASH, snapshot_check.c).
 *
 * timing=1 (with drawall and pace): a checked frame's state and picture are copied and hashed in the paced loop's
 * idle time instead of at once (about 70 ms, 4-5 retraces lost a second), so the @T lines' late counts are the
 * game's; every check is still made, a little later ("hash jobs finished at once" counts those that could not wait).
 */
#include <libdragon.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include "src/zelda_rtl.h"
#include "src/audio.h"
#include "snes/ppu.h"
#include "replay_hash.h"

#include "backend.h"
#include "cells.h"
#include "rdplist.h"
#include "frametime.h"
#include "early.h"
#include "frametrace.h"
#include "link.h"
#include "ppu_capture.h"
#include "vramwatch.h"
#include "xprof.h"
#include "zelda_n64.h"
#include "dsp_glue.h"
#include "dsppost.h"
#include "../snes64/render/builder.h"

static const char *const kSections[] = { "logic", "audio", "ppu", "hash", "show" };

static bool sWideTest;              /* vmode=3 */
static uint16_t *sPix15;            /* kReplayW x kReplayH (vmode=3: 320 x 240), allocated by the test (115 KB the game does not need) */

/* golden.bin: "S64GOLD1", u32 frames, u32 record bytes (40), then per frame u64 state, frame24, frame15, audio,
 * the brightness character, 7 zero bytes; all big-endian. */
enum { kGoldRec = 40, kGoldChunk = 1024 };
typedef struct { uint64_t state, h24, h15, audio; char bri; } gold_t;
static FILE *sGold;
static uint8_t sGoldBuf[kGoldRec * kGoldChunk] __attribute__((aligned(16)));
static int sGoldN, sGoldI;

static uint64_t be64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | p[i];
    return v;
}

static bool gold_next(gold_t *g) {
    if (sGoldI == sGoldN) {
        sGoldN = fread(sGoldBuf, kGoldRec, kGoldChunk, sGold);
        sGoldI = 0;
        if (sGoldN <= 0) return false;
    }
    const uint8_t *r = sGoldBuf + kGoldRec * sGoldI++;
    g->state = be64(r);
    g->h24 = be64(r + 8);
    g->h15 = be64(r + 16);
    g->audio = be64(r + 24);
    g->bri = (char)r[32];
    return true;
}

/* newlib's printf may lack %llx: 64-bit values are printed as two halves. */
static const char *hex64(char *buf, uint64_t v) {
    snprintf(buf, 17, "%08lx%08lx", (unsigned long)(v >> 32), (unsigned long)(uint32_t)v);
    return buf;
}

static const char *const kColNames[5] = { "state", "frame24", "frame15", "audio", "bri" };

typedef struct {
    uint64_t sum;
    uint32_t max, n;
    int max_at;
} stat_t;

static void stat_add_us(stat_t *st, uint32_t us, int f) {
    st->sum += us;
    st->n++;
    if (us > st->max) {
        st->max = us;
        st->max_at = f;
    }
}

static void stat_add(stat_t *st, uint64_t ticks, int f) {
    uint32_t us = TICKS_TO_US(ticks);
    st->sum += us;
    st->n++;
    if (us > st->max) {
        st->max = us;
        st->max_at = f;
    }
}

static void stat_print(const char *name, const stat_t *st, char *out, size_t n) {
    snprintf(out, n, "%s %lu/%lu@%d", name, st->n ? (unsigned long)(st->sum / st->n) : 0ul, (unsigned long)st->max,
             st->max_at);
}

typedef struct {
    int frames, done, checked, not_replay;
    uint32_t bad[5];
    int first_bad[5];
    int reported;
    uint64_t t_start;
    stat_t logic, ppu_full, ppu_hdma, audio, s64_build, s64_draw, s64_sync, s64_spr, s64_bands, s64_cells, s64_m7, s64_m7p;
    stat_t s64_spr_decode, s64_spr_lines, s64_pages;
    stat_t s64_wait;            /* the wait for the previous frame's drawing, and its brightness steps */
    stat_t s64_vsync;           /* display_get's wait for a free framebuffer (the display's pace, not work) */
    stat_t s64_frame;           /* the game's share of a drawn frame (see the top) */
    uint32_t s64_trouble;       /* frames whose draw list overflowed or had fallback rows */
    bool vram_check;            /* payload.cfg vramcheck: the builder compares every page and counts missed changes */
    uint64_t vram_missed;       /* words changed in pages the write watch called unchanged (must stay 0) */
} run_t;

/* A frame the shared renderer is still drawing: checked once it is done. */
typedef struct {
    bool on;
    int f;                      /* its frame */
    bool checked;               /* a checked frame: its picture hashed against golden once drawn */
    gold_t g;                   /* golden's line for it */
    zn_fb_t fb;                 /* the framebuffer it draws into, and its picture there (256 or 512 wide) */
    bool hashlines;             /* payload.cfg hashlines: its picture's hash as an "H15" line */
    zn_early_t early;           /* early=1 may show it from an interrupt (early.h); its pad_read the frame's start */
} pending_t;

static void note_bad(run_t *r, int f, uint32_t m);

/* soundafter=1: frame f's samples (in g_zn_audio, collected) against its golden hash, a frame later than made. */
/* sndlog=F: the sound's timers (glue.c, dsp_glue.c, the plan's) around one ZeldaRenderAudio, in ticks. */
typedef struct {
    uint64_t spc, dsp, out, wait, all, check, p1, p2, end, vb, pb, ve, pe, writes;
} snd_snap_t;

static void snd_snap(snd_snap_t *s) {
    const s64dsp_t *d = zn_s64dsp();
    *s = (snd_snap_t){ g_zn_ticks_spc, g_zn_ticks_dsp, g_zn_ticks_out, g_zn_ticks_rspwait, d->ptick.all, d->ptick.check,
                       d->ptick.pass1, d->stats.ticks_voices, d->ptick.end, g_zn_ticks_job[ZN_JOB_VBEGIN],
                       g_zn_ticks_job[ZN_JOB_PBEGIN], g_zn_ticks_job[ZN_JOB_VEND], g_zn_ticks_job[ZN_JOB_PEND],
                       d->ptick.writes };
}

/* sndlog=F in ares (emux): ZeldaRenderAudio's data cache misses and writebacks, instruction cache misses, and
 * instructions, from the emulator's profiler (slot 1). 0 on the console. */
bool g_xp_on;                       /* xprof.h: the sound's parts counted too (slots 2-4) */
#define sXp g_xp_on
static uint64_t sXpm[XP_SLOTS][3];  /* per slot: data cache misses, writebacks, instruction cache misses */

static void xp_begin(void) {
    if (!sXp)
        return;
    for (int i = XP_SOUND; i <= XP_RSPSET; i++)
        xp_op_clear(i);
    xp_start(XP_SOUND);
}

/* spikes=N in ares: the build's counts, as the sound's (slots 5 and 6, cleared at the build's start). */
static void xp_build_counts(char *out, size_t n) {
    uint64_t c[2][3];
    for (int i = 0; i < 2; i++) {
        c[i][0] = xp_read(XP_BUILD + i, EMUX_PROF_DCACHE_MISSES);
        c[i][1] = xp_read(XP_BUILD + i, EMUX_PROF_DCACHE_WBS);
        c[i][2] = xp_read(XP_BUILD + i, EMUX_PROF_ICACHE_MISSES);
    }
    snprintf(out, n, " | xb %lu %lu %lu xf %lu %lu %lu", (unsigned long)c[0][0], (unsigned long)c[0][1],
             (unsigned long)c[0][2], (unsigned long)c[1][0], (unsigned long)c[1][1], (unsigned long)c[1][2]);
}

static void xp_end(void) {
    if (!sXp)
        return;
    xp_stop(XP_SOUND);
    for (int i = XP_SOUND; i < XP_SLOTS; i++) {
        sXpm[i][0] = xp_read(i, EMUX_PROF_DCACHE_MISSES);
        sXpm[i][1] = xp_read(i, EMUX_PROF_DCACHE_WBS);
        sXpm[i][2] = xp_read(i, EMUX_PROF_ICACHE_MISSES);
    }
}

static void snd_since(snd_snap_t *s) {     /* s: a snapshot before; becomes what passed since */
    snd_snap_t n;
    snd_snap(&n);
    uint64_t *a = (uint64_t *)s, *b = (uint64_t *)&n;
    for (unsigned i = 0; i < sizeof(n) / sizeof(uint64_t); i++)
        a[i] = b[i] - a[i];
}

static void check_audio(run_t *r, int f, uint64_t gold) {
    uint64_t ha = HashU16((const uint16_t *)g_zn_audio, kReplaySamples * 2);
    if (ha == gold)
        return;
    note_bad(r, f, 8);
    if (r->reported < 8) {
        char a[17], b[17];
        r->reported++;
        zn_log("MISMATCH frame %d: audio (checked a frame later: soundafter) console %s golden %s", f, hex64(a, ha),
               hex64(b, gold));
    }
}

static void note_bad(run_t *r, int f, uint32_t m) {
    for (int i = 0; i < 5; i++) {
        if (m >> i & 1) {
            r->bad[i]++;
            if (r->first_bad[i] < 0) r->first_bad[i] = f;
        }
    }
}

/*
 * timing=1: the full check's hashing (the state's 200 KB and the picture's 112 KB, about 70 ms of the CPU's 64-bit
 * multiplies) holds the paced loop for 4-5 retraces, so its late counts are partly the test's own. With timing=1 a
 * checked frame's state is copied aside (the picture is in sPix15 already) and both are hashed a slice at a time while
 * the paced loop waits for its retrace (def_idle), the same hashes in the same order (replay_hash.h: every size here is
 * whole rounds, no tail); the results are checked as they complete. A job still open when the next checked frame needs
 * its buffer, or at the end, is finished at once.
 */
typedef struct {
    const void *p;
    uint32_t n, i;              /* elements (bytes or 16-bit words), done so far */
    uint64_t h;
    bool u16;
} hstep_t;

static void hstep_init(hstep_t *s, const void *p, uint32_t n, bool u16) {
    s->p = p;
    s->n = n;
    s->i = 0;
    s->h = 0x27D4EB2F165667C5ULL;
    s->u16 = u16;
}

/* Up to `budget` more elements; true when all are done. */
static bool hstep_run(hstep_t *s, uint32_t budget) {
    uint32_t end = s->n - s->i < budget ? s->n : s->i + budget;
    uint64_t h = s->h;
    if (s->u16) {
        const uint16_t *q = s->p;
        for (uint32_t i = s->i; i < end; i += 4)
            h = Round(h, (uint64_t)q[i] | (uint64_t)q[i + 1] << 16 | (uint64_t)q[i + 2] << 32 | (uint64_t)q[i + 3] << 48);
    } else {
        const uint8_t *q = s->p;
        for (uint32_t i = s->i; i < end; i += 8) {
            uint64_t v = 0;
            for (int k = 7; k >= 0; k--)
                v = v << 8 | q[i + k];
            h = Round(h, v);
        }
    }
    s->h = h;
    s->i = end;
    return end == s->n;
}

/* The hash HashBytes or HashU16 gives (no tail: Round with 0, then Final with the byte count). */
static uint64_t hstep_final(const hstep_t *s) {
    return Final(Round(s->h, 0), s->u16 ? (uint64_t)s->n * 2 : s->n);
}

enum { DEF_WRAM, DEF_SRAM, DEF_VRAM, DEF_OAM, DEF_CGRAM, DEF_STATE_PARTS };
enum { kSnapWram = 0x20000, kSnapSram = 0x2000, kSnapVram = 0x8000 * 2, kSnapOam = 0x110 * 2, kSnapCgram = 0x100 * 2 };

static bool sTiming;            /* cfg->timing, where it applies (zn_replay_run) */

static struct {
    uint8_t *snap;              /* the state copy: WRAM, SRAM, VRAM, OAM, CGRAM in turn */
    bool state_on, pic_on;
    int state_f, pic_f;
    uint64_t state_gold, pic_gold;
    int part;
    hstep_t st[DEF_STATE_PARTS], pic;
    uint64_t res[DEF_STATE_PARTS];
    uint32_t sync_finishes;     /* jobs finished at once, not in idle time */
} sDef;

/* Golden's state for frame f against the copy's hashes. */
static void def_state_done(run_t *r) {
    uint64_t h = 0x9E3779B185EBCA87ULL;
    for (int i = 0; i < DEF_STATE_PARTS; i++)
        h = Round(h, sDef.res[i]);
    uint64_t all = Final(h, 5);
    sDef.state_on = false;
    if (all == sDef.state_gold)
        return;
    note_bad(r, sDef.state_f, 1);
    if (r->reported < 8) {
        char a[17], b[17], c[17], d[17], e[17], g5[17], g6[17];
        r->reported++;
        zn_log("MISMATCH frame %d: state (timing: hashed later) console %s w%s s%s v%s o%s c%s golden %s",
               sDef.state_f, hex64(a, all), hex64(b, sDef.res[0]), hex64(c, sDef.res[1]), hex64(d, sDef.res[2]),
               hex64(e, sDef.res[3]), hex64(g5, sDef.res[4]), hex64(g6, sDef.state_gold));
    }
}

static void def_pic_done(run_t *r) {
    uint64_t h15 = hstep_final(&sDef.pic);
    sDef.pic_on = false;
    if (h15 == sDef.pic_gold)
        return;
    note_bad(r, sDef.pic_f, 4);
    if (r->reported < 8) {
        char a[17], b[17];
        r->reported++;
        zn_log("MISMATCH frame %d: frame15 (timing: hashed later) console %s golden %s", sDef.pic_f, hex64(a, h15),
               hex64(b, sDef.pic_gold));
    }
}

/* One slice of the open jobs (state first); true if any work was left. */
static bool def_step(run_t *r, uint32_t budget) {
    if (sDef.state_on) {
        if (hstep_run(&sDef.st[sDef.part], budget)) {
            sDef.res[sDef.part] = hstep_final(&sDef.st[sDef.part]);
            if (++sDef.part == DEF_STATE_PARTS)
                def_state_done(r);
        }
        return true;
    }
    if (sDef.pic_on) {
        if (hstep_run(&sDef.pic, budget))
            def_pic_done(r);
        return true;
    }
    return false;
}

static void def_finish_state(run_t *r) {
    if (sDef.state_on)
        sDef.sync_finishes++;
    while (sDef.state_on)
        def_step(r, 1u << 20);
}

static void def_finish_pic(run_t *r) {
    if (sDef.pic_on) {
        sDef.sync_finishes++;
        hstep_run(&sDef.pic, sDef.pic.n);
        def_pic_done(r);
    }
}

/* Frame f's state copied (the pad bytes as the NMI would leave them), to be hashed against gold later. False if there
 * is no room for the copy: the caller hashes at once. */
static bool def_take_state(run_t *r) {
    if (!sDef.snap) {
        sDef.snap = memalign(16, kSnapWram + kSnapSram + kSnapVram + kSnapOam + kSnapCgram);
        if (!sDef.snap)
            return false;
    }
    def_finish_state(r);
    Ppu *ppu = g_zenv.ppu;
    uint8_t *q = sDef.snap;
    ZeldaLatePadForCheck(true);
    memcpy(q, g_zenv.ram, kSnapWram);
    ZeldaLatePadForCheck(false);
    hstep_init(&sDef.st[DEF_WRAM], q, kSnapWram, false), q += kSnapWram;
    memcpy(q, g_zenv.sram, kSnapSram);
    hstep_init(&sDef.st[DEF_SRAM], q, kSnapSram, false), q += kSnapSram;
    memcpy(q, ppu->vram, kSnapVram);
    hstep_init(&sDef.st[DEF_VRAM], q, kSnapVram / 2, true), q += kSnapVram;
    memcpy(q, ppu->oam, kSnapOam);
    hstep_init(&sDef.st[DEF_OAM], q, kSnapOam / 2, true), q += kSnapOam;
    memcpy(q, ppu->cgram, kSnapCgram);
    hstep_init(&sDef.st[DEF_CGRAM], q, kSnapCgram / 2, true);
    sDef.part = 0;
    return true;
}

/* Wait for the pending frame and show it; a checked frame's picture is hashed against golden's frame15 first.
 * Doubled ("4:3 SNES"): the even columns are the picture, and every odd column must equal the one before it.
 * Returns the ticks waited. */
static uint64_t finish_pending(run_t *r, pending_t *p) {
    uint64_t t0 = get_ticks();
    s64_backend_finish(&p->fb.shown);
    uint64_t waited = get_ticks() - t0;
    if (p->checked) {
        const surface_t *sh = &p->fb.shown;
        int step = p->fb.twice ? 2 : 1;
        uint32_t unlike = 0;            /* doubled pixels unlike their left neighbour */
        const uint8_t *fb = sh->buffer;
        if (sTiming) {
            def_finish_pic(r);          /* sPix15 is about to be written again */
            /* The framebuffer is uncached (libdragon's surface_alloc): read pixel by pixel through KSEG1, the
             * conversion takes most of the check's 70 ms. Read through its cached address instead, a 16-byte line at a
             * time, after dropping any line of it the cache holds (the RDP wrote it since; Hit ops through the KSEG0
             * address). */
            fb = CachedAddr(sh->buffer);
            data_cache_hit_invalidate(CachedAddr(sh->buffer), (unsigned long)sh->stride * kReplayH);
        }
        int w = sWideTest ? sh->width : kReplayW, h = sWideTest ? sh->height : kReplayH;
        for (int y = 0; y < h; y++) {
            const uint16_t *row = (const uint16_t *)(fb + y * sh->stride);
            for (int x = 0; x < w; x++) {
                uint16_t q = row[x * step];
                if (step == 2 && row[x * 2 + 1] != q)
                    unlike++;
                sPix15[y * w + x] = (uint16_t)((q >> 11) | ((q >> 6) & 31) << 5 | ((q >> 1) & 31) << 10);
            }
        }
        if (sTiming) {
            hstep_init(&sDef.pic, sPix15, kReplayW * kReplayH, true);   /* hashed in idle time (def_idle) */
            sDef.pic_on = true;
            sDef.pic_f = p->f;
            sDef.pic_gold = p->g.h15;
            if (unlike) {
                note_bad(r, p->f, 4);
                if (r->reported < 8) {
                    r->reported++;
                    zn_log("MISMATCH frame %d: doubled pixels unlike their neighbour %lu", p->f, (unsigned long)unlike);
                }
            }
            zn_early_finish(&p->early);
            p->on = false;
            return waited;
        }
        uint64_t h15 = HashU16(sPix15, w * h);
        if (p->hashlines) {
            char a[17];
            if (sWideTest)
                zn_log("H15 %07d %s", p->f, hex64(a, h15));
            else
                link_printf("H15 %07d %s", p->f, hex64(a, h15));
        }
        if (!sWideTest && (h15 != p->g.h15 || unlike)) {
            note_bad(r, p->f, 4);
            if (r->reported < 8) {
                char a[17], b[17];
                r->reported++;
                zn_log("MISMATCH frame %d: frame15 (checked once drawn) console %s golden %s; doubled pixels unlike "
                       "their neighbour %lu", p->f, hex64(a, h15), hex64(b, p->g.h15), (unsigned long)unlike);
            }
        }
    }
    zn_early_finish(&p->early);
    p->on = false;
    return waited;
}

/* The builder's wait_drawn (a frame with mosaic lines): the pending frame's layers drawn from inside the build. Its
 * time is taken out of the build's and counts as the frame's wait. */
static struct {
    uint64_t waited;
} sHook;

static void wait_drawn(void *ctx) {
    (void)ctx;
    uint64_t t0 = get_ticks();
    s64_backend_wait_layers();
    sHook.waited += get_ticks() - t0;
}

static void status_lines(const zn_config_t *cfg, const run_t *r, char *out, size_t n) {
    uint32_t any = r->bad[0] + r->bad[1] + r->bad[2] + r->bad[3] + r->bad[4];
    snprintf(out, n, "r%d %.3s %d/%d %s", cfg->replay, cfg->path, r->done, r->frames, any ? "MISMATCH" : "ok");
}

static void report_status(const zn_config_t *cfg, const run_t *r) {
    uint64_t us = TICKS_TO_US(get_ticks() - r->t_start);
    unsigned long fps10 = us ? (unsigned long)((uint64_t)r->done * 10000000ull / us) : 0;
    zn_log("replay %d %s: frame %d of %d (%d fully checked), %lu.%lu frames/s; mismatches state %lu "
                "frame24 %lu frame15 %lu audio %lu bri %lu%s", cfg->replay, cfg->path, r->done, r->frames, r->checked,
                fps10 / 10, fps10 % 10,
                (unsigned long)r->bad[0], (unsigned long)r->bad[1], (unsigned long)r->bad[2],
                (unsigned long)r->bad[3], (unsigned long)r->bad[4],
                r->not_replay ? " [frames outside replay mode]" : "");
    if (r->s64_build.n)
        zn_log("  shared renderer so far: build %lu us avg, %lu worst (frame %d); draw %lu us avg, %lu worst (frame %d)",
               (unsigned long)(r->s64_build.sum / r->s64_build.n), (unsigned long)r->s64_build.max, r->s64_build.max_at,
               (unsigned long)(r->s64_draw.sum / r->s64_draw.n), (unsigned long)r->s64_draw.max, r->s64_draw.max_at);
    if (r->s64_build.n)
        zn_log("  build steps (us avg/max): vram sync %lu/%lu sprites %lu/%lu bands %lu/%lu (mode 7 lines %lu/%lu); "
               "cells decoded %lu/%lu; mode 7's plane decoded %lu/%lu us",
               (unsigned long)(r->s64_sync.sum / r->s64_sync.n), (unsigned long)r->s64_sync.max,
               (unsigned long)(r->s64_spr.sum / r->s64_spr.n), (unsigned long)r->s64_spr.max,
               (unsigned long)(r->s64_bands.sum / r->s64_bands.n), (unsigned long)r->s64_bands.max,
               (unsigned long)(r->s64_m7.sum / r->s64_m7.n), (unsigned long)r->s64_m7.max,
               (unsigned long)(r->s64_cells.sum / r->s64_cells.n), (unsigned long)r->s64_cells.max,
               (unsigned long)(r->s64_m7p.sum / r->s64_m7p.n), (unsigned long)r->s64_m7p.max);
    if (r->s64_build.n)
        zn_log("  video RAM pages compared (avg/max of 16): %lu/%lu; writes trapped %lu; check %s, changes missed %lu",
               (unsigned long)(r->s64_pages.sum / r->s64_pages.n), (unsigned long)r->s64_pages.max,
               (unsigned long)vw_traps(), r->vram_check ? "on" : "off", (unsigned long)r->vram_missed);
    if (r->s64_build.n)
        zn_log("  sprite steps (us avg/max): decode %lu/%lu lines %lu/%lu",
               (unsigned long)(r->s64_spr_decode.sum / r->s64_spr_decode.n), (unsigned long)r->s64_spr_decode.max,
               (unsigned long)(r->s64_spr_lines.sum / r->s64_spr_lines.n), (unsigned long)r->s64_spr_lines.max);
}

void zn_replay_run(const zn_config_t *cfg) {
    g_sram_to_cart = false;
    if (cfg->replay < 1 || cfg->replay > 13) {
        zn_fatal("payload.cfg: replay must be 1-13, not %d", cfg->replay);
    }
    sGold = fopen("rom:/golden.bin", "rb");
    uint8_t head[16];
    if (!sGold || fread(head, 1, 16, sGold) != 16 || memcmp(head, "S64GOLD1", 8) != 0 ||
        (uint32_t)be64(head + 8) != kGoldRec) {
        zn_fatal("the game data has no usable golden.bin");
    }
    run_t r = { 0 };
    r.frames = (int)(be64(head + 8) >> 32);
    if (cfg->frames > 0 && cfg->frames < r.frames) {
        r.frames = cfg->frames;
    }
    for (int i = 0; i < 5; i++) r.first_bad[i] = -1;

    SaveLoadSlot(kSaveLoad_Replay, 256 + cfg->replay - 1);
    uint32_t flags = zn_render_flags(cfg);
    int check = cfg->check > 0 ? cfg->check : 1;
    zn_say("replay %d, %s path, %d frames, every %d checked, renderer %s", cfg->replay, cfg->path, r.frames, check,
           cfg->renderer);
    zn_early_init(!strcmp(cfg->renderer, "s64") && cfg->early);  /* before ft_init: its VI handler runs after frametime's */
    g_zelda_late_pad = cfg->latepad != 0;           /* the recorded inputs read a frame later: still identical */
    ft_init(kSections, 5);
    sWideTest = cfg->vmode == ZN_VIDEO_WIDE;
    sPix15 = memalign(16, (sWideTest ? 320 * 240 : kReplayW * kReplayH) * sizeof(uint16_t));
    if (sPix15 == NULL)
        zn_fatal("no memory for the test's picture");
    bool s64 = !strcmp(cfg->renderer, "s64");
    sTiming = cfg->timing && s64 && !sWideTest && cfg->drawall && cfg->pace;     /* the idle time is the paced loop's wait */
    sXp = (cfg->sndlog > 0 || cfg->spikes > 0) && xp_detect();     /* ares: cache counts in @S and @K */
    if (sXp)
        zn_say("the emulator's profiler found: cache counts in the @S and @K lines");
    if (sTiming)
        zn_say("timing=1: the checked frames' state and picture hashed in the paced loop's idle time");
    s64_builder_t *builder = NULL;
    /* Two sets of screens, alternating by drawn frame, as in game.c (tail=overlap: backend.h). */
    surface_t sub_screen[2] = { 0 }, pic[2] = { 0 };
    uint32_t set = 0;
    if (cfg->vmode > 0 && !s64)
        zn_fatal("payload.cfg: vmode %d needs renderer=s64 (the replay test shows mode 0)", cfg->vmode);
    if (cfg->drawall && !s64)
        zn_fatal("payload.cfg: drawall needs renderer=s64");
    if (s64) {
        s64_backend_init();
        if (cfg->trace > 0)
            ftr_init((uint32_t)cfg->tracefrom, (uint32_t)cfg->trace, zn_raw);
        builder = s64_builder_new(8192);
        builder->mosaic_old_path = !strcmp(cfg->path, "old");
        builder->incremental = 1;                  /* planes kept between frames: only changed cells decoded */
        cells_init();
        s64_planes_put_by(&builder->planes, cells_put, cells_wait);
        builder->overlap = 1;                      /* built while the previous frame is drawn, as in the game */
        builder->wait_drawn = wait_drawn;
        s64_backend_set_tail((s64_tail_t)cfg->tail);
        s64_backend_set_pieces(cfg->pieces);
        builder->planes.check_same_pages = r.vram_check = cfg->vramcheck != 0;
        if (cfg->vmode >= 0)
            zn_video_mode(cfg->vmode);      /* the game's display modes: "4:3 SNES" doubles the picture */
        for (int i = 0; i < 2; i++) {
            sub_screen[i] = sWideTest ? surface_alloc(FMT_RGBA16, 320, 240) : surface_alloc(FMT_RGBA16, 256, 224);
            if (zn_video_current() == ZN_VIDEO_43)
                pic[i] = surface_alloc(FMT_RGBA16, 256, 224);
        }
        struct mallinfo mi = mallinfo();
        zn_say("shared renderer up, heap %lu KB", (unsigned long)(mi.uordblks / 1024));
    }

    char status[48];
    const char *lines[1] = { status };
    char a[17], b[17], c[17], d[17], e[17], g5[17];
    /* The frame being finished and the one just queued: their framebuffers stay put until they are shown (rdpq's
     * attach keeps a pointer to the picture's surface, backend.h). */
    pending_t slots[2] = { 0 };
    int cur = 0;
    pending_t *pend = &slots[1];
    uint32_t paced = 0;             /* drawall and pace=1: the retrace the last frame started at (game.c) */
    bool audio_late = false;        /* soundafter=1: frame audio_f's samples still to be collected and checked */
    int audio_f = -1;
    uint64_t audio_gold = 0;
    r.t_start = get_ticks();
    for (int f = 0; f < r.frames; f++) {
        bool full = (f % check == 0 && f >= cfg->drawfrom) || f == r.frames - 1;
        bool drawn = s64 && (full || cfg->drawall) && f >= cfg->drawfrom;   /* drawall: every frame, as in the game */
        g_zn_draw_pixels = full && !s64;
        g_zn_capture = drawn;
        if (cfg->pace && cfg->drawall && drawn) {
            while (ft_retraces() == paced ||
                   (pend->on ? zn_early_must_wait(pend->early.frame) : ft_shows_waiting() != 0)) {
                if (builder)
                    zn_decode_ahead(builder);
                if (sTiming)
                    def_step(&r, 256);      /* timing=1: a slice of the last check's hashing (tens of us) */
            }
            paced = ft_retraces();
        }
        ft_frame_begin();
        ft_mark(0);
        ftr_top();
        uint32_t t0 = ft_pad_read(), top_vi = ft_retraces();
        uint64_t k0 = get_ticks();
        zn_wide_replay(cfg->widefar != 0);
        if (!ZeldaRunFrame(0)) r.not_replay++;
        ftr_cpu(FTR_LOGIC);
        ft_mark(1);
        uint64_t k1 = get_ticks();
        bool after = drawn && cfg->soundafter;     /* soundafter=1: the sound after the hand-over (game.c) */
        uint64_t snd_t = 0, col_t = 0;              /* sndlog=F: the frame's sound made, the samples collected */
        snd_snap_t sd = { 0 };                      /* sndlog=F: ZeldaRenderAudio's parts */
        if (!after) {
            if (audio_late) {                       /* a drawn frame's samples before an undrawn frame's sound */
                zn_dsp_collect();
                check_audio(&r, audio_f, audio_gold);
                audio_late = false;
            }
            snd_snap(&sd);
            xp_begin();
            uint64_t s0 = get_ticks();
            ZeldaRenderAudio(g_zn_audio, kReplaySamples, 2);    /* the driver and the voices; the rest may run on */
            snd_t = get_ticks() - s0;
            xp_end();
            snd_since(&sd);
            if (s64 && cfg->tail != S64_TAIL_NOW)
                s64_backend_tail();                 /* the last frame's tail behind this frame's sound */
        }
        ft_mark(2);
        uint64_t k2 = get_ticks();
        zn_frame_view();
        ZeldaDrawPpuFrame((uint8 *)g_zn_pixels, kReplayW * 4, flags);
        ftr_cpu(FTR_PPU);
        uint64_t k3 = get_ticks();
        ft_mark(3);
        stat_add(&r.logic, k1 - k0, f);
        stat_add(full || drawn ? &r.ppu_full : &r.ppu_hdma, k3 - k2, f);
        StateHashes s = { 0 };
        bool state_later = false;           /* timing=1: the state copied, its check to come (sDef) */
        uint64_t h24 = 0, h15 = 0;
        uint64_t waited = 0, built = 0;
        if (pend->on && !drawn) {
            waited = finish_pending(&r, pend);      /* not drawing this frame: the last one shown now */
            stat_add(&r.s64_wait, waited, f);
        }
        if (drawn) {
            /* The build runs beside the previous frame's drawing; then the wait for its layers, then the cells the
             * build left for after the wait, then this frame's drawing; then the previous frame is finished (its
             * colour math and doubling ran meanwhile), checked and shown. The state is hashed after that: the test's
             * work never sits between the previous frame's layers and this frame's drawing. */
            sHook.waited = 0;
            uint64_t b0 = get_ticks();
            zn_frame_rows();
            g_zn_frame.mid_frame_writes = 0;
            g_zn_frame.vram_same_pages = ~vw_take() & 0xFFFF;     /* video RAM pages not written since the last build */
            memcpy(g_zn_frame.vram_nmi_chunks, g_zn_vram_chunks, sizeof(g_zn_vram_chunks));  /* and the chunks
                                                                * written past the watch since (glue.c) */
            memset(g_zn_vram_chunks, 0, sizeof(g_zn_vram_chunks));
            ZeldaCaptureMemory(&g_zn_frame, g_zenv.ppu);
            s64_drawlist_t dl;
            if (sXp) {
                xp_op_clear(XP_BUILD);
                xp_op_clear(XP_FINISH);
                xp_start(XP_BUILD);
            }
            s64_build_frame(builder, &g_zn_frame, &dl);
            if (sXp)
                xp_stop(XP_BUILD);
            ftr_cpu(FTR_BUILT);
            if (dl.overflow || dl.fallback_rows)
                r.s64_trouble++;
            uint64_t b1 = get_ticks();
            s64_backend_wait_layers();              /* the previous frame's layers: its planes free */
            ftr_cpu(FTR_WAITED);
            uint64_t b2 = get_ticks();
            waited = sHook.waited + (b2 - b1);
            if (sXp)
                xp_start(XP_FINISH);
            s64_build_finish(builder);
            if (sXp)
                xp_stop(XP_FINISH);
            ftr_cpu(FTR_DECODED);
            uint64_t b3 = get_ticks();
            pending_t *p = &slots[cur];
            zn_fb_begin(&p->fb);                    /* may wait for the display to free a framebuffer */
            ftr_cpu(FTR_FB);
            zn_early_arm(&p->early, &p->fb, t0, top_vi);    /* before the draw: its interrupt may come first */
            rdplist_take_wait();
            uint64_t v1 = get_ticks();
            s64_backend_draw(&dl, g_zenv.ppu->cgram, p->fb.twice ? &pic[set & 1] : &p->fb.shown, &sub_screen[set & 1],
                             p->fb.twice ? &p->fb.shown : NULL);   /* runs on: shown (and checked) next frame */
            set++;
            uint64_t v2 = get_ticks(), v3 = v2, v4 = v2, v5 = v2; /* the draw span's parts (spikes=N's @K line) */
            if (after) {
                /* soundafter=1: the frame before's samples, made after its hand-over, collected and checked here,
                 * where game.c collects them: just before this frame's sound is made. At the end of the frame that
                 * made them, or at this frame's top, the RSP has not finished them. */
                if (audio_late) {
                    zn_dsp_collect();
                    v3 = get_ticks();
                    check_audio(&r, audio_f, audio_gold);
                    audio_late = false;
                }
                snd_snap(&sd);
                xp_begin();
                v4 = get_ticks();
                ZeldaRenderAudio(g_zn_audio, kReplaySamples, 2);
                v5 = get_ticks();
                xp_end();
                snd_since(&sd);
                if (cfg->tail != S64_TAIL_NOW)
                    s64_backend_tail();             /* this frame's tail behind its own sound */
            }
            uint64_t b4 = get_ticks();
            uint64_t listwait = rdplist_take_wait();    /* in the draw and the tail: a list buffer the RDP still read */
            if (after) {
                snd_t = v5 - v4;
                col_t = v3 - v2;
            }
            if (pend->on)
                waited += finish_pending(&r, pend);     /* the previous frame: checked against golden, shown */
            stat_add(&r.s64_wait, waited, f);
            if (full && sTiming && def_take_state(&r)) {
                state_later = true;                 /* timing=1: copied now, hashed in idle time */
            } else if (full) {
                ZeldaLatePadForCheck(true);         /* latepad: the pad variables as the NMI would have left them */
                s = HashState();
                ZeldaLatePadForCheck(false);
            }
            uint64_t build = (b1 - b0) - sHook.waited + (b3 - b2);
            built = build + (b4 - v1);
            p->on = true;
            p->f = f;
            p->checked = full;
            p->hashlines = cfg->hashlines;
            pend = p;
            cur ^= 1;
            stat_add(&r.s64_build, build, f);
            stat_add(&r.s64_draw, b4 - v1, f);
            stat_add(&r.s64_vsync, v1 - b3, f);
            stat_add_us(&r.s64_sync, builder->us_sync, f);
            stat_add_us(&r.s64_spr, builder->us_sprites, f);
            stat_add_us(&r.s64_bands, builder->us_bands, f);
            stat_add_us(&r.s64_m7, builder->us_m7, f);
            stat_add_us(&r.s64_m7p, builder->us_m7p, f);
            stat_add_us(&r.s64_cells, builder->cells, f);
            stat_add_us(&r.s64_spr_decode, builder->sprites.us_decode, f);
            stat_add_us(&r.s64_spr_lines, builder->sprites.us_lines, f);
            stat_add_us(&r.s64_pages, builder->planes.pages_compared, f);
            r.vram_missed = builder->planes.same_pages_missed;
            uint32_t cpu_us = (uint32_t)TICKS_TO_US((k1 - k0) + (k3 - k2) + build + (b4 - v1));
            if (cfg->spikes > 0 && cpu_us > (uint32_t)cfg->spikes) {
                /* spikes=N: a drawn frame whose CPU work passed N us, by step (the build's own timers, us); vis:
                 * its lines not black (not forced blank, brightness above 0): 0 is a black frame */
                int vis = 0;
                for (int c = 0; c < dl.nbands; c++)
                    if (dl.band[c].level > 0)
                        for (int y = dl.band[c].y0; y < dl.band[c].y1; y++)
                            vis += !s64_forced_blank(&g_zn_frame.line[y]);
                char line[440];
                /* draw's parts: be s64_backend_draw, col the frame before's samples collected (the RSP's sound
                 * finished), chk their hash, snd ZeldaRenderAudio, tail s64_backend_tail; lw of be and tail, the
                 * waits for a list buffer */
                snprintf(line, sizeof(line), "@K %d vis %d cpu %lu: logic %lu ppu %lu build %lu draw %lu | sync %lu sprites %lu "
                         "(decode %lu lines %lu) bands %lu m7 %lu m7p %lu cells %lu pages %lu | be %lu col %lu chk %lu "
                         "snd %lu tail %lu lw %lu | scmp %lu sscan %lu vw %lu", f, vis, (unsigned long)cpu_us,
                         (unsigned long)TICKS_TO_US(k1 - k0), (unsigned long)TICKS_TO_US(k3 - k2),
                         (unsigned long)TICKS_TO_US(build), (unsigned long)TICKS_TO_US(b4 - v1),
                         (unsigned long)builder->us_sync, (unsigned long)builder->us_sprites,
                         (unsigned long)builder->sprites.us_decode, (unsigned long)builder->sprites.us_lines,
                         (unsigned long)builder->us_bands, (unsigned long)builder->us_m7, (unsigned long)builder->us_m7p,
                         (unsigned long)builder->cells, (unsigned long)builder->planes.pages_compared,
                         (unsigned long)TICKS_TO_US(v2 - v1), (unsigned long)TICKS_TO_US(v3 - v2),
                         (unsigned long)TICKS_TO_US(v4 - v3), (unsigned long)TICKS_TO_US(v5 - v4),
                         (unsigned long)TICKS_TO_US(b4 - v5), (unsigned long)TICKS_TO_US(listwait),
                         (unsigned long)TICKS_TO_US(builder->planes.ticks_cmp),
                         (unsigned long)TICKS_TO_US(builder->planes.ticks_scan),
                         (unsigned long)builder->planes.words_changed);
                if (sXp) {
                    size_t ln = strlen(line);
                    xp_build_counts(line + ln, sizeof(line) - ln);
                }
                zn_raw(line);
            }
            if (full)
                r.checked++;
        } else if (full) {
            ReplayCutTo15(g_zn_pixels, sPix15);
            ZeldaLatePadForCheck(true);
            s = HashState();
            ZeldaLatePadForCheck(false);
            h24 = HashU32(g_zn_pixels, kReplayW * kReplayH);
            h15 = HashU16(sPix15, kReplayW * kReplayH);
            r.checked++;
        }
        uint64_t c0 = get_ticks();
        if (!after)
            zn_dsp_collect();                       /* the frame's samples into g_zn_audio */
        uint64_t c1 = get_ticks();
        if (!after)
            col_t = c1 - c0;
        if (cfg->sndlog > 0 && f >= cfg->sndlog) {
            /* sndlog=F: d drawn, then ZeldaRenderAudio and the collect in us (the collect waits for the RSP's part:
             * the frame's own samples, or with soundafter the frame before's); then inside ZeldaRenderAudio, us: the
             * driver call (SpcPlayer_GenerateSamples, a forced render inside it included), the DSP (dsp_run and
             * the job's render), the output, the wait for the RSP; the plan: all, check, pass 1, pass 2, end; the
             * RSP calls: voices begin, post begin, voices end, post end; the job's writes (a count); in ares (emux),
             * the data cache misses, writebacks and instruction cache misses of ZeldaRenderAudio, then of its driver,
             * its plan's walk and its RSP calls' setup */
            char sl[300];
            #define SU(x) (unsigned long)TICKS_TO_US(x)
            snprintf(sl, sizeof(sl), "@S %d %d %lu %lu | %lu %lu %lu %lu | %lu %lu %lu %lu %lu | %lu %lu %lu %lu | %lu "
                     "| %lu %lu %lu | %lu %lu %lu | %lu %lu %lu | %lu %lu %lu",
                     f, drawn ? 1 : 0, SU(snd_t), SU(col_t), SU(sd.spc), SU(sd.dsp), SU(sd.out), SU(sd.wait), SU(sd.all),
                     SU(sd.check), SU(sd.p1), SU(sd.p2), SU(sd.end), SU(sd.vb), SU(sd.pb), SU(sd.ve), SU(sd.pe),
                     (unsigned long)sd.writes,
                     (unsigned long)sXpm[1][0], (unsigned long)sXpm[1][1], (unsigned long)sXpm[1][2],
                     (unsigned long)sXpm[2][0], (unsigned long)sXpm[2][1], (unsigned long)sXpm[2][2],
                     (unsigned long)sXpm[3][0], (unsigned long)sXpm[3][1], (unsigned long)sXpm[3][2],
                     (unsigned long)sXpm[4][0], (unsigned long)sXpm[4][1], (unsigned long)sXpm[4][2]);
            #undef SU
            zn_raw(sl);
        }
        stat_add(&r.audio, (k2 - k1) + (c1 - c0), f);
        if (drawn)
            stat_add(&r.s64_frame, (k3 - k0) + waited + built + (c1 - c0), f);
        uint64_t ha = after ? 0 : HashU16((const uint16_t *)g_zn_audio, kReplaySamples * 2);   /* after: next frame */
        Ppu *ppu = g_zenv.ppu;
        char bri = ppu->forcedBlank ? 'X' : "0123456789abcdef"[ppu->brightness & 15];
        r.done = f + 1;
        ft_mark(4);
        if (full && !s64 && cfg->show > 0 && (r.checked - 1) % cfg->show == 0) {
            status_lines(cfg, &r, status, sizeof(status));
            zn_show_15(sPix15, lines, 1);
        }
        ft_frame_end();

        gold_t g;
        if (!gold_next(&g)) {
            zn_fatal("golden.bin ends at frame %d", f);
        }
        uint32_t m = (!after && ha != g.audio) << 3 | (bri != g.bri) << 4;
        if (after) {
            audio_late = true;
            audio_f = f;
            audio_gold = g.audio;
        }
        if (state_later) {
            sDef.state_on = true;
            sDef.state_f = f;
            sDef.state_gold = g.state;
        } else if (full) {
            /* s64: the picture is checked once drawn (finish_pending) */
            m |= (s.all != g.state && !sWideTest) | (!s64 && h24 != g.h24) << 1 | (!s64 && h15 != g.h15) << 2;
        }
        if (pend->on && pend->f == f)
            pend->g = g;
        note_bad(&r, f, m);
        if (m && r.reported < 8) {
            r.reported++;
            zn_log("MISMATCH frame %d%s:%s%s%s%s%s", f, full ? "" : " (sound and brightness checked)", m & 1 ? " state" : "", m & 2 ? " frame24" : "",
                        m & 4 ? " frame15" : "", m & 8 ? " audio" : "", m & 16 ? " bri" : "");
            zn_log("  console state %s w%s s%s v%s o%s c%s", hex64(a, s.all), hex64(b, s.wram),
                        hex64(c, s.sram), hex64(d, s.vram), hex64(e, s.oam), hex64(g5, s.cgram));
            zn_log("  golden  state %s", hex64(a, g.state));
            zn_log("  console f24 %s f15 %s audio %s bri %c", hex64(a, h24), hex64(b, h15), hex64(c, ha), bri);
            zn_log("  golden  f24 %s f15 %s audio %s bri %c", hex64(a, g.h24), hex64(b, g.h15),
                        hex64(c, g.audio), g.bri);
        }
        if (cfg->hashlines && full) {       /* s64: f15 comes once drawn, as an H15 line */
            link_printf("H %07d %s %s %s %s %c", f, hex64(a, s.all), hex64(b, h24), hex64(c, h15), hex64(d, ha), bri);
        }
        if (r.done % 600 == 0) {
            report_status(cfg, &r);
        }
        ft_report_t t;
        if (ft_report_ready(&t)) {
            ft_report_link(&t);
        }
        uint32_t arg;
        if (link_service(&arg) == 'x') {
            report_status(cfg, &r);
        }
        ftr_poll();
        link_flush();
    }
    if (pend->on)
        finish_pending(&r, pend);
    if (sTiming) {
        def_finish_state(&r);
        def_finish_pic(&r);
        zn_say("timing=1: hash jobs finished at once, not in idle time: %lu", (unsigned long)sDef.sync_finishes);
    }
    if (audio_late) {
        zn_dsp_collect();
        check_audio(&r, audio_f, audio_gold);
    }

    uint64_t us = TICKS_TO_US(get_ticks() - r.t_start);
    uint32_t any = r.bad[0] + r.bad[1] + r.bad[2] + r.bad[3] + r.bad[4];
    zn_say("replay %d %s: %d frames (%d fully checked) in %lu s", cfg->replay, cfg->path, r.done, r.checked,
           (unsigned long)(us / 1000000));
    for (int i = 0; i < 5; i++) {
        if (r.bad[i]) {
            zn_say("  %s: %lu frames differ, first %d", kColNames[i], (unsigned long)r.bad[i], r.first_bad[i]);
        }
    }
    zn_say("game saves seen (not written): %lu", (unsigned long)g_sram_writes);
    char t1[48], t2[48], t3[48], t4[48];
    stat_print("logic", &r.logic, t1, sizeof(t1));
    stat_print("ppu-drawn", &r.ppu_full, t2, sizeof(t2));
    stat_print("ppu-hdma-only", &r.ppu_hdma, t3, sizeof(t3));
    stat_print("audio", &r.audio, t4, sizeof(t4));
    struct mallinfo mi = mallinfo();
    zn_say("TIMES replay %d %s (us avg/max@frame): %s %s [%lu frames] %s %s; heap %lu KB", cfg->replay,
                cfg->path, t1, t2, (unsigned long)r.ppu_full.n, t3, t4, (unsigned long)(mi.uordblks / 1024));
    if (s64 && r.ppu_full.n) {
        /* The line captures inside ppu-drawn (glue.c). */
        zn_say("TIMES ppu capture: lines %lu us a drawn frame; copied from the line above %lu of %lu (the mode 7 "
               "matrix read again in %lu, the window positions in %lu)",
               (unsigned long)(TICKS_TO_US(g_zn_ticks_capline) / r.ppu_full.n), (unsigned long)g_zn_capline_copies,
               (unsigned long)g_zn_capline_lines, (unsigned long)g_zn_capline_m7, (unsigned long)g_zn_capline_win);
    }
    if (r.done) {
        unsigned long spc = (unsigned long)(TICKS_TO_US(g_zn_ticks_spc) / r.done);
        unsigned long dsp = (unsigned long)(TICKS_TO_US(g_zn_ticks_dsp) / r.done);
        unsigned long out = (unsigned long)(TICKS_TO_US(g_zn_ticks_out) / r.done);
        /* As calls come, the DSP runs inside the driver's call (dsp_run); as a job, it renders after (dsp_run counts). */
        unsigned long driver = g_zn_dspjob ? spc : spc - dsp;
        zn_say("TIMES sound per frame (us avg): driver %lu, DSP %lu (%s%s), output %lu", driver, dsp, cfg->dsp,
               g_zn_dsprsp ? (g_zn_dspasync ? ", runs on" : ", waited for") : "", out);
    }
    if (g_zn_s64dsp) {
        /* The shared DSP's own checks (snes64/audio/s64dsp.h): any of them not 0 fails the run. */
        const s64dsp_t *d = zn_s64dsp();
        zn_say("DSP s64: echo overlaps %lu, writes past 0x7f %lu, reset mismatches %lu", (unsigned long)d->echo_overlaps,
               (unsigned long)d->bad_writes, (unsigned long)g_zn_dsp_reset_mismatch);
        any += d->echo_overlaps != 0 || d->bad_writes != 0 || g_zn_dsp_reset_mismatch != 0;
        unsigned long fr = r.done ? (unsigned long)r.done : 1;
        if (g_zn_dspjob)
            zn_say("DSP job: most writes in one job %lu, renders forced by a full log %lu",
                   (unsigned long)g_zn_dsp_log_max, (unsigned long)g_zn_dsp_log_flushes);
        if (g_zn_dspplan)
            zn_say("DSP plan: jobs planned %lu; not planned: empty %lu, noise or pitch modulation %lu, key-ons %lu, "
                   "pieces %lu, echo delay %lu, entries %lu", (unsigned long)g_zn_dsp_plans[0],
                   (unsigned long)g_zn_dsp_plans[1], (unsigned long)g_zn_dsp_plans[2],
                   (unsigned long)g_zn_dsp_plans[3], (unsigned long)g_zn_dsp_plans[4],
                   (unsigned long)g_zn_dsp_plans[5], (unsigned long)g_zn_dsp_plans[6]);
        if (g_zn_dsprsp)
            zn_say("DSP rsp: the CPU's wait for the RSP %lu us a frame (in DSP); jobs on the CPU (EDL 0) %lu, "
                   "waited for at once (echo by the sound RAM's edge) %lu",
                   (unsigned long)(TICKS_TO_US(g_zn_ticks_rspwait) / fr), (unsigned long)g_dsppost_cpu_jobs,
                   (unsigned long)g_dsppost_edge_jobs);
        if (g_zn_dspplan) {
            /* The plan's walk by part, and the RSP calls' setup and cache work (us a frame). */
            const s64dsp_t *dd = zn_s64dsp();
            zn_say("DSP plan per frame (us): all %lu = check %lu, pass 1 %lu, pass 2 %lu (silent tails %lu, sounding blocks "
                   "%lu), end %lu, rest; rsp calls: voices begin %lu end %lu, post begin %lu end %lu",
                   (unsigned long)(TICKS_TO_US(dd->ptick.all) / fr), (unsigned long)(TICKS_TO_US(dd->ptick.check) / fr),
                   (unsigned long)(TICKS_TO_US(dd->ptick.pass1) / fr), (unsigned long)(TICKS_TO_US(dd->stats.ticks_voices) / fr),
                   (unsigned long)(TICKS_TO_US(dd->ptick.silent) / fr),
                   (unsigned long)(TICKS_TO_US(dd->ptick.blocks) / fr), (unsigned long)(TICKS_TO_US(dd->ptick.end) / fr),
                   (unsigned long)(TICKS_TO_US(g_zn_ticks_job[ZN_JOB_VBEGIN]) / fr),
                   (unsigned long)(TICKS_TO_US(g_zn_ticks_job[ZN_JOB_VEND]) / fr),
                   (unsigned long)(TICKS_TO_US(g_zn_ticks_job[ZN_JOB_PBEGIN]) / fr),
                   (unsigned long)(TICKS_TO_US(g_zn_ticks_job[ZN_JOB_PEND]) / fr));
            zn_say("DSP plan counts per frame (x10): writes %lu, applied by a voice's walk %lu; sounding stretches %lu, "
                   "one-sample steps %lu, spans new %lu merged %lu", (unsigned long)(dd->ptick.writes * 10 / fr),
                   (unsigned long)(dd->ptick.stops * 10 / fr), (unsigned long)(dd->ptick.stretches * 10 / fr),
                   (unsigned long)(dd->ptick.steps * 10 / fr), (unsigned long)(dd->ptick.spans_new * 10 / fr),
                   (unsigned long)(dd->ptick.spans_merged * 10 / fr));
        }
        /* Where its time goes (count register: 2 CPU cycles a tick). */
        const s64dsp_stats_t *st = &d->stats;
        zn_say("DSP s64 per frame: voices %lu us (decoding %lu us), echo and output %lu us; voice-samples sounding %lu "
               "silent %lu; blocks decoded by sounding voices %lu.%lu, by silent %lu.%lu",
               (unsigned long)(TICKS_TO_US(st->ticks_voices) / fr), (unsigned long)(TICKS_TO_US(st->ticks_decode) / fr),
               (unsigned long)(TICKS_TO_US(st->ticks_out) / fr), (unsigned long)(st->voice_samples_sounding / fr),
               (unsigned long)(st->voice_samples_silent / fr), (unsigned long)(st->decodes_sounding / fr),
               (unsigned long)(st->decodes_sounding * 10 / fr % 10), (unsigned long)(st->decodes_silent / fr),
               (unsigned long)(st->decodes_silent * 10 / fr % 10));
    }
    if (s64) {
        char t5[48], t6[48], t7[48];
        stat_print("s64-build", &r.s64_build, t1, sizeof(t1));
        stat_print("s64-draw", &r.s64_draw, t2, sizeof(t2));
        stat_print("s64-wait", &r.s64_wait, t5, sizeof(t5));
        stat_print("s64-frame", &r.s64_frame, t6, sizeof(t6));
        stat_print("vsync", &r.s64_vsync, t7, sizeof(t7));
        zn_say("TIMES shared renderer (us avg/max@frame): %s %s [%lu frames]; draw lists with trouble %lu; "
               "frame24 not checked (5-bit framebuffer)", t1, t2, (unsigned long)r.s64_build.n,
               (unsigned long)r.s64_trouble);
        zn_say("TIMES frame, drawing run on (us avg/max@frame): %s (the waits for the previous frame's layers and "
               "its finish) %s (logic, sound, capture, waits, build, draw); %s (not counted); display "
               "mode %d%s", t5, t6, t7, zn_video_current(), cfg->drawall ? ", every frame drawn" : "");
        s64_backend_stats_t bs = s64_backend_stats();
        unsigned long bf = bs.frames ? bs.frames : 1;
        zn_say("backend per drawn frame (x10): draws %lu, fills %lu, lists %lu (buffers handed to the RDP %lu, command "
               "words %lu), mode changes %lu, target changes %lu; "
               "colour math bands as black fills %lu, on the RSP %lu; fade pass runs %lu (in all %lu)",
               (unsigned long)(bs.draws * 10ull / bf), (unsigned long)(bs.fills * 10ull / bf),
               (unsigned long)(bs.lists * 10ull / bf), (unsigned long)(bs.handovers * 10ull / bf),
               (unsigned long)(bs.words * 10ull / bf), (unsigned long)(bs.modes * 10ull / bf),
               (unsigned long)(bs.targets * 10ull / bf), (unsigned long)(bs.clip_bands * 10ull / bf),
               (unsigned long)(bs.math_bands * 10ull / bf), (unsigned long)(bs.fade_bands * 10ull / bf),
               (unsigned long)bs.fade_bands);
        zn_say("lists' buffers outgrown by a frame (its lists so far released mid-frame): %lu",
               (unsigned long)rdplist_outgrown());
        {
            const __typeof__(builder->m7stat) *m = &builder->m7stat;
            zn_say("mode 7 lines per drawn frame: scaled by the RDP %lu (span bytes %lu a line, the line before's read "
                   "again %lu, from mode 7's plane %lu); the plane's tiles decoded %lu in all, frames with it %lu, without "
                   "units for it %lu", (unsigned long)(m->scaled / bf), (unsigned long)(m->scaled ? m->span_bytes / m->scaled : 0),
                   (unsigned long)(m->span_reused / bf), (unsigned long)(m->plane_lines / bf),
                   (unsigned long)m->plane_tiles, (unsigned long)m->plane_frames, (unsigned long)m->plane_none);
            zn_log("mode 7 lines per drawn frame: %lu made, %lu unrotated (tiles gathered %lu a line, same texel row "
                   "as the line before %lu, outside clipped %lu, magnified %lu); unrotated lines' gather %lu us, pixel "
                   "loop %lu us; scaled by the RDP %lu (span bytes %lu a line); on the CPU: rotated %lu, not clipped %lu, "
                   "flipped %lu, step %lu, fill outside %lu, wider than 1024 %lu, span set full %lu",
                   (unsigned long)(m->lines / bf), (unsigned long)(m->rows / bf),
                   (unsigned long)(m->rows ? m->tiles / m->rows : 0), (unsigned long)(m->row_same / bf),
                   (unsigned long)(m->clip / bf), (unsigned long)(m->magnified / bf),
                   (unsigned long)(TICKS_TO_US(m->ticks_gather) / bf), (unsigned long)(TICKS_TO_US(m->ticks_pixels) / bf),
                   (unsigned long)(m->scaled / bf), (unsigned long)(m->scaled ? m->span_bytes / m->scaled : 0),
                   (unsigned long)(m->cpu_why[0] / bf), (unsigned long)(m->cpu_why[1] / bf), (unsigned long)(m->cpu_why[2] / bf),
                   (unsigned long)(m->cpu_why[3] / bf), (unsigned long)(m->cpu_why[4] / bf), (unsigned long)(m->cpu_why[5] / bf),
                   (unsigned long)(m->cpu_why[6] / bf));
        }
        zn_say("backend CPU per drawn frame (us): all %lu = before the schedule %lu, schedule %lu, rdpq calls %lu, "
               "lists begun and ended %lu, list commands %lu, the rest %lu; ops merged (x10) %lu",
               (unsigned long)(TICKS_TO_US(bs.t_all) / bf), (unsigned long)(TICKS_TO_US(bs.t_prep) / bf),
               (unsigned long)(TICKS_TO_US(bs.t_sched) / bf), (unsigned long)(TICKS_TO_US(bs.t_rdpq) / bf),
               (unsigned long)(TICKS_TO_US(bs.t_lists) / bf), (unsigned long)(TICKS_TO_US(bs.t_emit) / bf),
               (unsigned long)(TICKS_TO_US(bs.t_tail) / bf), (unsigned long)(bs.merged * 10ull / bf));
        any += r.s64_trouble;
        any += r.vram_missed != 0;     /* the write watch missed a change (--vramcheck): the run fails */
    }
    zn_say("RESULT replay %d %s: %s", cfg->replay, cfg->path, any || r.not_replay ? "MISMATCH" : "IDENTICAL to golden");
    report_status(cfg, &r);
    if (zn_video_current() != 0)
        zn_video_mode(0);                           /* the status screen below is drawn in mode 0 */
    snprintf(status, sizeof(status), "r%d %.3s done: %s", cfg->replay, cfg->path, any ? "MISMATCH" : "identical");
    for (;;) {
        zn_show_15(sPix15, lines, 1);
        uint32_t arg;
        if (link_service(&arg) == 'x') {
            report_status(cfg, &r);
            link_printf("B TIMES replay %d %s (us avg/max@frame): %s %s [%lu frames] %s %s", cfg->replay, cfg->path,
                        t1, t2, (unsigned long)r.ppu_full.n, t3, t4);
            link_printf("B RESULT replay %d %s: %s", cfg->replay, cfg->path,
                        any || r.not_replay ? "MISMATCH" : "IDENTICAL to golden");
        }
        link_flush();
    }
}
