// Headless replay harness for zelda3.
//
// Builds against either the untouched upstream clone (local/upstream) or engine/, using only the platform seam:
// ZeldaInitialize, SaveLoadSlot, ZeldaRunFrame, ZeldaDrawPpuFrame, ZeldaRenderAudio. It replaces src/main.c (SDL)
// and src/config.c; it links no SDL. Every frame it writes one line of hashes:
//
//   frame  state  frame24  frame15  audio  bri
//
//   state    work RAM (128 KB), save RAM (8 KB), VRAM, OAM, CGRAM, each as its little-endian byte image
//   frame24  the 256x224 picture as the renderer wrote it: per pixel the value 0x00RRGGBB (8 bits a channel)
//   frame15  the same picture cut to 5 bits a channel: (R>>3) | (G>>3)<<5 | (B>>3)<<10
//   audio    the 534 stereo int16 samples ZeldaRenderAudio returns for the frame
//   bri      INIDISP at the end of the frame: brightness 0-f, or X for forced blank
//
// Hashes are computed on values, not on host memory, so a big-endian build gives the same numbers when it
// behaves the same.
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/zelda_rtl.h"
#include "src/assets.h"
#include "src/audio.h"
#include "src/config.h"
#include "src/util.h"
#include "src/spc_player.h"
#include "snes/ppu.h"
#include "snes/dma.h"
#include "src/variables.h"
#include "snes/dsp.h"
#include "third_party/opus-1.3.1-stripped/opus.h"  // the stand-in in shim/

#include "census.h"
#include "snapshot_check.h"
#include "replay_hash.h"
#ifdef S64DSP
#include "dsp_glue.h"
#endif

// ---- What src/main.c and src/config.c provide to the game --------------------------------------------------

Config g_config;  // all zero: no MSU, no features, default language
const uint8 *g_asset_ptrs[kNumberOfAssets];
uint32 g_asset_sizes[kNumberOfAssets];
extern uint32 g_wanted_zelda_features;

void NORETURN Die(const char *error) {
  fprintf(stderr, "Error: %s\n", error);
  exit(1);
}

void ZeldaApuLock() {}
void ZeldaApuUnlock() {}

MemBlk FindInAssetArray(int asset, int idx) {
  return FindIndexInMemblk((MemBlk) { g_asset_ptrs[asset], g_asset_sizes[asset] }, idx);
}

// MSU-1 is never enabled here, so the opus decoder must never be reached.
OpusDecoder *opus_decoder_create(int32_t Fs, int channels, int *error) { Die("opus_decoder_create: MSU is off in the harness"); }
int opus_decode(OpusDecoder *st, const unsigned char *data, int32_t len, int16_t *pcm, int frame_size, int decode_fec) { Die("opus_decode"); }
int opus_decoder_ctl(OpusDecoder *st, int request, ...) { Die("opus_decoder_ctl"); }
void opus_decoder_destroy(OpusDecoder *st) {}

static uint32 ReadLE32(const uint8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32)p[3] << 24; }

// The same checks and layout as LoadAssets in src/main.c, without the BPS fallback and the DimFlashes patch.
static void LoadAssetsFrom(const char *path) {
  size_t length = 0;
  uint8 *data = ReadWholeFile(path, &length);
  if (!data)
    Die("Failed to read the assets file");
  static const char kAssetsSig[] = { kAssets_Sig };
  if (length < 16 + 32 + 32 + 8 + kNumberOfAssets * 4 || memcmp(data, kAssetsSig, 48) != 0 ||
      ReadLE32(data + 80) != kNumberOfAssets)
    Die("Invalid assets file");
  uint32 offset = 88 + kNumberOfAssets * 4 + ReadLE32(data + 84);
  for (size_t i = 0; i < kNumberOfAssets; i++) {
    uint32 size = ReadLE32(data + 88 + i * 4);
    offset = (offset + 3) & ~3;
    if ((uint64)offset + size > length)
      Die("Assets file corruption");
    g_asset_sizes[i] = size;
    g_asset_ptrs[i] = data + offset;
    offset += size;
  }
}

// ---- Hashing on values (platform/replay_hash.h) ---------------------------------------------------------------

enum { kW = kReplayW, kH = kReplayH, kSamples = kReplaySamples };
static uint32 g_pixels[kW * kH];
static uint16 g_pix15[kW * kH];
static int16 g_audio[kSamples * 2];

