/*
 * What zelda3's src/main.c and src/config.c give the game, for the console, plus the link-time wraps that keep engine/
 * free of N64 code:
 *
 *   fopen            the engine opens "saves/ref/<chapter>.sav" (SaveLoadSlot) by relative path; libdragon only
 *                    serves paths under a mounted prefix, so "saves/..." is read from the payload as
 *                    "rom:/saves/...". Writes there are refused (the payload is read-only).
 *   ZeldaWriteSram   the game's own "save the file" calls go to the cartridge SRAM (snes64/n64/save.c), or are
 *                    only counted while a replay test runs, so a test never touches the player's save.
 */
#include <libdragon.h>
#include "xprof.h"
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "src/zelda_rtl.h"
#include "src/assets.h"
#include "src/config.h"
#include "src/util.h"
#include "snes/ppu.h"
#include "snes/dsp.h"
#include "src/spc_player.h"
#include "third_party/opus-1.3.1-stripped/opus.h"  /* the stand-in in platform/host/shim */

#include "save.h"
#include "ppu_capture.h"
#include "../snes64/render/port.h"
#include "vramwatch.h"
#include "frametime.h"
#include "backend.h"
#include "../wide_view.h"
#include "src/features.h"
#include "src/sprite.h"
#include "zelda_n64.h"

Config g_config;  /* all zero: no MSU, no features, default language */
const uint8 *g_asset_ptrs[kNumberOfAssets];
uint32 g_asset_sizes[kNumberOfAssets];

bool g_sram_to_cart = true;
uint32_t g_sram_writes;
uint32_t g_sram_write_failures;

void NORETURN Die(const char *error) {
  zn_fatal("%s", error);
}

void ZeldaApuLock() {}
void ZeldaApuUnlock() {}

MemBlk FindInAssetArray(int asset, int idx) {
  return FindIndexInMemblk((MemBlk) { g_asset_ptrs[asset], g_asset_sizes[asset] }, idx);
}

/* MSU-1 is never enabled, so the opus decoder is never reached. */
OpusDecoder *opus_decoder_create(int32_t Fs, int channels, int *error) { Die("opus_decoder_create: MSU is off"); return NULL; }
int opus_decode(OpusDecoder *st, const unsigned char *data, int32_t len, int16_t *pcm, int frame_size, int decode_fec) { Die("opus_decode"); return 0; }
int opus_decoder_ctl(OpusDecoder *st, int request, ...) { Die("opus_decoder_ctl"); return 0; }
void opus_decoder_destroy(OpusDecoder *st) {}

/* src/zelda_cpu_infra.c (the emulator cross-check) is not built; snes/cpu.c still names its one callback. */
void HookedFunctionRts(int is_long) {
  (void)is_long;
  Die("HookedFunctionRts: the emulated CPU ran, but the emulator cross-check is not built in");
}

static uint32 ReadLE32(const uint8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32)p[3] << 24; }

/* The same checks and layout as LoadAssets in src/main.c (and the PC harness), without the BPS fallback. */
bool zn_index_assets(const uint8 *data, size_t length) {
  static const char kAssetsSig[] = { kAssets_Sig };
  if (length < 16 + 32 + 32 + 8 + kNumberOfAssets * 4 || memcmp(data, kAssetsSig, 48) != 0 ||
      ReadLE32(data + 80) != kNumberOfAssets)
    return false;
  uint32 offset = 88 + kNumberOfAssets * 4 + ReadLE32(data + 84);
  for (size_t i = 0; i < kNumberOfAssets; i++) {
    uint32 size = ReadLE32(data + 88 + i * 4);
    offset = (offset + 3) & ~3;
    if ((uint64)offset + size > length)
      return false;
    g_asset_sizes[i] = size;
    g_asset_ptrs[i] = data + offset;
    offset += size;
  }
  return true;
}

/* ---- link-time wraps (platform/n64/Makefile: --wrap) ---- */

FILE *__real_fopen(const char *path, const char *mode);

FILE *__wrap_fopen(const char *path, const char *mode) {
  if (path && strncmp(path, "saves/", 6) == 0) {
    if (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+')) {
      errno = EROFS;
      return NULL;
    }
    char full[256];
    snprintf(full, sizeof(full), "rom:/%s", path);
    return __real_fopen(full, mode);
  }
  return __real_fopen(path, mode);
}

void __wrap_ZeldaWriteSram(void) {
  g_sram_writes++;
  if (g_sram_to_cart && save_write(g_zenv.sram) != 0)
    g_sram_write_failures++;
}

/* The replay test's sampling (replay.c): on frames it does not check, the renderer's per-line pixel work is skipped.
 * ZeldaDrawPpuFrame still runs its HDMA and line-128 interrupt around it. */
