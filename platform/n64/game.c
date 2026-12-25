/*
 * The game on the console: renderer=ref, zelda3's reference renderer (correct and slow), or renderer=s64, the shared
 * renderer (snes64/render's builder on the CPU, snes64/n64/backend.c on the RDP and RSP).
 *
 * renderer=s64 runs a frame as the replay test does (replay.c): logic, sound, the PPU capture (each line's state)
 * and the build, all while the previous frame is still being drawn; then the wait for that frame's layers (not its
 * colour math and doubling: s64_backend_wait_layers); then the planes' cells the build left for after the wait, and
 * this frame's drawing, queued to run on; then the previous frame finished (its brightness steps, display_show),
 * its colour math and doubling having run while this frame was built and queued. In "4:3 SNES" the picture is
 * drawn into a 256-wide surface and doubled by the RDP into the 512-wide framebuffer; in the 256-wide modes it is
 * drawn there directly.
 * With tail=overlap (backend.h) a frame's colour math and doubling are RSP passes on one of two sets of screens,
 * queued after the next frame's sound and started when the frame's layers end, while the next frame's layers go
 * ahead of them into the other set.
 * With pace=1 (the default) each frame starts at a video retrace with no frame waiting to be put up, the pad read right
 * after it, and its picture goes up two retraces later; with latepad=1 (the default) the game's logic reads that pad in
 * the same frame, so a press is answered on screen two frames later. Left to itself (pace=0) the loop runs ahead until
 * the display has no framebuffer free and waits there, in display_get: one finished frame always waits behind the one
 * on screen, a frame more. A display mode change waits for the frame being drawn (its framebuffer goes with the old
 * mode).
 *
 * Pad: both the stick and the D-pad to the eight directions, their bits ORed (opposite directions cancel in
 * ZeldaRunFrame), B sword (SNES B),
 * A action (SNES A), C-down item (SNES Y), C-up map (SNES X), Start menu, Z select, L and R as on a SNES.
 * L and R change the item in play, without the menu, and C-left and C-right do too (hud.c): the items owned, in the
 * menu's order, held to repeat. In the item menu C-down with a direction moves an item, and once one has been moved
 * they keep to the menu's top row. The settings, the display mode too, are on the file select's OPTIONS (options.h).
 * With "Item switching: N64" C-left and C-right are item buttons too (hud.c, ZeldaItemButtons): in the item menu each of
 * the three takes the item under the cursor, and in play only L and R change C-down's.
 *
 * Sound: 534 samples a frame (zelda3's reference stream), pushed without waiting. While the build runs below
 * 60 fps the output underruns; frames are never doubled up to catch up.
 *
 * Saves: the game's 8 KB save RAM is read from the cartridge SRAM at boot and written there whenever the game saves
 * (glue.c wraps ZeldaWriteSram).
 *
 * The sound is made before the picture: with dsp=rsp the RSP makes its echo and output while the CPU draws, and
 * zn_dsp_collect() takes the samples after. The picture never touches the sound, so the order changes nothing.
 *
 * Link lines: @T frame times every 60 frames (logic, audio, ppu, collect, show; renderer=s64: logic, audio,
 * capture, wait, build, draw), with late = frames that took more than one retrace (16.7 ms). Link letters: x
 * (status), v N (display mode N), w N (the wide view: 1 without its seam, 0 with it; video.c).
 */
#include <libdragon.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/zelda_rtl.h"
#include "src/audio.h"
#include "snes/ppu.h"

#include "dsp_glue.h"

#include "backend.h"
#include "cells.h"
#include "frametime.h"
#include "sndout.h"
#include "frametrace.h"
#include "early.h"
#include "link.h"
#include "ppu_capture.h"
#include "save.h"
#include "vramwatch.h"
#include "options.h"
#include "zelda_n64.h"
#include "../snes64/render/builder.h"

#define SNES_SAVE_BYTES 8192

static const char *const kSections[] = { "logic", "audio", "ppu", "collect", "show" };
/* renderer=s64: "audio" is the driver and the collection; "capture" the reference PPU's HDMA and line states */
static const char *const kSectionsS64[] = { "logic", "audio", "capture", "wait", "build", "draw" };

static int sWantMode = -1;          /* a display mode asked for (pad or link), switched to between frames */

/* zelda3's input bits (src/main.c, kKbdRemap): the SNES pad in this order. */
enum {
    kB = 1 << 0, kY = 1 << 1, kSelect = 1 << 2, kStart = 1 << 3,
    kUp = 1 << 4, kDown = 1 << 5, kLeft = 1 << 6, kRight = 1 << 7,
    kA = 1 << 8, kX = 1 << 9, kL = 1 << 10, kR = 1 << 11,
    kCLeft = 1 << 12, kCRight = 1 << 13,        /* ours: not on a SNES pad, taken off before the game sees it */
};

static int iabs(int v) { return v < 0 ? -v : v; }

