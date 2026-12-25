// PPU and sound census, linked only into the census build.
//
// Hooks, by link-time wrapping (no upstream file is changed):
//   ppu_runLine  zelda_rtl.c's ZeldaDrawPpuFrame calls it once a line, after HDMA has written the registers for
//                that line. The wrapper snapshots the registers, checks the sprites, runs the line, then classifies
//                the colour math from the renderer's own line buffers (the census runs the whole-line renderer).
//   dsp_cycle    one call per output sample (534 a frame). The wrapper reads the eight voices before and after.
//
// Output: one TSV file per replay. Lines starting with K are frame combinations, G are global counters, F are
// echo filter sets. platform/host/census_report.py merges the 13 files into local/census/.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/types.h"
#include "snes/ppu.h"
#include "snes/dsp.h"
#include "census.h"
#include "census_internal.h"

// ---- Per-line register snapshot -----------------------------------------------------------------------------

typedef struct LineRegs {
  uint8 mode, forced, bri;
  uint8 main, sub, wmain, wsub;
  uint8 math, addsub, subtract, half, clip, prevent;
  uint8 fr, fg, fb;
  uint32 windowsel;
  uint8 w1l, w1r, w2l, w2r;
  uint8 mosaic_en, mosaic_size;
  uint16 hs[4], vs[4];
  uint16 tmadr[4], tadr[4];
  uint8 tmw[4], tmh[4];
  int16 m7[8];
  uint8 m7flags;
  uint16 obj1, obj2;
  uint8 objsize;
} LineRegs;

static void Snapshot(Ppu *p, LineRegs *r) {
  memset(r, 0, sizeof(*r));
  r->mode = p->mode, r->forced = p->forcedBlank, r->bri = p->brightness;
  r->main = p->screenEnabled[0], r->sub = p->screenEnabled[1];
  r->wmain = p->screenWindowed[0], r->wsub = p->screenWindowed[1];
  r->math = p->mathEnabled, r->addsub = p->addSubscreen, r->subtract = p->subtractColor, r->half = p->halfColor;
  r->clip = p->clipMode, r->prevent = p->preventMathMode;
  r->fr = p->fixedColorR, r->fg = p->fixedColorG, r->fb = p->fixedColorB;
  r->windowsel = p->windowsel;
  r->w1l = p->window1left, r->w1r = p->window1right, r->w2l = p->window2left, r->w2r = p->window2right;
  r->mosaic_en = p->mosaicEnabled, r->mosaic_size = p->mosaicSize;
  for (int i = 0; i < 4; i++) {
    r->hs[i] = p->bgLayer[i].hScroll, r->vs[i] = p->bgLayer[i].vScroll;
    r->tmadr[i] = p->bgLayer[i].tilemapAdr, r->tadr[i] = p->bgLayer[i].tileAdr;
    r->tmw[i] = p->bgLayer[i].tilemapWider, r->tmh[i] = p->bgLayer[i].tilemapHigher;
  }
  memcpy(r->m7, p->m7matrix, sizeof(r->m7));
  r->m7flags = p->m7largeField | p->m7charFill << 1 | p->m7xFlip << 2 | p->m7yFlip << 3;
  r->obj1 = p->objTileAdr1, r->obj2 = p->objTileAdr2, r->objsize = p->objSize;
}

// Register groups that can change between lines of one frame, named after the SNES registers behind them.
enum {
  kChg_BGMODE, kChg_INIDISP, kChg_TM_TS, kChg_TMW_TSW, kChg_CGWSEL_CGADSUB, kChg_COLDATA, kChg_WSEL, kChg_WH,
  kChg_MOSAIC, kChg_BG1OFS, kChg_BG2OFS, kChg_BG3OFS, kChg_BG4OFS, kChg_BGSC_NBA, kChg_M7, kChg_OBSEL, kChg_Count
};
static const char *const kChgNames[kChg_Count] = {
  "BGMODE", "INIDISP", "TM/TS", "TMW/TSW", "CGWSEL/CGADSUB", "COLDATA", "W12SEL/W34SEL/WOBJSEL/WBGLOG/WOBJLOG",
  "WH0-WH3", "MOSAIC", "BG1HOFS/VOFS", "BG2HOFS/VOFS", "BG3HOFS/VOFS", "BG4HOFS/VOFS", "BGnSC/BGnNBA",
  "M7A-D/M7X/M7Y/M7SEL", "OBSEL",
};

