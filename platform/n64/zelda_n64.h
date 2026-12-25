/*
 * The console program for A Link to the Past: this game's glue on snes64/n64.
 *
 *   main.c    boot: link, payload (mounted as rom:/), assets, engine; then the game or the replay test
 *   game.c    the game loop: pad, ZeldaRunFrame, reference renderer, sound, saves to cartridge SRAM
 *   replay.c  the replay test: one reference replay, every frame's hashes checked against the golden ones
 *   video.c   the 256x224 picture into a 256x240 framebuffer, stretched by the VI as a SNES stretches it
 *   glue.c    what zelda3's main.c and config.c give the game, and the link-time wraps
 *
 * The payload (tools/build-n64.sh) is a DragonFS image: zelda3_assets.dat, payload.cfg, and for a replay test the
 * replay file under saves/ref/ and the golden hashes (golden.bin, tools/pack_golden.py).
 */
#ifndef PLATFORM_N64_ZELDA_N64_H
#define PLATFORM_N64_ZELDA_N64_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <surface.h>

/* payload.cfg, "key=value" lines */
typedef struct {
    char mode[64];          /* "game" or "replay" */
    int replay;             /* 1-13; with mode=game: the game plays it, unchecked (0: the pad) */
    char path[64];          /* "new" (whole-line) or "old" (per-pixel): the reference renderer's two paths */
    int frames;             /* replay: stop after this many frames (0: all) */
    int show;               /* replay: show every n-th frame (0: never, 1: all) */
    int check;              /* replay: check state and pictures every n-th frame (sound and brightness: every frame) */
    char renderer[16];      /* "ref": zelda3's reference renderer; "s64": the shared renderer (snes64/render + n64) */
    char dsp[16];           /* "s64" (default): the shared DSP (snes64/audio, platform/dsp_glue.c); "job": the same,
                             * the frame as one job; "split": the job in two halves; "plan": the voices' half
                             * planned, its arithmetic by the C model; "rsp": the second half on the RSP; "rspv": the
                             * plan's arithmetic and the second half on the RSP; "ref": zelda3's */
    int dspwait;            /* dsp=rsp: 1 makes the CPU wait for the RSP's half at once (stage A); 0 (default): it
                             * runs on while the picture is made (dsp_glue.c, zn_dsp_collect) */
    int hashlines;          /* replay: send every frame's hashes as "@H" lines */
    int timing;             /* replay, s64, drawall, pace: a checked frame's state and picture copied, hashed in the
                             * paced loop's idle time (replay.c); 0 default */
    uint32_t assets_crc;    /* CRC-32 of zelda3_assets.dat */
    int vmode;              /* the display mode to start in (video.c); -1 not given: the options' (4:3 N64 unless changed),
                             * the replay test's 0; a replay test with renderer=s64 may take the others */
    int vramcheck;          /* replay, s64: compare all of video RAM anyway, and fail on a change the watch missed */
    int drawall;            /* replay, s64: draw every frame as the game does (checking every `check`th) */
    int drawfrom;           /* replay: draw and check only from this frame on (sound and brightness every frame) */
    int tail;               /* s64, the order of a frame's tail (backend.h s64_tail_t): 0 tail=now, 1 tail=late (default),
                             * 2 tail=overlap (the RSP's passes behind the next frame's layers, two sets of screens) */
    int pace;               /* s64: 1 (default) each frame starts at a retrace with no frame waiting to go up; 0: the loop
                             * runs on and waits where the display has no framebuffer free, after the pad was read */
    int keys;               /* the game, for tests: rom:/keys.txt played instead of the pad (game.c, script_pad) */
    int soundlevel;         /* the game: samples queued when a frame's slice is made (game.c); 0: the default */
    int pieces;             /* s64: colour math and the RDP's doubling in pieces of 32 lines (backend.h); 1 default */
    int latepad;            /* the pad read late (engine zelda_rtl.h: one frame less from a press to its answer); 1 default */
    int widefar;            /* the wide view, a recorded run: 1 (default) enemies wake 64 pixels sooner, as in play; 0: where
                             * they woke when it was recorded, so the inputs keep fitting the game to the end */
    int soundafter;         /* s64: a frame's sound after its layers are handed over, its tail behind it (game.c); 1 default */
    int soundkeep;          /* s64, the game: the slices of sound a slow frame missed made as well (game.c); 1 default */
    int early;              /* s64: a frame shown from the interrupt that says it is drawn (early.h); 1 default */
    int trace, tracefrom;
    int walk;               /* s64, the game: log each frame's movement and what was late (game.c, walk_log) */
    int sndlog;             /* replay: from this frame on (0: off), each frame's ZeldaRenderAudio and collect, us ("@S") */
    int spikes;             /* replay, s64: log each drawn frame whose CPU work passes this many us ("@K" lines) */   /* s64: trace this many frames from frame tracefrom (frametrace.h), dumped over the link */
} zn_config_t;

/* A line on the boot screen, on the link ("@B ...") and, in ares, on the IS-Viewer. */
void zn_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* A line on the link ("@B ...") and, in ares, on the IS-Viewer; not on the screen. */
void zn_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* A line to the link and the IS-Viewer (ares), not to the screen's log: bulk output (frametrace's dump). */
void zn_raw(const char *line);
/* An error screen that stays (the link still answers, so the PC can send the console back to the menu). */
void zn_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