extern uint8 g_ram[131072];     /* engine/src/variables.h, whose macros stay out of here */

/* The game's module and submodule: main_module_index at 0x10, submodule_index at 0x11. */
static bool in_play(void) {                     /* a dungeon, the overworld, a special overworld area */
    return g_ram[0x10] == 7 || g_ram[0x10] == 9 || g_ram[0x10] == 11;
}

/* L or R (C-left, C-right) in play, this frame's item change (g_zelda_item_step): at the press, then held 24 frames, every 8. Held
 * since before play it does nothing: the press must come in play. */
static int item_step(int dir, bool pressed) {
    static int held_dir, held;
    if (!dir || (dir != held_dir && !pressed)) {
        held_dir = 0;
        return 0;
    }
    if (dir != held_dir) {
        held_dir = dir;
        held = 0;
        return dir;
    }
    held++;
    return held >= 24 && (held - 24) % 8 == 0 ? dir : 0;
}

/* For tests (tools/build-n64.sh --keys FILE): lines "FROM TO BITS", the loop's passes from 0, BITS as above in decimal or 0x hex;
 * the sum of the lines that hold. The pad is not read then. */
enum { kScriptMax = 200 };
static struct { int from, to, bits; } sScript[kScriptMax];
static int sScriptN;

static void script_load(void) {
    FILE *f = fopen("rom:/keys.txt", "r");
    while (f && sScriptN < kScriptMax && fscanf(f, "%d %d %i", &sScript[sScriptN].from, &sScript[sScriptN].to, &sScript[sScriptN].bits) == 3)
        sScriptN++;
    if (f)
        fclose(f);
}

static int script_pad(void) {
    static int at;
    int k = 0;
    for (int i = 0; i < sScriptN; i++)
        if (at >= sScript[i].from && at <= sScript[i].to)
            k |= sScript[i].bits;
    at++;
    return k;
}

static int read_pad(void) {
    joypad_poll();
    joypad_inputs_t in = joypad_get_inputs(JOYPAD_PORT_1);
    int k = 0;
    if (in.btn.b) k |= kB;
    if (in.btn.a) k |= kA;
    if (in.btn.c_down) k |= kY;
    if (in.btn.c_up) k |= kX;
    if (in.btn.start) k |= kStart;
    if (in.btn.z) k |= kSelect;
    if (in.btn.l) k |= kL;
    if (in.btn.r) k |= kR;
    if (in.btn.c_left) k |= kCLeft;
    if (in.btn.c_right) k |= kCRight;
    if (in.btn.d_up) k |= kUp;
    if (in.btn.d_down) k |= kDown;
    if (in.btn.d_left) k |= kLeft;
    if (in.btn.d_right) k |= kRight;
    /* The stick to eight directions: a dead zone, then a diagonal unless one axis is 2.4 times the other
     * (22.5 degrees either side of an axis). */
    int x = in.stick_x, y = in.stick_y;
    if (x * x + y * y >= 24 * 24) {
        bool horiz = iabs(x) * 5 >= iabs(y) * 2;    /* within 67.5 degrees of the horizontal axis */
        bool vert = iabs(y) * 5 >= iabs(x) * 2;
        if (horiz) k |= x > 0 ? kRight : kLeft;
        if (vert) k |= y > 0 ? kUp : kDown;
    }
    if (sScriptN)
        k = script_pad();
    int mode = opt_want_mode();
    if (mode >= 0)
        sWantMode = mode;

    static int before;
    int hit = k & ~before;
    before = k;
    bool three = opt_three_items();
    /* L and R always; C-left and C-right too, unless they have items of their own. */
    int prev = kL | (three ? 0 : kCLeft), next = kR | (three ? 0 : kCRight);
    g_zelda_item_step = item_step(in_play() ? !!(k & next) - !!(k & prev) : 0, (hit & (prev | next)) != 0);
    g_zelda_item_buttons = (k & kY ? 1 : 0) | (k & kCLeft ? 2 : 0) | (k & kCRight ? 4 : 0);
    return k & ~(kCLeft | kCRight);
}

/*
 * The frame's sound to the output, its queue held level.
 *
 * The game makes 534 samples a frame and the console shows 59.826 frames a second (240p, 263 lines): 31,947 samples
 * a second. The output's rate is the video clock over a whole divider: 32,040 gives 1519, 32,049 a second, which
 * outruns the game by 100 samples a second and leaves gaps. So the divider is 1524 (kAudioHz): 31,943 a second, 4 fewer
 * than made. The queue is started with silence and held near sLevelMin: every other slice goes out two samples longer
 * (its last repeated) or shorter (its last dropped) while the level is off it. That is 0.19% either way. What a late
 * frame missed is made up by sound_keep, below. The samples themselves are the DSP's, as the replay test hashes them.
 */
enum { kAudioHz = 31949 };