static uint32 ChangedGroups(const LineRegs *a, const LineRegs *b) {
  uint32 m = 0;
#define CHG(bit, cond) if (cond) m |= 1u << (bit)
  CHG(kChg_BGMODE, a->mode != b->mode);
  CHG(kChg_INIDISP, a->forced != b->forced || a->bri != b->bri);
  CHG(kChg_TM_TS, a->main != b->main || a->sub != b->sub);
  CHG(kChg_TMW_TSW, a->wmain != b->wmain || a->wsub != b->wsub);
  CHG(kChg_CGWSEL_CGADSUB, a->math != b->math || a->addsub != b->addsub || a->subtract != b->subtract ||
                           a->half != b->half || a->clip != b->clip || a->prevent != b->prevent);
  CHG(kChg_COLDATA, a->fr != b->fr || a->fg != b->fg || a->fb != b->fb);
  CHG(kChg_WSEL, a->windowsel != b->windowsel);
  CHG(kChg_WH, a->w1l != b->w1l || a->w1r != b->w1r || a->w2l != b->w2l || a->w2r != b->w2r);
  CHG(kChg_MOSAIC, a->mosaic_en != b->mosaic_en || a->mosaic_size != b->mosaic_size);
  for (int i = 0; i < 4; i++)
    CHG(kChg_BG1OFS + i, a->hs[i] != b->hs[i] || a->vs[i] != b->vs[i]);
  CHG(kChg_BGSC_NBA, memcmp(a->tmadr, b->tmadr, sizeof(a->tmadr)) || memcmp(a->tadr, b->tadr, sizeof(a->tadr)) ||
                     memcmp(a->tmw, b->tmw, 4) || memcmp(a->tmh, b->tmh, 4));
  CHG(kChg_M7, memcmp(a->m7, b->m7, sizeof(a->m7)) || a->m7flags != b->m7flags);
  CHG(kChg_OBSEL, a->obj1 != b->obj1 || a->obj2 != b->obj2 || a->objsize != b->objsize);
#undef CHG
  return m;
}

static void Layers(char *out, uint8 bits, const char *names) {
  int n = 0;
  for (int i = 0; names[i]; i++)
    if (bits & (1 << i)) out[n++] = names[i];
  if (!n) out[n++] = '-';
  out[n] = 0;
}

// The categorical part of a line's state: what decides how the line must be drawn, not where.
static void LineKey(const LineRegs *r, char *out, size_t n) {
  if (r->forced) { snprintf(out, n, "blank"); return; }
  char m[8], s[8], wm[8], ws[8], on[8];
  Layers(m, r->main, "1234o"), Layers(s, r->sub, "1234o");
  Layers(wm, r->wmain, "1234o"), Layers(ws, r->wsub, "1234o");
  Layers(on, r->math, "1234ob");
  const char *bri = r->bri == 15 ? "" : r->bri == 0 ? " bri:0" : " bri:fade";
  char math[64];
  if (!r->math || r->prevent == 3)
    snprintf(math, sizeof(math), "math:off");
  else
    snprintf(math, sizeof(math), "math:%c%s%s on:%s%s", r->subtract ? '-' : '+', r->addsub ? "sub" : "fixed",
             r->half ? "/2" : "", on, (r->fr | r->fg | r->fb) ? "" : " fixed=0");
  char extra[96] = "";
  size_t e = 0;
  if (r->wmain || r->wsub) e += snprintf(extra + e, sizeof(extra) - e, " win:%s/%s", wm, ws);
  if (r->clip || r->prevent) e += snprintf(extra + e, sizeof(extra) - e, " cwin:clip%d,prevent%d", r->clip, r->prevent);
  if (r->windowsel) e += snprintf(extra + e, sizeof(extra) - e, " wsel:%06x", r->windowsel);
  if (r->mosaic_en && r->mosaic_size > 1) e += snprintf(extra + e, sizeof(extra) - e, " mosaic:%x", r->mosaic_en);
  snprintf(out, n, "m%d main:%s sub:%s %s%s%s", r->mode, m, s, math, extra, bri);
}

