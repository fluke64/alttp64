/*
 * Boot of the console program (see zelda_n64.h): the link, the payload mounted as rom:/, the assets, the engine,
 * then the game or the replay test as payload.cfg says.
 */
#include <libdragon.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/zelda_rtl.h"
#include "src/util.h"
#include "snes/ppu.h"

#include "link.h"
#include "payload.h"
#include "vramwatch.h"
#include "dsp_glue.h"
#include "dsppost.h"
#include "dspvoices.h"
#include "zelda_n64.h"

#ifndef BUILD_STAMP
#define BUILD_STAMP 0u
#endif

#define PAYLOAD_KIND "zelda3"
#define PAYLOAD_VERSION 1

extern uint32 g_wanted_zelda_features;

uint32_t *g_zn_pixels;           /* the reference renderer's picture: allocated only when it draws (renderer=ref) */
int16_t g_zn_audio[(534 + 2) * 2] __attribute__((aligned(16)));    /* a frame's 534, and room for one repeated (game.c) */

static bool sIsViewer;

#define LOG_LINES 21
static char sLog[LOG_LINES][40];
static const char *sLogPtr[LOG_LINES];
static int sLogN;

static void log_line(const char *line) {
    link_printf("B %s", line);
    if (sIsViewer) {
        debugf("%s\n", line);
    }
    if (sLogN == LOG_LINES) {
        memmove(sLog[0], sLog[1], sizeof(sLog[0]) * (LOG_LINES - 1));
        sLogN--;
    }
    size_t n = strlen(line);                    /* the screen line is cut to fit; the link keeps it whole */
    if (n > sizeof(sLog[0]) - 1) {
        n = sizeof(sLog[0]) - 1;
    }
    memcpy(sLog[sLogN], line, n);
    sLog[sLogN++][n] = 0;
}

void zn_raw(const char *line) {
    link_printf("%s", line);
    if (sIsViewer) {
        debugf("%s\n", line);
    }
}

void zn_say(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    log_line(line);
    link_flush();
}

void zn_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    link_printf("B %s", line);
    if (sIsViewer) {
        debugf("%s\n", line);
    }
}

static void show_log(void) {
    for (int i = 0; i < sLogN; i++) {
        sLogPtr[i] = sLog[i];
    }
    zn_show_text(sLogPtr, sLogN);
}

void zn_fatal(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    log_line("STOPPED:");
    log_line(line);
    link_flush();
    for (;;) {
        show_log();
        uint32_t arg;
        if (link_service(&arg) == 'x') {
            link_printf("B STOPPED: %s", line);
        }
        link_flush();
    }
}

uint32_t zn_render_flags(const zn_config_t *cfg) {
    return strcmp(cfg->path, "old") == 0 ? 0 : kPpuRenderFlags_NewRenderer;
}