static bool sSoundMade;             /* a slice (534 samples) made and not pushed yet: on the RSP, or in its block (sndout.h) */
static uint32_t sExtraSlices;       /* slices made beyond one a frame (sound_keep) */
static uint32_t sSlicesLeft;        /* frames whose own slice was left out (sound_busy) */

/* The samples queued, the slice made and not yet pushed included. */
static int sound_level(void) {
    return so_level() + (sSoundMade ? 534 : 0);
}

static int sTrim;                   /* the next slice pushed: two samples more (2) or fewer (-2), toward sLevelMin */
static int16_t *sSlice;             /* the slice made and not pushed yet: its block */
/* The queue just before each push, how near it came to dry: the fewest samples, and the pushes that found fewer than 160, 320, 640
 * and 1,280 (5, 10, 20 and 40 ms). */
static int sLeast = 1 << 30;
static uint32_t sBelow[4];

static void push_audio(void) {
    int queued = so_level();
    ft_audio_push(queued, SO_CAPACITY);             /* the output looked at: dry is a gap (frametime.h) */
    sLeast = queued < sLeast ? queued : sLeast;
    for (int i = 0; i < 4; i++)
        sBelow[i] += queued < 160 << i;
    for (int i = 534 * 2; i < (534 + sTrim) * 2; i++)
        sSlice[i] = sSlice[i - 2];
    so_end(534 + sTrim);
}

/*
 * The sound kept to real time. One slice is made a frame, but a frame that takes three retraces (a room's load, 44-61
 * ms) plays three. A SNES's sound chip plays on through a load. So the slices missing are made as well:
 * ZeldaRenderAudio with no new frame goes on from the last frame's commands, as the chip does. The replay test keeps
 * one slice a frame, as golden has.
 *
 * Where: between the steps of a frame already past its retrace (that time is lost anyway), in the paced loop's idle
 * time, and early in a frame when the last one's time says it fits. Elsewhere only if the output is about to run dry:
 * a slice that makes a frame late costs the slice it makes, and the game could stay at 30 fps; but once late, that
 * frame makes every slice missing. And only once the RSP has finished the slice before, since collecting it waits
 * otherwise. A finished slice is pushed at the first of these places.
 */
enum { kLevelMin = 1400,            /* sLevelMin's default: a frame's sound 22 ms behind its picture, and never fewer than 376 samples
                                     * (12 ms) left at a push on the console (1,100: 12 ms behind, but 68 left) */
       kRetraceUs = 16710 };
static int sLevelMin = kLevelMin;   /* samples queued just before a frame's slice is made (soundlevel=N) */
#define kLevelLow (sLevelMin - 250) /* at the places above: a slice is missing */
static bool sKeep;                  /* on: soundafter=1 and the paced loop */
static uint64_t sTopTicks;          /* the frame's top */
static uint32_t sExtraUs, sLastUs = kRetraceUs;     /* this frame's extra slices; the last frame's CPU without them */
static uint32_t sSliceUs = 4000;    /* what a slice takes the CPU: the last frame's own */

/* A recorded run (replay=N) logs each frame a gap began in: when it passed each step, us from its top (sStep). */
enum { STEP_LOGIC, STEP_PPU, STEP_BUILT, STEP_WAITED, STEP_DECODED, STEP_DRAWN, STEP_SOUND, STEPS };
static uint32_t sStep[STEPS];
static bool sLit, sWasLit;          /* the frame's picture is not black: some line lit, at a brightness above 0 */
static uint32_t sWas[14];           /* the frame before's: its steps, end, slices and the builder's parts ("LATE") */
/* A recorded run's sound, frame by frame ("SND" lines, for the frames with an extra slice, or one left out, or a short
 * queue): the samples queued at the top, the extra slices and when the first began, the queue at the frame's own slice (all of it,
 * and in whole buffers), whether that was made (1 at once, 2 waited, 0 left out), when it was over, and when the slice before was
 * first seen finished; us from the top. */
static struct { int top, extra, own_level, own_whole, own; uint32_t extra_at, own_at, ready_at; } sSnd;
static void step_at(int s) {
    sStep[s] = (uint32_t)TICKS_TO_US(get_ticks() - sTopTicks);
}

/* A slice made in the block it will be played from (sndout.h): there once collected. */
static void make_slice(void) {
    sSlice = so_begin();
    ZeldaRenderAudio(sSlice, 534, 2);
}

/* The slice made before, collected (waits for the RSP: zn_dsp_ready) and pushed. */
static void sound_push(void) {
    if (sSoundMade) {
        zn_dsp_collect();
        push_audio();
        sSoundMade = false;
    }
}

static int64_t sBehind;             /* the frames' own slices: us from the picture's retrace to the first sample heard, summed */
static uint32_t sBehindN;