// ---- Frame combinations -------------------------------------------------------------------------------------

typedef struct Combo {
  char *key;
  uint64_t frames;
  int first_frame;
  CensusMathStats math;
  uint64_t sprite_conflict_frames, sprite_conflict_pixels, sprite_diff_pixels;
} Combo;

enum { kComboCap = 1 << 16 };
static Combo g_combos[kComboCap];
static int g_combo_count;

static uint64_t StrHash(const char *s) {
  uint64_t h = 1469598103934665603ULL;
  for (; *s; s++) h = (h ^ (uint8)*s) * 1099511628211ULL;
  return h;
}

static Combo *FindCombo(const char *key) {
  for (uint64_t i = StrHash(key) & (kComboCap - 1);; i = (i + 1) & (kComboCap - 1)) {
    if (!g_combos[i].key) {
      if (++g_combo_count > kComboCap * 3 / 4) { fprintf(stderr, "census: too many combinations\n"); exit(1); }
      g_combos[i].key = strdup(key);
      g_combos[i].first_frame = -1;
      return &g_combos[i];
    }
    if (!strcmp(g_combos[i].key, key)) return &g_combos[i];
  }
}

static void MergeMath(CensusMathStats *dst, const CensusMathStats *src) {
  for (int k = 0; k < kMathKinds; k++) {
    CensusMathKind *d = &dst->kind[k];
    const CensusMathKind *s = &src->kind[k];
    d->pixels += s->pixels, d->over31 += s->over31, d->over47 += s->over47;
    if (s->max_operand > d->max_operand) d->max_operand = s->max_operand;
    if (s->max_result > d->max_result) d->max_result = s->max_result;
  }
  dst->clipped_pixels += src->clipped_pixels;
}

// ---- State --------------------------------------------------------------------------------------------------

static int g_replay, g_frame;
static LineRegs g_line[226];
static bool g_line_seen[226];
static CensusMathStats g_fmath, g_tmath;
static CensusSpriteStats g_fspr;

typedef struct Global {
  uint64_t frames, frames_all_blank, frames_fade, frames_bri0, lines_visible, lines_mode[8];
  uint64_t frames_changed[kChg_Count];
  uint64_t frames_sprite_conflict, pixels_sprite_conflict, frames_sprite_diff, pixels_sprite_diff;
  uint64_t lines_at_sprite_limit, lines_at_tile_limit, max_sprites_on_line;
  uint64_t frames_math_kind[kMathKinds];
  // sound
  uint64_t samples, voices_hist[9], muted_samples;
  uint64_t mode_samples[8][8];  // [voice][0 adsr,1 release,2 direct,3 lin-dec,4 exp-dec,5 lin-inc,6 bent-inc]
  uint64_t noise_samples[8], pmod_samples[8], echo_voice_samples[8];
  uint64_t echo_write_samples, echo_vol_samples, echo_fb_samples, max_echo_delay;
  uint64_t gain_wraps, frames_gain_wrap, inc_at_top_samples;
  uint64_t frames_voice_mode[7], frames_noise, frames_pmod, frames_echo;
} Global;
static Global G;
static uint32 g_frame_voice_modes;
static bool g_frame_noise, g_frame_pmod, g_frame_echo, g_frame_gain_wrap;
static int8 g_fir_sets[64][8];
static int g_fir_count;

void CensusBegin(int replay, int frames) { g_replay = replay; (void)frames; }

void CensusFrameBegin(int frame) {
  g_frame = frame;
  memset(g_line_seen, 0, sizeof(g_line_seen));
  memset(&g_fmath, 0, sizeof(g_fmath));
  memset(&g_fspr, 0, sizeof(g_fspr));
  g_frame_voice_modes = 0;
  g_frame_noise = g_frame_pmod = g_frame_echo = g_frame_gain_wrap = false;
}