uint32_t zn_render_flags(const zn_config_t *cfg);

/* glue.c */
bool zn_index_assets(const uint8_t *data, size_t length);
extern bool g_sram_to_cart;         /* false during a replay test: the game's saves are only counted */
extern uint32_t g_sram_writes, g_sram_write_failures;
extern bool g_zn_draw_pixels;      /* false: ppu_runLine is skipped (replay.c's sampling) */
/* renderer=s64: ppu_runLine records each line's state here instead of drawing (glue.c) */
#include "../snes64/render/ppu_state.h"
extern bool g_zn_capture;
extern uint64_t g_zn_vram_chunks[8];    /* glue.c: video RAM's 64-word chunks written by the NMI's uploads */
extern uint64_t g_zn_ticks_capline;     /* clock ticks in the line captures */
extern uint32_t g_zn_capline_copies, g_zn_capline_m7, g_zn_capline_win, g_zn_capline_lines;  /* lines copied from
                       * the line above (of them, the mode 7 matrix, the window positions read again), of all captured */
extern bool g_zn_vramwatch;        /* glue.c: the PPU's video RAM in the write watch (payload.cfg vramwatch, default on) */
extern uint64_t g_zn_ticks_spc, g_zn_ticks_dsp, g_zn_ticks_out;   /* glue.c: the sound's time by step */
extern s64_frame_t g_zn_frame;
/* glue.c: module, submodule, room or area, Link's place, to compare with the PC's (WIDE_LOG, harness.c): is a recording
 * still in step? */
void zn_log_where(uint32_t frame);
/* glue.c: the wide view (platform/wide_view.h; ZN_VIDEO_WIDE), around ZeldaDrawPpuFrame when renderer=s64. zn_wide_set: on or
 * off, as the display mode changes. zn_frame_view: before every frame's drawing. zn_frame_rows: after a captured one, its rows
 * and view. zn_wide_features: the engine's switches it needs; zn_wide_replay: set for a recording's next frame, which has its
 * own (far: widefar, above). */
void zn_wide_set(bool on);
void zn_wide_replay(bool far);
uint32_t zn_wide_features(void);
void zn_frame_view(void);
void zn_frame_rows(void);

/* video.c: the framebuffer is 256x240; the game's 224 lines are rows 8-231, as on a SNES. */
void zn_video_init(void);
/* video.c: display modes. 0 is the plain picture (replay tests); the game offers the others. zn_video_mode takes any of
 * them (an unknown number gives ZN_VIDEO_43). */
#define ZN_VIDEO_MODES 4
#define ZN_VIDEO_43 1       /* "4:3 SNES": the SNES's width on a TV, sharp-bilinear */
#define ZN_VIDEO_87 2       /* "8:7 SNES": square pixels, each exactly 2 dots by 1 line */
#define ZN_VIDEO_WIDE 3     /* the same pixels over the whole 4:3 screen: 320 x 240 of the world (platform/wide_view.h); the game's default */
void zn_video_mode(int m);
int zn_video_current(void);
extern volatile int g_zn_wide_exact;     /* the wide view without its seam (video.c, wide_vblank); 0 to compare */
/* Show the renderer's 0x00RRGGBB pixels, cut to 5 bits a channel, with optional text lines over it. */
void zn_show_rgb(const uint32_t *pixels, const char *const *lines, int nlines);
/* The same from 15-bit values (R | G<<5 | B<<10), as the replay test already has them. */
void zn_show_15(const uint16_t *pix15, const char *const *lines, int nlines);
/* Text only, on black (boot and error screens). */
void zn_show_text(const char *const *lines, int nlines);
/* The shared renderer's frames (game.c, replay.c): a framebuffer from the display, its borders cleared, and shown,
 * the picture's 224 rows in it: 256 wide, or 512 (twice) where the mode doubles every pixel ("4:3 SNES"); all of it in the
 * wide view. */
typedef struct {
    surface_t *fb;
    surface_t shown;
    bool twice;
} zn_fb_t;
void zn_fb_begin(zn_fb_t *f);
/* Show it, once drawn (s64_backend_finish). */
void zn_fb_show(zn_fb_t *f);
/* Show f from an interrupt (game.c's early=1). pad_read is the frame's pad time (frametime.h), frame its backend number
 * (frametrace.h); in_vi: from a VI handler, just before libdragon's puts it up. */
void zn_fb_show_now(zn_fb_t *f, uint32_t pad_read, uint32_t frame, bool in_vi);

/* In the paced loop's wait for a retrace: some cells the next frames may show decoded ahead (s64_planes_idle), while there
 * is time and nothing is being drawn. */
#include "../snes64/render/builder.h"
void zn_decode_ahead(s64_builder_t *b);

/* game.c, replay.c */
void zn_game_run(const zn_config_t *cfg) __attribute__((noreturn));
void zn_replay_run(const zn_config_t *cfg) __attribute__((noreturn));

/* Shared frame buffers of the reference renderer and the sound. */
extern uint32_t *g_zn_pixels;     /* 256 x 224, NULL with renderer=s64 (main.c) */
extern int16_t g_zn_audio[(534 + 2) * 2];

#endif