/* soundafter=1: a frame's own slice. */
static void sound_slice(void) {
    sound_push();
    int level = sound_level();
    static bool turn;
    turn = !turn;
    /* Up to the level, not to 200 below it: the load after the file screen is 25 ms of logic, where no slice can be
     * made. */
    sTrim = !turn ? 0 : level > sLevelMin + 200 ? -2 : level < sLevelMin ? 2 : 0;
    /* How far behind its picture the slice will be heard: the picture goes up two retraces after the frame's top. */
    sBehind += TICKS_TO_US(get_ticks() - sTopTicks) + (int64_t)level * 1000000 / kAudioHz - 2 * kRetraceUs;
    sBehindN++;
    uint64_t t = get_ticks();
    make_slice();
    sSliceUs = (uint32_t)TICKS_TO_US(get_ticks() - t);
    sSoundMade = true;
}

/* The samples queued for the output, a slice made and not yet pushed apart. */
static int sound_whole(void) {
    return so_level();
}

/*
 * At the frame's own slice: is an extra one of this frame still on the RSP? The own slice would wait for it (4-5 ms on
 * the console) with the frame's tail behind both, and the picture would come 2 ms too late: a retrace lost, so a slice
 * missing again, and an extra one some frames later, late again. So the tail goes first and the own slice is left out:
 * this frame has made one, and a missing one is made up where it fits (sound_keep). Unless the output is short
 * (sound_whole): the extra slice is pushed a few ms into the next frame. But only when waiting would cost the frame its
 * retrace (sound_wait), and then the slice is owed: made in this frame's idle time if the RSP is done by then. Without
 * that a light scene would make an early extra slice in each frame and leave out its own, one slice short for hundreds
 * of frames, and the next heavy moment would run the output dry.
 */
static bool sSliceOwed;             /* this frame's own slice left out, and not made since */
static bool sound_busy(void) {
    return sKeep && sSoundMade && !zn_dsp_ready();
}

/* Until the slice before is finished, as long as the frame can still end in time with its own; true if it is. */
static bool sound_wait(void) {
    while (!zn_dsp_ready())
        if (TICKS_TO_US(get_ticks() - sTopTicks) + sSliceUs + 1000 > kRetraceUs)
            return false;
    return true;
}

/* The output lasts, with spare samples over, until to_us after the frame's top, at 32 samples a ms. A slice still on the
 * RSP is pushed at the latest at kPushedUs, by a step of the next frame. */
enum { kPushedUs = 24000 };
static bool sound_lasts(int spare, int to_us) {
    int t = (int)TICKS_TO_US(get_ticks() - sTopTicks);
    return sound_whole() >= spare + (t < to_us ? (to_us - t) * 32 / 1000 : 0);
}

/* A finished slice pushed; true if one is missing and could be started without waiting. */
static bool sound_low(void) {
    if (!sKeep || !zn_dsp_ready())
        return false;
    if (sSoundMade && !sSnd.ready_at)
        sSnd.ready_at = (uint32_t)TICKS_TO_US(get_ticks() - sTopTicks);
    sound_push();
    return sound_level() < kLevelLow + (sSliceOwed ? 534 : 0);
}

static void sound_extra(void) {
    uint64_t t = get_ticks();
    if (!sSnd.extra++)
        sSnd.extra_at = (uint32_t)TICKS_TO_US(t - sTopTicks);
    make_slice();
    sSoundMade = true;
    sExtraSlices++;
    sSliceOwed = false;
    sExtraUs += (uint32_t)TICKS_TO_US(get_ticks() - t);
}

/* Between a frame's steps, and inside the long ones (the builder's pulse). The rules above: the frame is late already, or
 * is expected to end in time with a slice, or the output would run dry before the frame's own slice is pushed
 * (sound_lasts, 4 ms over). */
static void sound_keep(void) {
    if (!sound_low())
        return;
    uint32_t t = (uint32_t)TICKS_TO_US(get_ticks() - sTopTicks);
    if (t > 15000 || (t < 5000 && sLastUs + sSliceUs + 500 < kRetraceUs) || !sound_lasts(128, kPushedUs))
        sound_extra();
}

/* In the paced loop's wait: a slice if the next retrace is far enough. */
static void sound_keep_idle(void) {
    if (sound_low() && ft_retrace_left_us() > sSliceUs + 700)
        sound_extra();
}

/* renderer=s64: the frame still being drawn; early=1 may show it from an interrupt (early.h). */
typedef struct {
    bool on;
    zn_early_t early;
    zn_fb_t fb;
} pending_t;

static void finish_pending(pending_t *p) {
    if (!p || !p->on)
        return;
    s64_backend_finish(&p->fb.shown);
    zn_early_finish(&p->early);
    p->on = false;
}

/* The builder's wait_drawn (a frame with mosaic lines): the previous frame's layers drawn at once. */
static void wait_drawn(void *ctx) {
    (void)ctx;
    s64_backend_wait_layers();
}

static int ram16(int a) {
    return (int16_t)(g_ram[a] | g_ram[a + 1] << 8);
}