void __real_ppu_runLine(Ppu *ppu, int line);
void __wrap_ppu_runLine(Ppu *ppu, int line) {
  bool visible = line >= 1 && line <= 224;
  if (visible) {
    Snapshot(ppu, &g_line[line]);
    g_line_seen[line] = true;
    CensusSpriteLine(ppu, line - 1, &g_fspr);
  }
  __real_ppu_runLine(ppu, line);
  if (visible && (ppu->renderFlags & kPpuRenderFlags_NewRenderer))
    CensusMathLine(ppu, line, &g_fmath);
}

void CensusFrameEnd(int frame) {
  // Distinct line keys, sorted, and the register groups that changed between visible lines.
  char keys[225][256];
  int nkeys = 0;
  uint32 changed = 0;
  bool all_blank = true, fade = false, bri0 = false;
  const LineRegs *prev = NULL;
  for (int l = 1; l <= 224; l++) {
    if (!g_line_seen[l]) continue;
    const LineRegs *r = &g_line[l];
    if (prev) changed |= ChangedGroups(prev, r);
    prev = r;
    if (!r->forced) {
      all_blank = false;
      G.lines_visible++;
      G.lines_mode[r->mode & 7]++;
      if (r->bri == 0) bri0 = true; else if (r->bri != 15) fade = true;
    }
    char k[256];
    LineKey(r, k, sizeof(k));
    int j = 0;
    while (j < nkeys && strcmp(keys[j], k)) j++;
    if (j == nkeys) strcpy(keys[nkeys++], k);
  }
  for (int i = 1; i < nkeys; i++)  // insertion sort
    for (int j = i; j > 0 && strcmp(keys[j - 1], keys[j]) > 0; j--) {
      char t[256]; strcpy(t, keys[j]); strcpy(keys[j], keys[j - 1]); strcpy(keys[j - 1], t);
    }
  char combo[8192];
  size_t n = 0;
  for (int i = 0; i < nkeys; i++)
    n += snprintf(combo + n, sizeof(combo) - n, "%s%s", i ? " || " : "", keys[i]);
  if (changed) {
    n += snprintf(combo + n, sizeof(combo) - n, " ;; changes:");
    for (int b = 0; b < kChg_Count; b++)
      if (changed & (1u << b)) n += snprintf(combo + n, sizeof(combo) - n, " %s", kChgNames[b]);
  }
  Combo *c = FindCombo(combo);
  if (c->first_frame < 0) c->first_frame = frame;
  c->frames++;
  MergeMath(&c->math, &g_fmath);
  if (g_fspr.pixels_later_higher) c->sprite_conflict_frames++;
  c->sprite_conflict_pixels += g_fspr.pixels_later_higher;
  c->sprite_diff_pixels += g_fspr.pixels_different;

  G.frames++;
  if (all_blank) G.frames_all_blank++;
  if (fade) G.frames_fade++;
  if (bri0) G.frames_bri0++;
  for (int b = 0; b < kChg_Count; b++) if (changed & (1u << b)) G.frames_changed[b]++;
  if (g_fspr.pixels_later_higher) G.frames_sprite_conflict++;
  G.pixels_sprite_conflict += g_fspr.pixels_later_higher;
  if (g_fspr.pixels_different) G.frames_sprite_diff++;
  G.pixels_sprite_diff += g_fspr.pixels_different;
  G.lines_at_sprite_limit += g_fspr.lines_at_sprite_limit;
  G.lines_at_tile_limit += g_fspr.lines_at_tile_limit;
  if (g_fspr.max_sprites_on_line > G.max_sprites_on_line) G.max_sprites_on_line = g_fspr.max_sprites_on_line;
  for (int k = 0; k < kMathKinds; k++) if (g_fmath.kind[k].pixels) G.frames_math_kind[k]++;
  MergeMath(&g_tmath, &g_fmath);
  for (int m = 0; m < 7; m++) if (g_frame_voice_modes & (1u << m)) G.frames_voice_mode[m]++;
  if (g_frame_noise) G.frames_noise++;
  if (g_frame_pmod) G.frames_pmod++;
  if (g_frame_echo) G.frames_echo++;
  if (g_frame_gain_wrap) G.frames_gain_wrap++;
}