/* payload.cfg: "key=value" lines; unknown keys are refused, so a typo in a test run is not silently ignored. */
static void read_config(zn_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    strcpy(cfg->mode, "game");
    strcpy(cfg->path, "new");
    cfg->show = 1;
    cfg->check = 1;
    strcpy(cfg->renderer, "ref");
    /* The defaults: tail=late, the paced loop with the early show, the sound after the hand-over, the tail in pieces,
     * the pad read late: two frames from a press to its answer. */
    cfg->tail = 1;
    cfg->pace = 1;
    cfg->early = 1;
    cfg->soundafter = 1;
    cfg->pieces = 1;
    cfg->soundkeep = 1;
    cfg->latepad = 1;
    cfg->widefar = 1;
    strcpy(cfg->dsp, "rspv");       /* the default: the voices and echo on the RSP */
    cfg->vmode = -1;                /* not given: the game starts in the options' mode, a recorded one in ZN_VIDEO_43, the replay test in 0 */
    FILE *f = fopen("rom:/payload.cfg", "r");
    if (!f) {
        zn_fatal("the game data has no payload.cfg");
    }
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[32], val[64];
        if (line[0] == '#' || line[0] == '\n' || sscanf(line, "%31[^=]=%63s", key, val) != 2) {
            continue;
        }
        if (!strcmp(key, "mode")) snprintf(cfg->mode, sizeof(cfg->mode), "%s", val);
        else if (!strcmp(key, "path")) snprintf(cfg->path, sizeof(cfg->path), "%s", val);
        else if (!strcmp(key, "replay")) cfg->replay = atoi(val);
        else if (!strcmp(key, "frames")) cfg->frames = atoi(val);
        else if (!strcmp(key, "show")) cfg->show = atoi(val);
        else if (!strcmp(key, "hashlines")) cfg->hashlines = atoi(val);
        else if (!strcmp(key, "timing")) cfg->timing = atoi(val);
        else if (!strcmp(key, "check")) cfg->check = atoi(val);
        else if (!strcmp(key, "renderer")) snprintf(cfg->renderer, sizeof(cfg->renderer), "%.15s", val);
        else if (!strcmp(key, "dsp")) snprintf(cfg->dsp, sizeof(cfg->dsp), "%.15s", val);
        else if (!strcmp(key, "dspwait")) cfg->dspwait = atoi(val);
        else if (!strcmp(key, "assets_crc")) cfg->assets_crc = strtoul(val, NULL, 16);
        else if (!strcmp(key, "vmode")) cfg->vmode = atoi(val);
        else if (!strcmp(key, "vramcheck")) cfg->vramcheck = atoi(val);
        else if (!strcmp(key, "drawall")) cfg->drawall = atoi(val);
        else if (!strcmp(key, "drawfrom")) cfg->drawfrom = atoi(val);
        else if (!strcmp(key, "pace")) cfg->pace = atoi(val);
        else if (!strcmp(key, "trace")) cfg->trace = atoi(val);
        else if (!strcmp(key, "early")) cfg->early = atoi(val);
        else if (!strcmp(key, "soundafter")) cfg->soundafter = atoi(val);
        else if (!strcmp(key, "keys")) cfg->keys = atoi(val);
        else if (!strcmp(key, "soundkeep")) cfg->soundkeep = atoi(val);
        else if (!strcmp(key, "pieces")) cfg->pieces = atoi(val);
        else if (!strcmp(key, "soundlevel")) cfg->soundlevel = atoi(val);
        else if (!strcmp(key, "latepad")) cfg->latepad = atoi(val);
        else if (!strcmp(key, "widefar")) cfg->widefar = atoi(val);
        else if (!strcmp(key, "tracefrom")) cfg->tracefrom = atoi(val);
        else if (!strcmp(key, "walk")) cfg->walk = atoi(val);
        else if (!strcmp(key, "spikes")) cfg->spikes = atoi(val);
        else if (!strcmp(key, "sndlog")) cfg->sndlog = atoi(val);
        else if (!strcmp(key, "tail")) {
            if (strcmp(val, "now") && strcmp(val, "late") && strcmp(val, "overlap"))
                zn_fatal("payload.cfg: tail must be now, late or overlap, not %s", val);
            cfg->tail = !strcmp(val, "late") ? 1 : !strcmp(val, "overlap") ? 2 : 0;
        }
        else if (!strcmp(key, "vramwatch")) {     /* 0: plain malloc; 2: the watch's allocation, unwatched */
            g_zn_vramwatch = atoi(val) != 0;
            vw_no_tlb = atoi(val) == 2;
        }
        else zn_fatal("payload.cfg: unknown key %s", key);
    }
    fclose(f);
    if (!strcmp(cfg->renderer, "ref")) {
        /* 229 KB the shared renderer never writes (g_zn_draw_pixels stays false with it): heap for its screens. */
        g_zn_pixels = memalign(16, 256 * 224 * sizeof(uint32_t));
        if (g_zn_pixels == NULL)
            zn_fatal("no memory for the reference renderer's picture");
    }
    if (strcmp(cfg->renderer, "ref") && strcmp(cfg->renderer, "s64")) {
        zn_fatal("payload.cfg: renderer must be ref or s64, not %s", cfg->renderer);
    }
    if (strcmp(cfg->path, "new") && strcmp(cfg->path, "old")) {
        zn_fatal("payload.cfg: path must be new or old, not %s", cfg->path);
    }
    if (strcmp(cfg->dsp, "ref") && strcmp(cfg->dsp, "s64") && strcmp(cfg->dsp, "job") && strcmp(cfg->dsp, "split") &&
        strcmp(cfg->dsp, "plan") && strcmp(cfg->dsp, "rsp") && strcmp(cfg->dsp, "rspv")) {
        zn_fatal("payload.cfg: dsp must be ref, s64, job, split, plan, rsp or rspv, not %s", cfg->dsp);
    }
    /* Before ZeldaInitialize: the sound driver resets its DSP there. */
    g_zn_s64dsp = strcmp(cfg->dsp, "ref") != 0;
    g_zn_dsprspv = !strcmp(cfg->dsp, "rspv");
    g_zn_dsprsp = !strcmp(cfg->dsp, "rsp") || g_zn_dsprspv;
    g_zn_dspplan = !strcmp(cfg->dsp, "plan") || g_zn_dsprspv;
    g_zn_dspsplit = !strcmp(cfg->dsp, "split") || g_zn_dsprsp || g_zn_dspplan;
    g_zn_dspasync = g_zn_dsprsp && !cfg->dspwait;
    if (g_zn_dsprsp)
        dsppost_init();
    if (g_zn_dsprspv)
        dspvoices_init();
    g_zn_dspjob = !strcmp(cfg->dsp, "job") || g_zn_dspsplit;
}