/*
 * walk=1: what a walk looks like, a line a second. A digit a frame, how far the camera went in pixels and then how far
 * Link did ('+' over 9), and after the camera's digit an L if the loop lost a retrace on the frame before, an H if a
 * picture stayed on screen a retrace too long.
 */
static void walk_log(uint32_t top_vi) {
    enum { N = 60 };
    static char cam[N * 3 + 1], link[N + 1];
    static int n, at, was[4];
    static uint32_t vi_before, held_before;
    int now[4] = { ram16(0xE2), ram16(0xE8), ram16(0x22), ram16(0x20) }, d[2];
    for (int i = 0; i < 2; i++) {
        int x = abs((int16_t)(now[i * 2] - was[i * 2])), y = abs((int16_t)(now[i * 2 + 1] - was[i * 2 + 1]));
        d[i] = x > y ? x : y;
    }
    memcpy(was, now, sizeof(was));
    cam[at++] = d[0] > 9 ? '+' : '0' + d[0];
    link[n++] = d[1] > 9 ? '+' : '0' + d[1];
    uint32_t held_lit;
    ft_held(&held_lit);
    if (top_vi - vi_before > 1)
        cam[at++] = 'L';
    if (held_lit != held_before)
        cam[at++] = 'H';
    vi_before = top_vi;
    held_before = held_lit;
    if (n == N) {
        cam[at] = link[n] = 0;
        zn_log("WALK %d/%d area %02x room %03x cam %d,%d link %d,%d c %s l %s", g_ram[0x10], g_ram[0x11], g_ram[0x8A],
               g_ram[0xA0] | g_ram[0xA1] << 8, now[0], now[1], now[2], now[3], cam, link);
        n = at = 0;
    }
}

/* The screens the layers are drawn into, before the picture shown (sub: the sub screens): four of the SNES's size in one piece of
 * memory, or the wide view's two sub screens in the same (its picture is drawn in the framebuffer itself). */
static void screens_set(surface_t *sub, surface_t *pic) {
    enum { ONE = 256 * 224 * 2, WIDE = 320 * 240 * 2 };
    static uint8_t *mem;
    if (!mem) {
        mem = malloc_uncached_aligned(64, 4 * ONE);
        assertf(mem, "no memory for the screens");
    }
    _Static_assert(2 * WIDE <= 4 * ONE, "the wide view's screens fit");
    bool wide = zn_video_current() == ZN_VIDEO_WIDE;
    for (int i = 0; i < 2; i++) {
        sub[i] = wide ? surface_make_linear(mem + i * WIDE, FMT_RGBA16, 320, 240)
                      : surface_make_linear(mem + i * 2 * ONE, FMT_RGBA16, 256, 224);
        pic[i] = wide ? (surface_t){ 0 } : surface_make_linear(mem + (i * 2 + 1) * ONE, FMT_RGBA16, 256, 224);
    }
}