// ---- Sound --------------------------------------------------------------------------------------------------

typedef struct VoiceBefore { uint16 gain; uint8 state, mode; bool use_gain, direct, key_on; } VoiceBefore;

void __real_dsp_cycle(Dsp *dsp);
void __wrap_dsp_cycle(Dsp *dsp) {
  VoiceBefore b[8];
  for (int c = 0; c < 8; c++) {
    DspChannel *ch = &dsp->channel[c];
    b[c] = (VoiceBefore){ ch->gain, ch->adsrState, ch->gainMode, ch->useGain, ch->directGain, ch->keyOn };
  }
  __real_dsp_cycle(dsp);
  G.samples++;
  int voices = 0;
  for (int c = 0; c < 8; c++) {
    DspChannel *ch = &dsp->channel[c];
    // The increase modes wrap to 0 when they pass the maximum (zelda3's dsp.c); snesrev/sm clamps instead.
    if (b[c].state == 3 && b[c].use_gain && !b[c].direct && b[c].mode >= 2 && !b[c].key_on &&
        ch->adsrState == 3 && ch->gain == 0 && b[c].gain > 0x700) {
      G.gain_wraps++;
      g_frame_gain_wrap = true;
    }
    if (ch->gain == 0) continue;
    voices++;
    int mode;
    if (ch->adsrState == 4) mode = 1;
    else if (!ch->useGain) mode = 0;
    else if (ch->directGain) mode = 2;
    else mode = 3 + (ch->gainMode & 3);
    G.mode_samples[c][mode]++;
    g_frame_voice_modes |= 1u << mode;
    if (mode >= 5 && ch->gain >= 0x7e0) G.inc_at_top_samples++;
    if (ch->useNoise) G.noise_samples[c]++, g_frame_noise = true;
    if (c > 0 && ch->pitchModulation) G.pmod_samples[c]++, g_frame_pmod = true;
    if (ch->echoEnable) G.echo_voice_samples[c]++;
  }
  G.voices_hist[voices]++;
  if (dsp->mute) G.muted_samples++;
  if (dsp->echoWrites) {
    G.echo_write_samples++;
    if (dsp->echoDelay > G.max_echo_delay) G.max_echo_delay = dsp->echoDelay;
  }
  if (dsp->echoVolumeL || dsp->echoVolumeR) G.echo_vol_samples++, g_frame_echo = true;
  if (dsp->feedbackVolume) G.echo_fb_samples++;
  int j = 0;
  while (j < g_fir_count && memcmp(g_fir_sets[j], dsp->firValues, 8)) j++;
  if (j == g_fir_count && g_fir_count < 64) memcpy(g_fir_sets[g_fir_count++], dsp->firValues, 8);
}

// ---- Report -------------------------------------------------------------------------------------------------