bool g_zn_draw_pixels = true;
/* The shared renderer (renderer=s64): each line's state is taken for the frame builder instead of drawn. */
bool g_zn_capture;
s64_frame_t g_zn_frame;
void __real_ppu_runLine(Ppu *ppu, int line);

uint64_t g_zn_ticks_capline;    /* clock ticks in the line captures (the replay test's report) */
uint32_t g_zn_capline_copies;   /* lines copied from the line above (of them, with the mode 7 matrix or the window */
uint32_t g_zn_capline_m7;       /* positions read again), and lines in all */
uint32_t g_zn_capline_win;
uint32_t g_zn_capline_lines;

/* What a register write changes of what ZeldaCaptureLine reads (ppu_write, engine/snes/ppu.c): nothing (OAM, video
 * RAM and CGRAM addresses and data, read-only registers), only the mode 7 matrix's first six (M7A-M7Y; their latch
 * is not read), only the window positions (WH0-WH3: the spotlight, a write or two a line), or anything else. */
enum { W_NONE = 0, W_M7 = 1, W_WIN = 2, W_ALL = 4, W_HOFS = 8 /* BG1HOFS-BG4HOFS: only the horizontal scrolls */ };
/* Read or written at every register write, so pinned in the 8 KB direct-mapped data cache: an 8 KB-aligned block,
 * the state at index ZN_HOT_AT. Placed by the link, it would move with every change of code size, and can meet g_ram's
 * direct page (0.94 ms more a frame on the console). 0x1E00: clear of g_ram's direct page (0x000), the PPU's registers
 * (from 0xA90) and the HDMA's tables (0x1B00). */
#define ZN_HOT_AT 0x1E00
static struct {
  uint8_t pad[ZN_HOT_AT];
  uint8_t written;                  /* what was written since the last line was captured */
  uint8_t pad2[15];
  uint8_t kind[256];                /* by register: what a write changes of what ZeldaCaptureLine reads */
} sHot __attribute__((aligned(8192))) = {
  .written = W_ALL,
  .kind = { [0x00] = W_ALL, [0x01] = W_ALL, [0x05 ... 0x14] = W_ALL, [0x1a] = W_ALL,
            [0x1b ... 0x20] = W_M7, [0x23 ... 0x25] = W_ALL, [0x26 ... 0x29] = W_WIN, [0x2a ... 0x33] = W_ALL },
};
#define sWritten (sHot.written)
#define kWriteKind (sHot.kind)

void __real_ppu_write(Ppu *ppu, uint8_t adr, uint8_t val);

/* Video RAM's 64-word chunks the NMI's uploads wrote since the last frame built (engine/src/nmi.c, zelda_rtl.h's
 * vram_chunks). They store through the unwatched view (vw_plain, main.c), so the watch traps only the game's other
 * stores, and the sync compares just these chunks instead of whole 4 KB pages. Taken with vw_take into the frame. */
uint64_t g_zn_vram_chunks[8];

void __wrap_ppu_write(Ppu *ppu, uint8_t adr, uint8_t val) {
  if ((uint8_t)(adr - 0x26) < 4) {
    /* WH0-WH3, as ppu_write stores them. With the window's HDMA on, the game writes two on every line, on most scenes
     * the same two all the way down: a write that changes nothing leaves the line the same as the one above. */
    _Static_assert(offsetof(Ppu, window1right) == offsetof(Ppu, window1left) + 1 &&
                   offsetof(Ppu, window2left) == offsetof(Ppu, window1left) + 2 &&
                   offsetof(Ppu, window2right) == offsetof(Ppu, window1left) + 3 &&
                   sizeof(ppu->window1left) == 1, "the window positions in the registers' order");
    uint8_t *w = &ppu->window1left + (adr - 0x26);
    if (*w != val) {
      *w = val;
      sWritten |= W_WIN;
    }
    return;
  }
  if (adr >= 0x0d && adr <= 0x13 && (adr & 1)) {
    /* BG1HOFS-BG4HOFS, as ppu_write stores them. Some rooms write BG1's and BG2's on every line, two writes each, all to
     * the same scroll (900 writes in some frames, one scroll): the capture compares the scrolls it ends with. */
    if (adr == 0x0d) {
      ppu->m7matrix[6] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
    }
    ppu->bgLayer[(adr - 0xd) / 2].hScroll = ((val << 8) | (ppu->scrollPrev & 0xf8) | (ppu->scrollPrev2 & 0x7)) & 0x3ff;
    ppu->scrollPrev = val;
    ppu->scrollPrev2 = val;
    sWritten |= W_HOFS;
    return;
  }
  sWritten |= kWriteKind[adr];
  __real_ppu_write(ppu, adr, val);
}