void zn_game_run(const zn_config_t *cfg) {
    g_sram_to_cart = cfg->replay == 0;              /* a recorded run (replay=N) writes no save */
    if (save_init(SNES_SAVE_BYTES) && save_read(g_zenv.sram)) {
        zn_say("save loaded (generation %lu)", (unsigned long)save_generation());
    } else {
        zn_say("no save in the cartridge yet");
    }
    so_init(kAudioHz);
    ft_audio_idle(so_idle);
    if (cfg->soundlevel > 0)
        sLevelMin = cfg->soundlevel;
    zn_say("sound at %d Hz, %d samples queued before a slice", so_rate(), sLevelMin);
    uint32_t flags = zn_render_flags(cfg);
    if (cfg->keys)
        script_load();
    zn_video_mode(cfg->replay == 0 ? opt_init(cfg->vmode) : cfg->vmode);
    bool s64 = !strcmp(cfg->renderer, "s64");
    s64_builder_t *builder = NULL;
    /* Two sets of screens, alternating by frame: with tail=overlap the RSP works on one frame's while the RDP draws
     * the next frame's layers into the other (backend.h). pic: "4:3 SNES", the picture before it is doubled. */
    surface_t sub[2] = { 0 }, pic[2] = { 0 };
    uint32_t set = 0;
    /* The frame being finished and the one just queued: their framebuffers stay put until they are shown. */
    pending_t slots[2] = { 0 };
    pending_t *pend = NULL;
    uint32_t paced = 0;             /* pace=1: the retrace the last frame started at */
    uint32_t trouble = 0;           /* frames whose draw list overflowed or had rows the builder cannot draw */
    if (s64) {
        s64_backend_init();
        builder = s64_builder_new(8192);
        builder->mosaic_old_path = !strcmp(cfg->path, "old");
        builder->incremental = 1;                  /* planes kept between frames: only changed cells decoded */
        cells_init();
        s64_planes_put_by(&builder->planes, cells_put, cells_wait);
        builder->overlap = 1;                      /* built while the previous frame is drawn */
        builder->wait_drawn = wait_drawn;
        builder->pulse = sound_keep;                /* the sound kept up through a load's build */
        builder->wait_ctx = NULL;
        s64_backend_set_tail((s64_tail_t)cfg->tail);
        s64_backend_set_pieces(cfg->pieces);
        screens_set(sub, pic);
        g_zn_draw_pixels = false;
        g_zn_capture = true;                        /* ZeldaDrawPpuFrame records each line's state */
        struct mallinfo mi = mallinfo();
        zn_say("shared renderer up, heap %lu KB", (unsigned long)(mi.uordblks / 1024));
    }
    zn_early_init(s64 && cfg->early);               /* before ft_init: its VI handler runs after frametime's */
    g_zelda_late_pad = cfg->latepad != 0;           /* the pad read at the next frame's start (zelda_rtl.h) */
    ft_init(s64 ? kSectionsS64 : kSections, s64 ? 6 : 5);
    if (s64 && cfg->trace > 0)
        ftr_init((uint32_t)cfg->tracefrom, (uint32_t)cfg->trace, zn_raw);
    if (cfg->replay > 0) {
        /* replay=N (tools/build-n64.sh --play N): the game itself, playing a reference replay's inputs at its pace with
         * nothing checked: its own late frames and sound gaps, on a run with doors and loads. */
        SaveLoadSlot(kSaveLoad_Replay, 256 + cfg->replay - 1);
        zn_say("the game plays replay %d, sound kept to real time: %s", cfg->replay, cfg->soundkeep ? "yes" : "no");
        heap_stats_t hs;
        sys_get_heap_stats(&hs);
        zn_say("heap free %d KB, %d of it in holes", hs.free / 1024, hs.fragmented / 1024);
    }
    uint32_t played = 0, all_late = 0, all_lost = 0, all_gaps = 0, all_dry = 0, all_frames = 0, lit_late = 0;
    so_silence(sLevelMin);                          /* the queue's level, started here: earlier it plays out */

    for (;;) {
        if (s64 && cfg->pace) {
            /* Start at a retrace, once the frame before the last one queued is shown and on screen (early=1 may
             * hold a drawn frame unshown: early_vi), the pad read right after: this frame's picture has the next two
             * retraces. A frame late on screen costs that retrace and no more. */
            while (ft_retraces() == paced || (pend ? zn_early_must_wait(pend->early.frame) : ft_shows_waiting() != 0)) {
                sound_keep_idle();
                if (builder)
                    zn_decode_ahead(builder);
            }
            paced = ft_retraces();
        }
        ft_frame_begin();
        sTopTicks = get_ticks();
        sExtraUs = 0;
        sSliceOwed = false;
        memset(&sSnd, 0, sizeof(sSnd));
        sSnd.top = s64 && cfg->soundafter ? sound_level() : 0;
        ft_mark(0);
        ftr_top();
        uint32_t top_vi = ft_retraces();
        uint32_t pad_read = ft_pad_read();
        int pad = read_pad();
        if (sWantMode >= 0) {
            finish_pending(pend);                   /* its framebuffer goes with the old mode */
            pend = NULL;
            zn_video_mode(sWantMode);
            if (s64)
                screens_set(sub, pic);
            sWantMode = -1;
        }
        if (cfg->replay)
            zn_wide_replay(cfg->widefar != 0);
        bool recorded = ZeldaRunFrame(pad);
        opt_frame();
        opt_rumble();
        ftr_cpu(FTR_LOGIC);
        ft_mark(1);
        bool after = s64 && cfg->soundafter;
        sKeep = after && cfg->pace && cfg->soundkeep;
        step_at(STEP_LOGIC);
        sound_keep();
        if (!after) {
            make_slice();                           /* the driver and the voices; the rest may run on, on the RSP */
            if (s64 && cfg->tail != S64_TAIL_NOW)
                s64_backend_tail();                 /* the last frame's tail behind this frame's sound */
        }
        ft_mark(2);
        zn_frame_view();
        ZeldaDrawPpuFrame((uint8 *)g_zn_pixels, 256 * 4, flags);
        ftr_cpu(FTR_PPU);
        step_at(STEP_PPU);
        sound_keep();
        if (s64) {
            ft_mark(4);
            zn_frame_rows();
            g_zn_frame.mid_frame_writes = 0;
            g_zn_frame.vram_same_pages = ~vw_take() & 0xFFFF;     /* video RAM pages not written since the last build */
            memcpy(g_zn_frame.vram_nmi_chunks, g_zn_vram_chunks, sizeof(g_zn_vram_chunks));  /* and the chunks
                                                                * written past the watch since (glue.c) */
            memset(g_zn_vram_chunks, 0, sizeof(g_zn_vram_chunks));
            ZeldaCaptureMemory(&g_zn_frame, g_zenv.ppu);
            s64_drawlist_t dl;
            s64_build_frame(builder, &g_zn_frame, &dl);  /* beside the previous frame's drawing */
            ftr_cpu(FTR_BUILT);
            step_at(STEP_BUILT);
            sLit = false;
            for (int c = 0; c < dl.nbands && !sLit; c++)
                sLit = dl.band[c].level > 0 && !s64_forced_blank(&g_zn_frame.line[dl.band[c].y0]);
            sound_keep();
            if (dl.overflow || dl.fallback_rows)
                trouble++;
            ft_mark(3);
            s64_backend_wait_layers();              /* the previous frame's layers, drawn meanwhile */
            ftr_cpu(FTR_WAITED);
            step_at(STEP_WAITED);
            ft_mark(4);
            s64_build_finish(builder);              /* the planes' cells left for after the wait */
            ftr_cpu(FTR_DECODED);
            step_at(STEP_DECODED);
            sound_keep();
            ft_mark(5);
            pending_t *p = pend == &slots[0] ? &slots[1] : &slots[0];
            zn_fb_begin(&p->fb);
            ftr_cpu(FTR_FB);
            zn_early_arm(&p->early, &p->fb, ft_pad_lit(pad_read, sLit), top_vi);  /* before the draw: its interrupt may come first */
            s64_backend_draw(&dl, g_zenv.ppu->cgram, p->fb.twice ? &pic[set & 1] : &p->fb.shown, &sub[set & 1],
                             p->fb.twice ? &p->fb.shown : NULL);
            set++;
            if (after) {
                /* soundafter=1: the frame's sound once its layers are handed over, and its own tail behind that
                 * sound (tail=late): the RSP on the sound while the RDP draws the layers, the colour math straight
                 * after. The samples are the same: the picture never touches the sound. The frame before's samples
                 * are collected and sent here, a pass later than made: waiting for them at the end of the pass that
                 * made them would hold it past the retrace. */
                ft_mark(1);
                step_at(STEP_DRAWN);
                bool busy = sound_busy();
                sSnd.own_level = sound_level();
                sSnd.own_whole = sound_whole();
                sSnd.own_at = sStep[STEP_DRAWN];
                sSnd.own = busy ? 2 : 1;
                if (busy && sound_wait())
                    busy = false;
                if (busy && sound_lasts(64, kPushedUs)) {
                    step_at(STEP_SOUND);
                    sSlicesLeft++;
                    sSliceOwed = true;
                    sSnd.own = 0;
                } else {
                    sound_slice();
                    step_at(STEP_SOUND);
                }
                if (cfg->tail != S64_TAIL_NOW)
                    s64_backend_tail();
            }
            ft_mark(3);
            finish_pending(pend);                   /* the previous frame: its colour math and doubling ran meanwhile */
            p->on = true;                           /* runs on: shown after the next frame is queued */
            pend = p;
            if (!after) {
                ft_mark(1);
                zn_dsp_collect();                   /* the frame's samples into their block */
                push_audio();
            }
        } else {
            ft_mark(3);
            zn_dsp_collect();
            push_audio();
            ft_mark(4);
            zn_show_rgb(g_zn_pixels, NULL, 0);
        }
        ftr_poll();
        ft_frame_end();
        sLastUs = (uint32_t)TICKS_TO_US(get_ticks() - sTopTicks) - sExtraUs;

        ft_report_t t;
        if (ft_report_ready(&t)) {
            ft_report_link(&t);
            all_frames += t.frames;
            all_late += t.late;
            all_lost += t.retraces - t.frames;
            all_gaps += t.ai_gaps;
            all_dry += t.ai_idle;
        }
        if (cfg->walk)
            walk_log(top_vi);
        if ((cfg->replay > 0 || cfg->walk) && played != 0xFFFFFFFFu) {
            played++;
            if (cfg->replay > 0 && (played == 600 || played == 900 || played == 1200))   /* the picture's mode switched and back, as a player may */
                sWantMode = played == 600 ? ZN_VIDEO_87 : played == 900 ? ZN_VIDEO_WIDE
                            : cfg->vmode > 0 ? cfg->vmode : ZN_VIDEO_43;
            if (played == 600 && g_zn_dsp_stack_met)
                zn_log("SOUND: the plan's stack meets its data in the cache, 0.5 ms a frame (dsp_glue.c, g_dsp)");
            static uint32_t vi_before;
            if (played > 1 && top_vi - vi_before > 1 && builder)    /* the frame before this one took more than a retrace */
                zn_log("LATE%s frame %lu (%lu lost): steps %lu %lu %lu %lu %lu %lu %lu, end %lu, slices %lu; sync %lu sprites %lu "
                       "bands %lu m7 %lu cells %lu", sWasLit ? "" : " black", (unsigned long)(played - 1), (unsigned long)(top_vi - vi_before - 1),
                       (unsigned long)sWas[0], (unsigned long)sWas[1], (unsigned long)sWas[2], (unsigned long)sWas[3],
                       (unsigned long)sWas[4], (unsigned long)sWas[5], (unsigned long)sWas[6], (unsigned long)sWas[7],
                       (unsigned long)sWas[8], (unsigned long)sWas[9], (unsigned long)sWas[10], (unsigned long)sWas[11],
                       (unsigned long)sWas[12], (unsigned long)sWas[13]);
            if (played > 1 && top_vi - vi_before > 1 && sWasLit)
                lit_late++;
            vi_before = top_vi;
            sWasLit = sLit;
            if (builder) {
                for (int i = 0; i < STEPS; i++)
                    sWas[i] = sStep[i];
                sWas[7] = sLastUs + sExtraUs;
                sWas[8] = sExtraUs;
                sWas[9] = builder->us_sync;
                sWas[10] = builder->us_sprites;
                sWas[11] = builder->us_bands;
                sWas[12] = builder->us_m7 + builder->us_m7p;
                sWas[13] = builder->cells;
            }
            if (sKeep && (sSnd.extra || sSnd.own != 1 || sSnd.own_whole < 600))
                zn_log("SND %lu: top %d extra %d at %lu ready %lu own %d at %lu to %lu level %d whole %d", (unsigned long)played,
                       sSnd.top, sSnd.extra, (unsigned long)sSnd.extra_at, (unsigned long)sSnd.ready_at, sSnd.own,
                       (unsigned long)sSnd.own_at, (unsigned long)sStep[STEP_SOUND], sSnd.own_level, sSnd.own_whole);
            static uint32_t held_before;
            uint32_t held_lit, held = ft_held(&held_lit);
            if (held_lit != held_before)                /* seen a frame or two after its cause */
                zn_log("HELD by frame %lu: a lit picture stayed up %lu retraces more", (unsigned long)played,
                       (unsigned long)(held_lit - held_before));
            held_before = held_lit;
            static uint32_t gaps_before;
            if (ft_ai_gaps() != gaps_before) {
                zn_log("GAP frame %lu (%lu begun): logic %lu ppu %lu built %lu waited %lu decoded %lu drawn %lu "
                       "sound %lu end %lu, extra slices' share %lu; level %d", (unsigned long)played,
                       (unsigned long)(ft_ai_gaps() - gaps_before), (unsigned long)sStep[0], (unsigned long)sStep[1],
                       (unsigned long)sStep[2], (unsigned long)sStep[3], (unsigned long)sStep[4], (unsigned long)sStep[5],
                       (unsigned long)sStep[6], (unsigned long)(sLastUs + sExtraUs),
                       (unsigned long)sExtraUs, sound_level());
                gaps_before = ft_ai_gaps();
            }
            if (cfg->replay > 0 && played % 600 == 0)
                zn_log_where(played - 1);
            bool end = (cfg->replay > 0 && !recorded) || (cfg->frames > 0 && played >= (uint32_t)cfg->frames);
            if (end || played % 1800 == 0)
                zn_log("%s replay %d: %lu frames, late %lu (%lu on a lit picture), retraces lost %lu, held %lu (%lu lit), sound gaps %lu (dry looks %lu), extra "
                       "slices %lu (own left out %lu), heap in use %lu KB", end ? "PLAYED" : "playing", cfg->replay, (unsigned long)all_frames,
                       (unsigned long)all_late, (unsigned long)lit_late, (unsigned long)all_lost, (unsigned long)held, (unsigned long)held_lit, (unsigned long)all_gaps, (unsigned long)all_dry,
                       (unsigned long)sExtraSlices, (unsigned long)sSlicesLeft, (unsigned long)(mallinfo().uordblks / 1024));
            if (end || played % 1800 == 0)
                zn_log("SOUND %lu: %ld us behind the picture, least queued at a push %d, pushes below 5 ms %lu, 10 ms %lu, 20 ms %lu, "
                       "40 ms %lu; blinks %lu", (unsigned long)all_frames, (long)(sBehindN ? sBehind / (int64_t)sBehindN : 0), sLeast,
                       (unsigned long)sBelow[0], (unsigned long)sBelow[1], (unsigned long)sBelow[2], (unsigned long)sBelow[3],
                       (unsigned long)so_blinks);
            if (end)
                played = 0xFFFFFFFFu;
        }
        uint32_t arg;
        int letter = link_service(&arg);
        if (letter == 'x') {
            link_printf("B game: %s path, renderer %s, saves written %lu (failed %lu), save generation %lu, display "
                        "mode %d, frames with draw-list trouble %lu, extra sound slices %lu", cfg->path, cfg->renderer,
                        (unsigned long)g_sram_writes, (unsigned long)g_sram_write_failures,
                        (unsigned long)save_generation(), zn_video_current(), (unsigned long)trouble,
                        (unsigned long)sExtraSlices);
        } else if (letter == 'v') {
            sWantMode = (int)arg;
        } else if (letter == 'w') {
            g_zn_wide_exact = (int)arg;
        }
        link_send();
    }
}