// ---- Dumps --------------------------------------------------------------------------------------------------

static void DumpFramePpm(const char *dir, int replay, int frame, const char *tag) {
  char name[1024];
  snprintf(name, sizeof(name), "%s/r%02d_f%07d_%s.ppm", dir, replay + 1, frame, tag);
  FILE *f = fopen(name, "wb");
  if (!f) Die("cannot write frame dump");
  fprintf(f, "P6\n%d %d\n255\n", kW, kH);
  for (int i = 0; i < kW * kH; i++) {
    uint8 rgb[3] = { g_pixels[i] >> 16, g_pixels[i] >> 8, g_pixels[i] };
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

// ---- The wide view, to look at (WIDE=1: the frames of --dump-frames also 448 x 240, zelda3's own extra space, in *_wide.ppm;
// WIDE_FROM=N: the game shows sprites beyond the SNES's screen from frame N. WIDE_LOG=file: how much there is to show around, and where
// the game and Link are) ---

enum { kWideX = 96, kWideW = 256 + 2 * kWideX, kWideH = 240 };
static uint32 g_wide[kWideW * kWideH];

// Pixels of the area or room beyond the screen: left, right, top, bottom. False: none is known (menus, the title, a map).
static bool WideRoom(int e[4]) {
  int mod = main_module_index == 14 ? saved_module_for_menu : main_module_index;
  if (mod == 9) {
    e[0] = (int16)(BG2HOFS_copy2 - ow_scroll_vars0.xstart), e[1] = (int16)(ow_scroll_vars0.xend - BG2HOFS_copy2);
    e[2] = (int16)(BG2VOFS_copy2 - ow_scroll_vars0.ystart), e[3] = (int16)(ow_scroll_vars0.yend - BG2VOFS_copy2);
  } else if (mod == 7) {
    int qx = quadrant_fullsize_x >> 1, qy = quadrant_fullsize_y >> 1;
    e[0] = (int16)(BG2HOFS_copy2 - room_bounds_x.v[qx]), e[1] = (int16)(room_bounds_x.v[qx + 2] - BG2HOFS_copy2);
    e[2] = (int16)(BG2VOFS_copy2 - room_bounds_y.v[qy]), e[3] = (int16)(room_bounds_y.v[qy + 2] - BG2VOFS_copy2);
  } else {
    return false;
  }
  for (int i = 0; i < 4; i++)
    e[i] = e[i] < 0 ? 0 : e[i];
  return true;
}

static void PrintPpuInfo(FILE *f, int frame) {
  Ppu *p = g_zenv.ppu;
  fprintf(f, "frame %d: mode %d forcedBlank %d brightness %d main %02x sub %02x wmain %02x wsub %02x\n", frame,
          p->mode, p->forcedBlank, p->brightness, p->screenEnabled[0], p->screenEnabled[1], p->screenWindowed[0],
          p->screenWindowed[1]);
  fprintf(f, "  math %02x addSub %d subtract %d half %d clip %d prevent %d fixed %d,%d,%d windowsel %06x w1 %d-%d w2 %d-%d\n",
          p->mathEnabled, p->addSubscreen, p->subtractColor, p->halfColor, p->clipMode, p->preventMathMode,
          p->fixedColorR, p->fixedColorG, p->fixedColorB, p->windowsel, p->window1left, p->window1right,
          p->window2left, p->window2right);
  fprintf(f, "  mosaicEnabled %x mosaicSize %d objSize %d objAdr %04x/%04x\n", p->mosaicEnabled, p->mosaicSize,
          p->objSize, p->objTileAdr1, p->objTileAdr2);
  fprintf(f, "  m7 a,b,c,d %d,%d,%d,%d x,y %d,%d h,v %d,%d largeField %d charFill %d xFlip %d yFlip %d\n",
          p->m7matrix[0], p->m7matrix[1], p->m7matrix[2], p->m7matrix[3], p->m7matrix[4], p->m7matrix[5],
          p->m7matrix[6], p->m7matrix[7], p->m7largeField, p->m7charFill, p->m7xFlip, p->m7yFlip);
  for (int i = 0; i < 4; i++)
    fprintf(f, "  bg%d scroll %d,%d tilemap %04x%s%s tiles %04x\n", i + 1, p->bgLayer[i].hScroll, p->bgLayer[i].vScroll,
            p->bgLayer[i].tilemapAdr, p->bgLayer[i].tilemapWider ? " wide" : "", p->bgLayer[i].tilemapHigher ? " high" : "",
            p->bgLayer[i].tileAdr);
}

static void DumpState(FILE *f) {
  Ppu *ppu = g_zenv.ppu;
  fwrite(g_zenv.ram, 1, 0x20000, f);
  fwrite(g_zenv.sram, 1, 0x2000, f);
  uint8 b[2];
  for (int i = 0; i < 0x8000; i++) b[0] = ppu->vram[i], b[1] = ppu->vram[i] >> 8, fwrite(b, 1, 2, f);
  for (int i = 0; i < 0x110; i++) b[0] = ppu->oam[i], b[1] = ppu->oam[i] >> 8, fwrite(b, 1, 2, f);
  for (int i = 0; i < 0x100; i++) b[0] = ppu->cgram[i], b[1] = ppu->cgram[i] >> 8, fwrite(b, 1, 2, f);
}

// ---- Replays ------------------------------------------------------------------------------------------------

static const char *const kReferenceSaves[] = {
  "Chapter 1 - Zelda's Rescue.sav",
  "Chapter 2 - After Eastern Palace.sav",
  "Chapter 3 - After Desert Palace.sav",
  "Chapter 4 - After Tower of Hera.sav",
  "Chapter 5 - After Hyrule Castle Tower.sav",
  "Chapter 6 - After Dark Palace.sav",
  "Chapter 7 - After Swamp Palace.sav",
  "Chapter 8 - After Skull Woods.sav",
  "Chapter 9 - After Gargoyle's Domain.sav",
  "Chapter 10 - After Ice Palace.sav",
  "Chapter 11 - After Misery Mire.sav",
  "Chapter 12 - After Turtle Rock.sav",
  "Chapter 13 - After Ganon's Tower.sav",
};

static uint32 ReplayFrameCount(int which) {
  char name[256];
  snprintf(name, sizeof(name), "saves/ref/%s", kReferenceSaves[which]);
  FILE *f = fopen(name, "rb");
  if (!f) { fprintf(stderr, "cannot open %s: %s\n", name, strerror(errno)); exit(1); }
  uint8 hdr[32];
  if (fread(hdr, 1, 32, f) != 32) Die("short replay header");
  fclose(f);
  if (ReadLE32(hdr) != 1) Die("unexpected replay version");
  return ReadLE32(hdr + 4);
}

static bool ParseRange(const char *s, int *a, int *b) {
  return sscanf(s, "%d-%d", a, b) == 2 || (sscanf(s, "%d", a) == 1 && (*b = *a, true));
}

static void Usage() {
  fprintf(stderr,
    "usage: harness --assets FILE --saves DIR --replay N [options]\n"
    "  --replay N          reference replay 1-13 (DIR/saves/ref/...)\n"
    "  --renderer old|new  old: per-pixel (default), new: whole-line (kPpuRenderFlags_NewRenderer)\n"
    "  --frames K          stop after K frames (default: the replay's length)\n"
    "  --out FILE          hash lines (default: stdout)\n"
    "  --detail            also print the five state sub-hashes\n"
    "  --dump-dir DIR      where dumps go (default .)\n"
    "  --dump-frames A-B   write frames A..B as PPM\n"
    "  --keys FILE         lines \"FRAME PAD STEP\" (absolute path; PAD's bits 12-14: C-down, C-left, C-right held): at the first the replay ends and these are played,\n"
    "                      the item switching on (features.h, kFeatures0_SwitchItemStep); PAD in zelda3's input bits\n"
    "  --log-quiet FILE    each time the game turns the music down to 7/12 (command 0xf2) or up again, and where\n"
    "  --dump-audio A-B    write the samples of frames A..B as raw s16le stereo 32040 Hz\n"
    "  --dump-state A-B    write WRAM|SRAM|VRAM|OAM|CGRAM (little-endian images) of frames A..B\n"
    "  --ppu-info A-B      print the PPU settings at the end of frames A..B to stderr\n"
    "  --log-mosaic FILE   list the frames that end with mosaic on (size above 1)\n"
    "  --census FILE       census report (census build only)\n"
    "  --snap-report FILE  redraw every frame from its snapshot and append the result to FILE (snapshot build only)\n"
    "  --dsp s64|job|split|plan  the shared DSP as calls come (default), a frame at a time, that in two halves,\n"
    "                      or the voices' half as a plan made by the C model of the RSP's (S64DSP build only)\n"
    "  --dsp-log A-B       frames A..B: the plan's counts per frame on stderr (\"@P\" lines; S64DSP build only)\n");
  exit(2);
}

// EXTRAS_CHECK=1, over a recording: does the game use what the optional extras change for anything else? The tiles 0xc to 0xf of
// layer 3 (hud.c, the C buttons) in its tile maps, and entry 7 of Link's palette (load_gfx.c, the hair) in a sprite tile not Link's own.
static void ExtrasCheck(int f) {
  static uint8 seen_tile[256], seen_map[256];
  const Ppu *ppu = g_zenv.ppu;
  const uint16 *vram = g_zenv.vram;
  int mod = g_zenv.ram[0x10];
  if (mod == 14 && g_zenv.ram[0x11] == 1)       // the item menu: its tiles marked
    for (int i = 0; i < 32; i++) g_zenv.vram[0x7000 + 0xc * 8 + i] = 0xcdcd;
  if ((ppu->mode & 7) == 1 && ppu->bgLayer[2].tileAdr == 0x7000) {
    for (int i = 0; i < 0x800 && !(seen_map[mod]); i++) {
      uint16 t = vram[(ppu->bgLayer[2].tilemapAdr + i) & 0x7fff] & 0x3ff;
      if (t >= 0xc && t <= 0xf)         // and is the tile C-down's, left from the item menu?
        seen_map[mod] = 1, printf("@X tile %x at %x frame %d module %d/%d%s\n", t, i, f, mod, g_zenv.ram[0x11],
                                  vram[0x7000 + t * 8 + 3] == 0xcdcd ? " NOT RELOADED" : "");
    }
  }
  for (int i = 0; i < 128; i++) {
    int y = ppu->oam[i * 2] >> 8, attr = ppu->oam[i * 2 + 1] >> 8, tile = ppu->oam[i * 2 + 1] & 0x1ff;
    if ((y >= 224 && y < 240) || (attr >> 1 & 7) != 7 || seen_tile[tile & 0xff] >> (tile >> 8) & 1) continue;
    int big = ppu->oam[0x100 + (i >> 3)] >> ((i & 7) * 2 + 1) & 1, hits = 0;
    for (int k = 0; k < (big ? 4 : 1); k++) {
      int t = (tile & 0x100) | ((tile + (k & 1) + (k >> 1) * 16) & 0xff);
      const uint16 *p = vram + ((0x4000 + t * 16) & 0x7fff);
      for (int r = 0; r < 8; r++) {
        uint8 m = (p[r + 8] >> 8) & ~(p[r] | p[r] >> 8 | p[r + 8]);
        while (m) hits += m & 1, m >>= 1;
      }
    }
    if (hits) seen_tile[tile & 0xff] |= 1 << (tile >> 8), printf("@S tile %03x %dx: %d pixels, frame %d module %d/%d\n", tile, big ? 16 : 8, hits, f, mod, g_zenv.ram[0x11]);
  }
}

// The options screen's rows (FEATURES with kFeatures0_OptionsScreen), as platform/n64/options.c has them; they change nothing here.
static ZeldaOption g_rows[] = {
  {"ITEM SWITCHING"}, {"LINK'S HAIR"}, {"LOW HEALTH BEEP"}, {"REDUCE FLICKERING"}, {"RUMBLE PAK"}, {"DISPLAY"},
};
static void OptionsStep(void) {
  static const char *const kValues[][3] = {
    {"SNES", "N64"}, {"ORIGINAL", "AUBURN"}, {"ON", "OFF"}, {"YES", "NO"}, {"OFF", "ON"}, {"4:3 N64", "4:3 SNES", "8:7 SNES"},
  };
  enum { kRows = sizeof(g_rows) / sizeof(*g_rows) };
  static int at[kRows];
  if (g_zelda_option_step) {
    int k = g_zelda_option_row, n = kValues[k][2] ? 3 : 2;
    at[k] = (at[k] + n + g_zelda_option_step) % n;
    g_zelda_option_step = 0;
  }
  for (int i = 0; i < kRows; i++)
    g_rows[i].value = kValues[i][at[i]];
  g_zelda_options = g_rows, g_zelda_options_count = kRows;
}

int main(int argc, char **argv) {
  const char *assets = NULL, *saves = NULL, *out_path = NULL, *dump_dir = ".", *census_path = NULL, *mosaic_path = NULL;
  const char *snap_path = NULL, *keys_path = NULL, *quiet_path = NULL;
  int replay = -1, max_frames = -1, renderer_new = 0, detail = 0;
  int dl_a = -1, dl_b = -2;
  int df_a = -1, df_b = -2, da_a = -1, da_b = -2, ds_a = -1, ds_b = -2, pi_a = -1, pi_b = -2;
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
    if (!strcmp(a, "--assets") && v) assets = v, i++;
    else if (!strcmp(a, "--saves") && v) saves = v, i++;
    else if (!strcmp(a, "--replay") && v) replay = atoi(v) - 1, i++;
    else if (!strcmp(a, "--frames") && v) max_frames = atoi(v), i++;
    else if (!strcmp(a, "--renderer") && v) renderer_new = !strcmp(v, "new"), i++;
    else if (!strcmp(a, "--out") && v) out_path = v, i++;
    else if (!strcmp(a, "--detail")) detail = 1;
    else if (!strcmp(a, "--dump-dir") && v) dump_dir = v, i++;
    else if (!strcmp(a, "--dump-frames") && v && ParseRange(v, &df_a, &df_b)) i++;
    else if (!strcmp(a, "--dump-audio") && v && ParseRange(v, &da_a, &da_b)) i++;
    else if (!strcmp(a, "--dump-state") && v && ParseRange(v, &ds_a, &ds_b)) i++;
    else if (!strcmp(a, "--ppu-info") && v && ParseRange(v, &pi_a, &pi_b)) i++;
    else if (!strcmp(a, "--log-mosaic") && v) mosaic_path = v, i++;
    else if (!strcmp(a, "--keys") && v) keys_path = v, i++;
    else if (!strcmp(a, "--log-quiet") && v) quiet_path = v, i++;
    else if (!strcmp(a, "--census") && v) census_path = v, i++;
    else if (!strcmp(a, "--snap-report") && v) snap_path = v, i++;
#ifdef S64DSP
    else if (!strcmp(a, "--dsp") && v && (!strcmp(v, "s64") || !strcmp(v, "job") || !strcmp(v, "split") ||
                                           !strcmp(v, "plan")))
      g_zn_dspplan = !strcmp(v, "plan"), g_zn_dspsplit = !strcmp(v, "split") || g_zn_dspplan,
      g_zn_dspjob = strcmp(v, "s64") != 0, i++;
    else if (!strcmp(a, "--dsp-log") && v && ParseRange(v, &dl_a, &dl_b)) i++;
#endif
    else Usage();
  }
  if (!assets || !saves || replay < 0 || replay >= 13) Usage();
  if (census_path && !kCensusBuild) Die("--census needs the census build");
  if (snap_path && !kSnapBuild) Die("--snap-report needs the snapshot build (make SNAP=1)");

  LoadAssetsFrom(assets);
  ZeldaInitialize();
  g_zelda_late_pad = getenv("ZELDA_LATE_PAD") != NULL;   // the pad read late (zelda_rtl.h): the replays stay identical
  g_zenv.ppu->extraLeftRight = 0;
  ZeldaSetLanguage(NULL);
  g_wanted_zelda_features = 0;

  FILE *keys = NULL;                // --keys: opened here, before the change of folder
  if (keys_path && !(keys = fopen(keys_path, "r"))) Die("cannot read the keys file");
  int key_frame = -1, key_pad = 0, key_step = 0, keys_on = 0;
  if (keys && fscanf(keys, "%d %i %d", &key_frame, &key_pad, &key_step) != 3) Die("the keys file is empty");

  if (chdir(saves) != 0) Die("cannot enter the saves directory");
  uint32 total = ReplayFrameCount(replay);
  int frames = (max_frames >= 0 && (uint32)max_frames < total) ? max_frames : (int)total;
  SaveLoadSlot(kSaveLoad_Replay, 256 + replay);

  FILE *out = stdout;
  if (out_path && !(out = fopen(out_path, "w"))) Die("cannot write the output file");
  FILE *audio_dump = NULL, *state_dump = NULL, *mosaic_log = NULL;
  if (mosaic_path && !(mosaic_log = fopen(mosaic_path, "w"))) Die("cannot write the mosaic log");
  const char *tag = renderer_new ? "new" : "old";
  char name[1024];
  FILE *quiet_log = NULL;
  int quiet = 0, chan_song = getenv("CHAN_SONG") ? atoi(getenv("CHAN_SONG")) : 0;
  const uint8 *g_ram = g_zenv.ram;
  if (quiet_path && !(quiet_log = fopen(quiet_path, "w"))) Die("cannot write the quiet log");
  if (da_a >= 0) {
    snprintf(name, sizeof(name), "%s/r%02d_f%07d-%07d.s16", dump_dir, replay + 1, da_a, da_b);
    if (!(audio_dump = fopen(name, "wb"))) Die("cannot write audio dump");
  }
  if (ds_a >= 0) {
    snprintf(name, sizeof(name), "%s/r%02d_f%07d-%07d_%s.state", dump_dir, replay + 1, ds_a, ds_b, tag);
    if (!(state_dump = fopen(name, "wb"))) Die("cannot write state dump");
  }

  uint32 render_flags = renderer_new ? kPpuRenderFlags_NewRenderer : 0;
  if (census_path) CensusBegin(replay, frames);
  if (snap_path) SnapBegin(replay, frames);
  clock_t t0 = clock();
  int not_replay = 0, extras_check = getenv("EXTRAS_CHECK") != NULL;
  int wide = getenv("WIDE") != NULL, wide_from = getenv("WIDE_FROM") ? atoi(getenv("WIDE_FROM")) : -1;
  FILE *wide_log = getenv("WIDE_LOG") ? fopen(getenv("WIDE_LOG"), "w") : NULL;
  for (int f = 0; f < frames; f++) {
    if (census_path) CensusFrameBegin(f);
    if (wide_from >= 0 && f >= wide_from) enhanced_features0 |= kFeatures0_ExtendScreen64 | kFeatures0_WidescreenVisualFixes;
    int pad = 0;
    g_zelda_item_step = 0;
    g_zelda_item_buttons = 0;
    if (f == key_frame) {
      if (!keys_on++) {             // the first line: the replay ends here and the keys play on
        PatchCommand('l');
        g_wanted_zelda_features = kFeatures0_SwitchItemStep;
        if (getenv("FEATURES")) g_wanted_zelda_features |= strtoul(getenv("FEATURES"), NULL, 0);    // more of features.h's
        if (getenv("HAIR")) ZeldaSetHairColor(strtoul(getenv("HAIR"), NULL, 0));
      }
      pad = key_pad & 0xfff, g_zelda_item_step = key_step;
      g_zelda_item_buttons = key_pad >> 12;
      if (fscanf(keys, "%d %i %d", &key_frame, &key_pad, &key_step) != 3) key_frame = -1;
    }
    if (!ZeldaRunFrame(pad)) not_replay += !keys_on;
    OptionsStep();
    if (extras_check) ExtrasCheck(f);
    if (wide_log) {
      int e[4], ok = WideRoom(e);
      fprintf(wide_log, "%d %d %d %d %d %d %d %d %d %d %d %d %d\n", f, main_module_index, submodule_index, g_zenv.ppu->forcedBlank ? 0 : g_zenv.ppu->brightness,
              ok, ok ? e[0] : 0, ok ? e[1] : 0, ok ? e[2] : 0, ok ? e[3] : 0, hdr_dungeon_dark_with_lantern && TS_copy != 0,
              main_module_index == 7 ? dungeon_room_index : overworld_screen_index, link_x_coord, link_y_coord);
    }
    if (wide && f >= df_a && f <= df_b) {       // drawn first, then all put back as it was
      Ppu ppu0 = *g_zenv.ppu;
      Dma dma0 = *g_zenv.dma;
      uint8 irq0 = g_zenv.ram[0x128];           // irq_flag
      g_zenv.ppu->extraLeftRight = kWideX;
      ZeldaDrawPpuFrame((uint8 *)g_wide, kWideW * 4, kPpuRenderFlags_NewRenderer | kPpuRenderFlags_Height240);
      *g_zenv.ppu = ppu0, *g_zenv.dma = dma0, g_zenv.ram[0x128] = irq0;
      snprintf(name, sizeof(name), "%s/r%02d_f%07d_wide.ppm", dump_dir, replay + 1, f);
      FILE *wf = fopen(name, "wb");
      if (!wf) Die("cannot write the wide picture");
      fprintf(wf, "P6\n%d %d\n255\n", kWideW, kWideH);
      for (int i = 0; i < kWideW * kWideH; i++)
        fputc(g_wide[i] >> 16 & 255, wf), fputc(g_wide[i] >> 8 & 255, wf), fputc(g_wide[i] & 255, wf);
      fclose(wf);
    }
    ZeldaDrawPpuFrame((uint8 *)g_pixels, kW * 4, render_flags);
    if (snap_path) SnapFrameEnd(f, g_pixels);
#ifdef S64DSP
    const s64dsp_t *dd = zn_s64dsp();
    s64dsp_stats_t st0 = dd->stats;
    uint64_t pk0[7] = { dd->ptick.writes, dd->ptick.stops, dd->ptick.stretches, dd->ptick.steps, dd->ptick.spans_new,
                        dd->ptick.spans_merged, dd->ptick.edges };
#endif
    ZeldaRenderAudio(g_audio, kSamples, 2);
    // byte_3E1: the volume the driver goes back to at command 0xf3; set while 0xf2 holds the music down (0x70 of 0xc0).
    // And the song's own changes of its volume (master_volume), once each settles.
    if (quiet_log && ((quiet & 1) != (g_zenv.player->byte_3E1 != 0) ||
                      (quiet >> 8 != g_zenv.player->master_volume >> 8 && !g_zenv.player->master_volume_fade_ticks))) {
      quiet = (g_zenv.player->master_volume >> 8) << 8 | (g_zenv.player->byte_3E1 != 0);
      fprintf(quiet_log, "%d %s module %d/%d indoors %d entrance %d room %d area %d song %d volume %d\n", f,
              quiet & 1 ? "low" : "full", g_ram[0x10], g_ram[0x11], g_ram[0x1b], g_ram[0x10e],
              g_ram[0xa0] | g_ram[0xa1] << 8, g_ram[0x8a], g_zenv.player->port_to_snes[0], quiet >> 8);
    }
    if (getenv("DUMP_ARAM") && f == atoi(getenv("DUMP_ARAM"))) {      // the driver's 64 KB of sound memory after frame N
      FILE *af = fopen(getenv("DUMP_ARAM_TO"), "wb");
      fwrite(g_zenv.player->ram, 1, 65536, af), fclose(af);
    }
    if (chan_song && g_zenv.player->port_to_snes[0] == chan_song)       // CHAN_SONG=N: each music channel by its place in the song
      for (int c = 0; c < 8; c++) {
        const Channel *ch = &g_zenv.player->channel[c];
        fprintf(stderr, "@C %d %d %04x %02x %02x %02x %d %04x %d\n", f, c, ch->pattern_order_ptr_for_chan, ch->channel_volume >> 8,
                ch->channel_volume_master, ch->final_volume, ch->instrument_id, ch->pan_value, g_zenv.player->master_volume >> 8);
      }
#ifdef S64DSP
    if (f >= dl_a && f <= dl_b) {
      // The plan's work for this frame: writes, applied by a voice's walk, sounding stretches, one-sample steps,
      // spans new and merged, blocks decoded by sounding and silent voices, voice-samples sounding and silent.
      fprintf(stderr, "@P %d %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n", f,
              (unsigned long long)(dd->ptick.writes - pk0[0]), (unsigned long long)(dd->ptick.stops - pk0[1]),
              (unsigned long long)(dd->ptick.stretches - pk0[2]), (unsigned long long)(dd->ptick.steps - pk0[3]),
              (unsigned long long)(dd->ptick.spans_new - pk0[4]), (unsigned long long)(dd->ptick.spans_merged - pk0[5]),
              (unsigned long long)(dd->stats.decodes_sounding - st0.decodes_sounding),
              (unsigned long long)(dd->stats.decodes_silent - st0.decodes_silent),
              (unsigned long long)(dd->stats.voice_samples_sounding - st0.voice_samples_sounding),
              (unsigned long long)(dd->stats.voice_samples_silent - st0.voice_samples_silent),
              (unsigned long long)(dd->ptick.edges - pk0[6]));
    }
#endif
    if (census_path) CensusFrameEnd(f);

    ReplayCutTo15(g_pixels, g_pix15);
    ZeldaLatePadForCheck(true);     // ZELDA_LATE_PAD: the pad variables as the NMI would have left them, for the hash
    StateHashes s = HashState();
    ZeldaLatePadForCheck(false);
    uint64_t h24 = HashU32(g_pixels, kW * kH), h15 = HashU16(g_pix15, kW * kH);
    uint64_t ha = HashU16((const uint16 *)g_audio, kSamples * 2);
    Ppu *ppu = g_zenv.ppu;
    char bri = ppu->forcedBlank ? 'X' : "0123456789abcdef"[ppu->brightness & 15];
    if (mosaic_log && (ppu->mosaicEnabled & 15) && ppu->mosaicSize > 1)
      fprintf(mosaic_log, "%d %02x %d\n", f, ppu->mosaicEnabled, ppu->mosaicSize);
    fprintf(out, "%07d %016llx %016llx %016llx %016llx %c", f, (unsigned long long)s.all, (unsigned long long)h24,
            (unsigned long long)h15, (unsigned long long)ha, bri);
    if (detail)
      fprintf(out, " w%016llx s%016llx v%016llx o%016llx c%016llx", (unsigned long long)s.wram,
              (unsigned long long)s.sram, (unsigned long long)s.vram, (unsigned long long)s.oam,
              (unsigned long long)s.cgram);
    fputc('\n', out);

    if (f >= df_a && f <= df_b) DumpFramePpm(dump_dir, replay, f, tag);
    if (f >= pi_a && f <= pi_b) PrintPpuInfo(stderr, f);
    if (audio_dump && f >= da_a && f <= da_b) {
      for (int i = 0; i < kSamples * 2; i++) {
        uint8 b[2] = { (uint16)g_audio[i], (uint16)g_audio[i] >> 8 };
        fwrite(b, 1, 2, audio_dump);
      }
    }
    if (state_dump && f >= ds_a && f <= ds_b) DumpState(state_dump);
  }
  double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
  if (census_path) CensusEnd(census_path);
  if (snap_path) SnapEnd(snap_path);
  if (out != stdout) fclose(out);
  if (audio_dump) fclose(audio_dump);
  if (mosaic_log) fclose(mosaic_log);
  if (quiet_log) fclose(quiet_log);
  if (state_dump) fclose(state_dump);
  fprintf(stderr, "replay %d (%s): %d of %u frames, renderer %s, %.1f s CPU, %.0f frames/s%s\n", replay + 1,
          kReferenceSaves[replay], frames, total, tag, secs, frames / (secs > 0 ? secs : 1),
          not_replay ? " [WARNING: some frames ran outside replay mode]" : "");
#ifdef S64DSP
  // The shared DSP's own checks (platform/dsp_glue.c, snes64/audio/s64dsp.h): all three 0 expected.
  fprintf(stderr, "replay %d: s64dsp echo overlaps %u, writes past 0x7f %u, reset mismatches %u\n", replay + 1,
          (unsigned)zn_s64dsp()->echo_overlaps, (unsigned)zn_s64dsp()->bad_writes, (unsigned)g_zn_dsp_reset_mismatch);
  if (g_zn_dspjob)
    fprintf(stderr, "replay %d: s64dsp job: most writes in one job %u, renders forced by a full log %u\n", replay + 1,
            (unsigned)g_zn_dsp_log_max, (unsigned)g_zn_dsp_log_flushes);
  if (g_zn_dspplan)
    fprintf(stderr, "replay %d: s64dsp plan: jobs planned %u; not planned: empty %u, noise or pitch modulation %u, "
            "key-ons %u, pieces %u, echo delay %u, entries %u\n", replay + 1, (unsigned)g_zn_dsp_plans[0],
            (unsigned)g_zn_dsp_plans[1], (unsigned)g_zn_dsp_plans[2], (unsigned)g_zn_dsp_plans[3],
            (unsigned)g_zn_dsp_plans[4], (unsigned)g_zn_dsp_plans[5], (unsigned)g_zn_dsp_plans[6]);
  const s64dsp_stats_t *st = &zn_s64dsp()->stats;
  double fr = frames > 0 ? frames : 1;
  fprintf(stderr, "replay %d: s64dsp per frame: runs %.2f, voice-samples sounding %.0f silent %.0f, blocks decoded "
          "by sounding voices %.1f by silent %.1f\n", replay + 1, st->runs / fr, st->voice_samples_sounding / fr,
          st->voice_samples_silent / fr, st->decodes_sounding / fr, st->decodes_silent / fr);
#endif
  return not_replay ? 3 : 0;
}