int main(void) {
    zn_video_init();
    joypad_init();
    link_init(BUILD_STAMP, "zelda3");
    if (gLinkCart == 0) {
        debug_init_isviewer();      /* ares: the boot lines go to its standard output */
        sIsViewer = true;
    }
    zn_say("zelda3 build %lu", (unsigned long)BUILD_STAMP);
    zn_say("%s, RAM %lu KB", gLinkCart ? "USB link up" : "no USB link", (unsigned long)(get_memory_size() / 1024));
    show_log();

    payload_info_t p;
    int rc = payload_find(PAYLOAD_KIND, &p);
    if (rc == PAYLOAD_MISSING) {
        /* The engine ROM alone: how to make the whole file (web/, or tools/make_cartridge.py). Screen lines hold 39
         * characters. */
        log_line("This is the engine without the game.");
        log_line("Make the N64 file from your own ROM:");
        log_line("open alttp64_builder.html on a computer");
        log_line("and drop the ROM on it.");
    }
    if (rc != PAYLOAD_OK) {
        zn_fatal("%s", payload_error(rc));
    }
    if (p.kind_version != PAYLOAD_VERSION) {
        zn_fatal("game data version %lu, this build reads %d", (unsigned long)p.kind_version, PAYLOAD_VERSION);
    }
    if ((rc = payload_mount(&p)) != PAYLOAD_OK) {
        zn_fatal("%s", payload_error(rc));
    }
    zn_config_t cfg;
    read_config(&cfg);
    zn_say("payload %lu KB, mode %s, DSP %s%s", (unsigned long)(p.bytes / 1024), cfg.mode, cfg.dsp,
           g_zn_dsprsp ? (g_zn_dspasync ? " (runs on)" : " (waited for)") : "");

    uint64_t t0 = get_ticks();
    size_t length = 0;
    uint8 *assets = ReadWholeFile("rom:/zelda3_assets.dat", &length);
    if (!assets) {
        zn_fatal("the game data has no zelda3_assets.dat");
    }
    uint64_t t1 = get_ticks();
    uint32_t crc = payload_crc32(0, assets, length);
    uint64_t t2 = get_ticks();
    if (crc != cfg.assets_crc) {
        zn_fatal("zelda3_assets.dat is damaged: crc %08lx, expected %08lx", (unsigned long)crc,
                 (unsigned long)cfg.assets_crc);
    }
    if (!zn_index_assets(assets, length)) {
        zn_fatal("zelda3_assets.dat is not the version this build reads");
    }
    zn_say("assets %u KB: read %lu ms, crc %lu ms", (unsigned)(length / 1024),
           (unsigned long)TICKS_TO_MS(t1 - t0), (unsigned long)TICKS_TO_MS(t2 - t1));

    ZeldaInitialize();
    if (vw_plain(g_zenv.vram) != (void *)g_zenv.vram) {
        /* The NMI's uploads past the write watch, their chunks listed for the sync (zelda_rtl.h, glue.c): the watch
         * then traps only the game's other stores to video RAM. */
        g_zenv.vram_nmi = vw_plain(g_zenv.vram);
        g_zenv.vram_chunks = g_zn_vram_chunks;
    }
    g_zenv.ppu->extraLeftRight = 0;
    ZeldaSetLanguage(NULL);
    g_wanted_zelda_features = 0;
    struct mallinfo mi = mallinfo();
    zn_say("engine up, heap %lu KB in use", (unsigned long)(mi.uordblks / 1024));
    show_log();

    if (!strcmp(cfg.mode, "replay")) {
        zn_replay_run(&cfg);
    }
    if (!strcmp(cfg.mode, "game")) {
        zn_game_run(&cfg);
    }
    zn_fatal("payload.cfg: mode must be game or replay, not %s", cfg.mode);
}