/* The wide view's rows (wide_view.h): line 1 goes to row view.oy, and the layers' scrolls are counted from the picture's
 * corner; else as below. */
static const zn_wide_t *sWide;      /* the frame's view; NULL: the SNES's picture */

static void capture_wide(Ppu *ppu, int line) {
  uint32_t t0 = C0_COUNT();
  int row = sWide->view.oy + line - 1, ox = sWide->view.ox;
  s64_line_t *out = &g_zn_frame.line[row];
  s64_claim(out, sizeof(*out));
  uint16_t h[4] = { 0 };
  if (sWritten & W_HOFS) {
    for (int i = 0; i < 4; i++)
      h[i] = (uint16_t)((ppu->bgLayer[i].hScroll - (i == 2 ? kWideX : ox)) & 0x3ff);
    const s64_line_t *up = out - 1;
    if (line > 1 && up->bg[0].hofs == h[0] && up->bg[1].hofs == h[1] && up->bg[2].hofs == h[2] && up->bg[3].hofs == h[3] &&
        up->m7hofs == (uint16_t)ppu->m7matrix[6])
      sWritten &= (uint8_t)~W_HOFS;
  }
  g_zn_frame.same[row] =
      line == 1 || (sWritten & (W_ALL | W_WIN)) ? 0
      : (sWritten & W_HOFS)                     ? (sWritten & W_M7 ? 0 : S64_SAME_BUT_HOFS)
      : (sWritten & W_M7)                       ? S64_SAME_BUT_M7
                                                : S64_SAME_ALL | S64_SAME_BUT_M7 | S64_SAME_BUT_HOFS;
  if (line > 1 && row > 0 && !(sWritten & W_ALL)) {
    memcpy(__builtin_assume_aligned(out, 16), __builtin_assume_aligned(out - 1, 16), sizeof(*out));
    if (sWritten & W_M7)
      ZeldaCaptureLineM7(out, ppu);
    if (sWritten & W_WIN)
      ZeldaCaptureLineWindows(out, ppu);
    if (sWritten & W_HOFS) {
      for (int i = 0; i < 4; i++)
        out->bg[i].hofs = h[i];
      out->m7hofs = (uint16_t)ppu->m7matrix[6];
    }
  } else {
    ZeldaCaptureLine(out, ppu);
    zn_wide_line(sWide, out);
  }
  sWritten = W_NONE;
  g_zn_capline_lines++;
  g_zn_ticks_capline += (uint32_t)(C0_COUNT() - t0);
}

static bool sWideOn;

uint32_t zn_wide_features(void) {
  return sWideOn ? kFeatures0_ExtendScreen64 | kFeatures0_WidescreenVisualFixes : 0;
}

void zn_wide_replay(bool far) {
  if (sWideOn)
    enhanced_features0 |= far ? zn_wide_features() : zn_wide_features() & ~kFeatures0_ExtendScreen64;
}

void zn_log_where(uint32_t frame) {
  zn_log("AT %lu: %d %d %d %d %d", (unsigned long)frame, main_module_index, submodule_index,
         main_module_index == 7 ? dungeon_room_index : overworld_screen_index, link_x_coord, link_y_coord);
}

void zn_wide_set(bool on) {
  if (on == sWideOn)
    return;
  sWideOn = zelda_wide_view = on;
  sWide = NULL;
  zn_wide_reset();
  uint32_t both = kFeatures0_ExtendScreen64 | kFeatures0_WidescreenVisualFixes;
  g_wanted_zelda_features = (g_wanted_zelda_features & ~both) | zn_wide_features();
  memset(&g_zn_frame.view, 0, sizeof(g_zn_frame.view));
  g_zn_frame.oam_above = NULL;
}

void zn_frame_view(void) {
  if (sWideOn)
    sWide = zn_wide_view();
}

void zn_frame_rows(void) {
  if (sWide)
    zn_wide_finish(sWide, &g_zn_frame);
  else
    g_zn_frame.lines = 224;
}