void CensusEnd(const char *path) {
  FILE *f = fopen(path, "w");
  if (!f) { fprintf(stderr, "census: cannot write %s\n", path); exit(1); }
  for (int i = 0; i < kComboCap; i++) {
    Combo *c = &g_combos[i];
    if (!c->key) continue;
    fprintf(f, "K\t%d\t%llu\t%d", g_replay + 1, (unsigned long long)c->frames, c->first_frame);
    for (int k = 0; k < kMathKinds; k++) {
      CensusMathKind *m = &c->math.kind[k];
      fprintf(f, "\t%llu,%d,%d,%llu,%llu", (unsigned long long)m->pixels, m->max_operand, m->max_result,
              (unsigned long long)m->over31, (unsigned long long)m->over47);
    }
    fprintf(f, "\t%llu\t%llu\t%llu\t%s\n", (unsigned long long)c->sprite_conflict_frames,
            (unsigned long long)c->sprite_conflict_pixels, (unsigned long long)c->sprite_diff_pixels, c->key);
  }
#define GV(name, v) fprintf(f, "G\t%d\t%s\t%llu\n", g_replay + 1, name, (unsigned long long)(v))
  GV("frames", G.frames); GV("frames_all_blank", G.frames_all_blank); GV("frames_fade", G.frames_fade);
  GV("frames_bri0", G.frames_bri0); GV("lines_visible", G.lines_visible);
  char name[96];
  for (int m = 0; m < 8; m++) { snprintf(name, sizeof(name), "lines_mode%d", m); GV(name, G.lines_mode[m]); }
  for (int b = 0; b < kChg_Count; b++) { snprintf(name, sizeof(name), "frames_changed:%s", kChgNames[b]); GV(name, G.frames_changed[b]); }
  GV("frames_sprite_conflict", G.frames_sprite_conflict); GV("pixels_sprite_conflict", G.pixels_sprite_conflict);
  GV("frames_sprite_diff", G.frames_sprite_diff); GV("pixels_sprite_diff", G.pixels_sprite_diff);
  GV("lines_at_sprite_limit", G.lines_at_sprite_limit); GV("lines_at_tile_limit", G.lines_at_tile_limit);
  GV("max_sprites_on_line", G.max_sprites_on_line);
  for (int k = 0; k < kMathKinds; k++) {
    CensusMathKind *m = &g_tmath.kind[k];
    snprintf(name, sizeof(name), "math%d_frames", k); GV(name, G.frames_math_kind[k]);
    snprintf(name, sizeof(name), "math%d_pixels", k); GV(name, m->pixels);
    snprintf(name, sizeof(name), "math%d_max_operand", k); GV(name, m->max_operand);
    snprintf(name, sizeof(name), "math%d_max_result", k); GV(name, m->max_result);
    snprintf(name, sizeof(name), "math%d_over31", k); GV(name, m->over31);
    snprintf(name, sizeof(name), "math%d_over47", k); GV(name, m->over47);
  }
  GV("clipped_pixels", g_tmath.clipped_pixels);
  GV("samples", G.samples); GV("muted_samples", G.muted_samples);
  for (int v = 0; v <= 8; v++) { snprintf(name, sizeof(name), "voices%d_samples", v); GV(name, G.voices_hist[v]); }
  static const char *const kModes[7] = { "adsr", "release", "direct", "lin-dec", "exp-dec", "lin-inc", "bent-inc" };
  for (int c = 0; c < 8; c++) {
    for (int m = 0; m < 7; m++) { snprintf(name, sizeof(name), "voice%d_%s_samples", c, kModes[m]); GV(name, G.mode_samples[c][m]); }
    snprintf(name, sizeof(name), "voice%d_noise_samples", c); GV(name, G.noise_samples[c]);
    snprintf(name, sizeof(name), "voice%d_pmod_samples", c); GV(name, G.pmod_samples[c]);
    snprintf(name, sizeof(name), "voice%d_echo_samples", c); GV(name, G.echo_voice_samples[c]);
  }
  for (int m = 0; m < 7; m++) { snprintf(name, sizeof(name), "frames_%s", kModes[m]); GV(name, G.frames_voice_mode[m]); }
  GV("frames_noise", G.frames_noise); GV("frames_pmod", G.frames_pmod); GV("frames_echo", G.frames_echo);
  GV("echo_write_samples", G.echo_write_samples); GV("echo_vol_samples", G.echo_vol_samples);
  GV("echo_fb_samples", G.echo_fb_samples); GV("max_echo_delay", G.max_echo_delay);
  GV("gain_wraps", G.gain_wraps); GV("frames_gain_wrap", G.frames_gain_wrap);
  GV("inc_at_top_samples", G.inc_at_top_samples);
#undef GV
  for (int j = 0; j < g_fir_count; j++) {
    fprintf(f, "F\t%d", g_replay + 1);
    for (int k = 0; k < 8; k++) fprintf(f, "\t%d", g_fir_sets[j][k]);
    fputc('\n', f);
  }
  fclose(f);
}