void __wrap_ppu_runLine(Ppu *ppu, int line) {
  if (g_zn_capture) {
    if (sWide) {
      if (line >= 1 && line <= 224)
        capture_wide(ppu, line);
      return;
    }
    /* Inside ZeldaDrawPpuFrame's line loop only ppu_write changes what the capture reads (the HDMA, line 128's
     * writes). A line with no such write since the line above is that line again; one with writes only to the mode 7
     * matrix (the map's perspective) or the window positions (the spotlight) is that line with those read again.
     * The line's five cache lines are claimed, not read from RAM: every byte is written (Create Dirty Exclusive,
     * snes64/render/port.h). */
    if (line >= 1 && line <= 224) {
      uint32_t t0 = C0_COUNT();
      s64_line_t *out = &g_zn_frame.line[line - 1];
      s64_claim(out, sizeof(*out));
      if ((sWritten & W_HOFS) && line > 1) {        /* did the scrolls move? */
        const s64_line_t *up = out - 1;
        if (up->bg[0].hofs == ppu->bgLayer[0].hScroll && up->bg[1].hofs == ppu->bgLayer[1].hScroll &&
            up->bg[2].hofs == ppu->bgLayer[2].hScroll && up->bg[3].hofs == ppu->bgLayer[3].hScroll &&
            up->m7hofs == (uint16_t)ppu->m7matrix[6])
          sWritten &= (uint8_t)~W_HOFS;
      }
      /* What the builder may take from the line above unread (S64_SAME_*). */
      g_zn_frame.same[line - 1] =
          line == 1 || (sWritten & (W_ALL | W_WIN)) ? 0
          : (sWritten & W_HOFS)                     ? (sWritten & W_M7 ? 0 : S64_SAME_BUT_HOFS)
          : (sWritten & W_M7)                       ? S64_SAME_BUT_M7
                                                    : S64_SAME_ALL | S64_SAME_BUT_M7 | S64_SAME_BUT_HOFS;
      if (line > 1 && !(sWritten & W_ALL)) {
        memcpy(__builtin_assume_aligned(out, 16), __builtin_assume_aligned(out - 1, 16), sizeof(*out));
        g_zn_capline_copies++;
        if (sWritten & W_M7) {
          ZeldaCaptureLineM7(out, ppu);
          g_zn_capline_m7++;
        }
        if (sWritten & W_WIN) {
          ZeldaCaptureLineWindows(out, ppu);
          g_zn_capline_win++;
        }
        if (sWritten & W_HOFS) {
          for (int i = 0; i < 4; i++)
            out->bg[i].hofs = ppu->bgLayer[i].hScroll;
          out->m7hofs = (uint16_t)ppu->m7matrix[6];
        }
      } else {
        ZeldaCaptureLine(out, ppu);
      }
      sWritten = W_NONE;
      g_zn_capline_lines++;
      g_zn_ticks_capline += (uint32_t)(C0_COUNT() - t0);
    }
    return;
  }
  if (g_zn_draw_pixels)
    __real_ppu_runLine(ppu, line);
}

/* The game's PPU, video RAM included (its last 64 KB), lives in the write watch (snes64/n64/vramwatch.c): the shared
 * renderer then compares only the pages of video RAM written since it last looked. ppu_init's own work is the
 * allocation and one field. A second PPU, if any code made one, is an ordinary one. */
Ppu *__real_ppu_init(void);
bool g_zn_vramwatch = true;     /* payload.cfg vramwatch=0: an ordinary PPU (for timing the watch against none) */

Ppu *__wrap_ppu_init(void) {
  static bool watched;
  if (watched || !g_zn_vramwatch)
    return __real_ppu_init();
  watched = true;
  _Static_assert(offsetof(Ppu, vram) + sizeof(((Ppu *)0)->vram) <= sizeof(Ppu), "vram inside Ppu");
  Ppu *ppu = vw_alloc(sizeof(Ppu), offsetof(Ppu, vram), sizeof(ppu->vram));
  ppu->extraLeftRight = kPpuExtraLeftRight;
  return ppu;
}

/* Where the sound's time goes (renderer-independent; reported by replay.c): the game's sound driver
 * (SpcPlayer_GenerateSamples less the DSP inside it), the DSP (dsp_run: zelda3's or the shared one, timed in
 * platform/dsp_glue.c) and the output step (dsp_getSamples, likewise). Counted in CPU ticks. */
uint64_t g_zn_ticks_spc, g_zn_ticks_dsp, g_zn_ticks_out;
void __real_SpcPlayer_GenerateSamples(SpcPlayer *p);

void __wrap_SpcPlayer_GenerateSamples(SpcPlayer *p) {
  uint64_t t0 = get_ticks();
  xp_part_start(XP_DRIVER);
  __real_SpcPlayer_GenerateSamples(p);
  xp_part_stop(XP_DRIVER);
  g_zn_ticks_spc += get_ticks() - t0;
}

void zn_decode_ahead(s64_builder_t *b) {
  /* 32 cells are 0.1-0.25 ms */
  if (b->planes.nwants && ft_retrace_left_us() > 900 && s64_backend_layers_done())
    s64_planes_idle(&b->planes, g_zenv.ppu->vram, 32);
}
