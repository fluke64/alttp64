// The snapshot check: is snes64/render/ppu_state.h a complete description of a frame?
//
// While the game draws a frame, the snapshot is taken as the shared renderer will take it (platform/ppu_capture.c):
// the state at the start of drawing, then the state at each line. After the frame, a second, fresh PPU model is
// given nothing but that snapshot, line by line, and draws the frame with the same reference renderer. If its
// pixels equal the game's own on every frame of every replay, the snapshot holds everything the reference renderer
// reads. The game's own pixels are untouched, so the harness's hash stream still matches golden.
//
// Hooks, by link-time wrapping (no upstream file changes; Makefile SNAP=1):
//   PpuBeginDrawing  the frame starts: take the start state, hash the PPU's memory
//   ppu_runLine      before line y (1-224) is drawn: take line y-1's state
//   ppu_write        count VRAM, CGRAM and OAM writes while lines are drawn
//
// Then the model: the shared frame builder (snes64/render/builder.c) turns the same snapshot into a draw list, the PC
// rasteriser (snes64/host/raster.c) executes it, and the picture is compared with the game's. Frames are counted as
// identical, as having rows the builder handed back (fallback, by reason), or as different; differences are grouped by
// the settings of the first different row. SNAP_DUMP=frame writes both pictures of that frame as PPM to SNAP_DUMP_DIR
// (default: the current folder); SNAP_OPS=frame prints that frame's draw list (and every 8th line's layer and window
// registers) to stderr; SNAP_FRAMES=file writes a line a frame (visible lines, cells decoded, bands, ops, mosaic rows).
//
// Also counted, for the renderer's design: bands (runs of identical lines) per frame, frames whose memory changed
// while lines were drawn (by register writes or otherwise: the memory is hashed at both ends), frames in which some
// line's brightness differs from the start's (zelda3 takes the brightness once a frame, the SNES per line), and
// frames whose first line differs from the start state.
//
// SNAP_WIDE=1: every frame is also drawn in the wide view (ppu_state.h, s64_view_t: 320 x 240, the SNES's screen in it at a place
// that changes every few frames, sometimes with black sides) by a second builder, and compared with zelda3's own wide drawing of
// the same lines (WideCheck). It changes nothing above.
//
// WIDE_VIEW=A-B[/STEP]: the frames A to B as the console's wide view shows them (platform/wide_view.c), every STEP-th written to
// SNAP_DUMP_DIR as view-rNN-fNNNNNNN.ppm.
//
// The model draws the list in the console's order (snes64/render/schedule.h): the drawing pass's steps, merged ops
// included; then the sub screen's ops the console skips (rows without colour math on the RSP) in their own order;
// then colour math and brightness. SNAP_UNSCHEDULED=1 draws the builder's order instead.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/types.h"
#include "src/zelda_rtl.h"
#include "src/sprite.h"
#include "snes/ppu.h"
#include "ppu_capture.h"
#include "wide_view.h"
#include "snapshot_check.h"
#include "../replay_hash.h"
#include "../../snes64/render/builder.h"
#include "../../snes64/render/schedule.h"
#include "../../snes64/host/raster.h"

void __real_PpuBeginDrawing(Ppu *ppu, uint8_t *pixels, size_t pitch, uint32_t render_flags);
void __real_ppu_runLine(Ppu *ppu, int line);
void __real_ppu_write(Ppu *ppu, uint8_t adr, uint8_t val);

enum { kW = 256, kH = 224 };

static int g_view_a = -1, g_view_b, g_view_step = 1;       // WIDE_VIEW=A-B[/STEP]: ViewDump
static const zn_wide_t *g_view;
static s64_frame_t g_frame;
static bool g_in_frame;
static uint32_t g_flags;
static uint64_t g_mem_hash_start;
static Ppu *g_q;                      // the second model, fed only the snapshot
static uint32_t g_out[kW * kH];
static uint32_t g_model[kW * kH];
static s64_builder_t *g_builder;
static int g_dump_frame = -1;
static int g_ops_frame = -1;
static bool g_unscheduled;
static s64_schedule_t g_sched;
static s64_op_t *g_sched_ops;

static char g_dump_dir[512];

typedef struct { char key[96]; uint64_t frames; int first; int first_row; } DiffKey;
enum { kMaxKeys = 256 };
static DiffKey g_keys[kMaxKeys];
static int g_nkeys;

typedef struct {
  int replay, frames;
  uint64_t checked, identical, mid_frame_writes, mem_changed, bri_differs, start_differs;
  uint64_t bands_total, lines_total;
  int bands_max, bands_max_at, first_bad;
  uint64_t bands_hist[6];             // 1, 2, 3-4, 5-16, 17-64, 65+
  uint64_t model_same, model_fallback, model_differs, model_overflow, fb_reason[5], ops_total;
  uint64_t m7_sprite12_over_bg, m7_sprite12_pixels;
  uint64_t cells_decoded, cells_kept, cells_memo, vram_words_changed, spr_decoded, spr_masked, spr_limit_lines, spr_eval_lines;
  int spr_decoded_max;
  uint32_t cells_max;   // zelda3 vs SNES mode 7 priority: would it show?
  int m7_first;
  uint64_t races, race_checks;        // OverlapCheck
  int first_race;
  int ops_max, model_first_bad;
  uint64_t sched_steps, sched_drawn, sched_states;   // the drawing pass: steps, ops drawn in it, state changes
  uint32_t units_max, mos_rows_max, span_max;          // memory a frame needs: plane units, mosaic rows, span bytes
  int units_max_at, mos_rows_max_at, span_max_at;
  uint64_t units_hist[33];
  // Mode 7 frames (a frame with a mode 7 line not in forced blank): those with lines of another mode too, and what
  // changed in mode 7's half of video RAM (words 0-16383) since the frame before, when that was a mode 7 frame.
  uint64_t m7_frames, m7_mixed, m7_follow, m7_follow_changed, m7_map_changed, m7_chr_changed;
  uint32_t m7_map_changed_max, m7_chr_changed_max, m7_mixed_units_max;
} SnapStats;
static uint16_t g_m7_prev[0x4000];    // mode 7's half of video RAM at the last frame, if that was a mode 7 frame
static bool g_m7_prev_valid;
static SnapStats S;

// Video RAM as the console's write watch reports it (platform/n64/glue.c, snes64/n64/vramwatch.c), found here by
// comparing: the NMI's uploads list the 64-word chunks they write (engine/src/nmi.c, vram_chunks), and everything else
// that writes video RAM is seen by the page. A word the NMI changed outside its listed chunks is a miss: on the
// console the renderer would keep the old one. The builder gets both, so it compares what the console compares.
void __real_Interrupt_NMI(uint16_t joypad_input);
static uint16_t g_vram_ref[0x8000];   // video RAM after the last NMI (or the last frame built)
static uint64_t g_nmi_chunks[8];
static uint32_t g_direct_pages;       // 4 KB pages changed outside the NMI since the last frame built
static uint64_t g_nmi_chunks_changed, g_nmi_chunks_missed, g_nmi_runs;

static void WatchDirect(const uint16_t *vram) {
  for (int p = 0; p < 16; p++)
    if (memcmp(vram + p * 2048, g_vram_ref + p * 2048, 4096))
      g_direct_pages |= 1u << p;
  memcpy(g_vram_ref, vram, sizeof(g_vram_ref));
}

void __wrap_Interrupt_NMI(uint16_t joypad_input) {
  WatchDirect(g_zenv.vram);
  uint64_t before[8];
  memcpy(before, g_nmi_chunks, sizeof(before));
  memset(g_nmi_chunks, 0, sizeof(g_nmi_chunks));    // this NMI's alone, for the check
  g_zenv.vram_chunks = g_nmi_chunks;
  __real_Interrupt_NMI(joypad_input);
  g_nmi_runs++;
  for (int c = 0; c < 512; c++) {
    if (!memcmp(g_zenv.vram + c * 64, g_vram_ref + c * 64, 128))
      continue;
    g_nmi_chunks_changed++;
    if (!(g_nmi_chunks[c >> 6] >> (c & 63) & 1) && !g_nmi_chunks_missed++)
      fprintf(stderr, "NMI: chunk %d (word %04x) changed and not listed, NMI %llu\n", c, c * 64, (unsigned long long)g_nmi_runs);
  }
  memcpy(g_vram_ref, g_zenv.vram, sizeof(g_vram_ref));
  for (int i = 0; i < 8; i++)
    g_nmi_chunks[i] |= before[i];
}

static uint64_t HashMem(const uint16_t *p, size_t n, uint64_t h) {
  for (size_t i = 0; i < n; i++)
    h = (h ^ p[i]) * 0x100000001B3ULL;
  return h;
}

static uint64_t MemHash(const Ppu *ppu) {
  uint64_t h = 0xCBF29CE484222325ULL;
  h = HashMem(ppu->vram, 0x8000, h);
  h = HashMem(ppu->cgram, 0x100, h);
  return HashMem(ppu->oam, 0x110, h);
}

void __wrap_PpuBeginDrawing(Ppu *ppu, uint8_t *pixels, size_t pitch, uint32_t render_flags) {
  memset(&g_frame, 0, sizeof(g_frame));
  g_frame.lines = kH;
  ZeldaCaptureLine(&g_frame.start, ppu);
  if (g_view_a >= 0) g_view = zn_wide_view();       // before the frame's own register writes, as on the console
  ZeldaCaptureMemory(&g_frame, ppu);
  g_flags = render_flags;
  g_in_frame = true;
  g_mem_hash_start = MemHash(ppu);
  __real_PpuBeginDrawing(ppu, pixels, pitch, render_flags);
}

void __wrap_ppu_runLine(Ppu *ppu, int line) {
  if (g_in_frame && line >= 1 && line <= kH) {
    ZeldaCaptureLine(&g_frame.line[line - 1], ppu);
    // What the console's capture knows from the writes (platform/n64/glue.c), here from the lines themselves: the
    // builder must draw the same with it as without.
    if (line > 1) {
      const s64_line_t *a = &g_frame.line[line - 1], *b = a - 1;
      g_frame.same[line - 1] = (uint8_t)((s64_line_same(a, b) ? S64_SAME_ALL : 0) |
                                         (s64_line_same_but_m7(a, b) ? S64_SAME_BUT_M7 : 0) |
                                         (s64_line_same_but_hofs(a, b) ? S64_SAME_BUT_HOFS : 0));
    }
  }
  __real_ppu_runLine(ppu, line);
}

void __wrap_ppu_write(Ppu *ppu, uint8_t adr, uint8_t val) {
  if (g_in_frame && (adr == 0x04 || adr == 0x18 || adr == 0x19 || adr == 0x22))
    g_frame.mid_frame_writes++;
  __real_ppu_write(ppu, adr, val);
}

// The inverse of ZeldaCaptureLine: set the model's fields from a snapshot line.
static void ApplyLine(Ppu *q, const s64_line_t *l) {
  for (int i = 0; i < 4; i++) {
    BgLayer *b = &q->bgLayer[i];
    b->hScroll = l->bg[i].hofs;
    b->vScroll = l->bg[i].vofs;
    b->tilemapAdr = s64_map_base(&l->bg[i]);
    b->tilemapWider = l->bg[i].sc & 1;
    b->tilemapHigher = (l->bg[i].sc & 2) != 0;
    b->tileAdr = l->bg[i].nba;
  }
  for (int i = 0; i < 6; i++)
    q->m7matrix[i] = l->m7[i];
  q->m7matrix[6] = (int16_t)l->m7hofs;
  q->m7matrix[7] = (int16_t)l->m7vofs;
  q->forcedBlank = (l->inidisp & 0x80) != 0;
  q->brightness = l->inidisp & 15;
  q->mode = l->bgmode & 7;
  q->mosaicSize = (l->mosaic >> 4) + 1;
  q->mosaicEnabled = q->mosaicSize > 1 ? l->mosaic : 0;   // as ppu_write keeps it
  q->m7largeField = (l->m7sel & 0x80) != 0;
  q->m7charFill = (l->m7sel & 0x40) != 0;
  q->m7yFlip = (l->m7sel & 2) != 0;
  q->m7xFlip = (l->m7sel & 1) != 0;
  q->windowsel = l->w12sel | l->w34sel << 8 | (uint32_t)l->wobjsel << 16;
  q->window1left = l->wh0;
  q->window1right = l->wh1;
  q->window2left = l->wh2;
  q->window2right = l->wh3;
  q->screenEnabled[0] = l->tm;
  q->screenEnabled[1] = l->ts;
  q->screenWindowed[0] = l->tmw;
  q->screenWindowed[1] = l->tsw;
  q->clipMode = l->cgwsel >> 6;
  q->preventMathMode = (l->cgwsel >> 4) & 3;
  q->addSubscreen = (l->cgwsel & 2) != 0;
  q->subtractColor = (l->cgadsub & 0x80) != 0;
  q->halfColor = (l->cgadsub & 0x40) != 0;
  q->mathEnabled = l->cgadsub & 0x3f;
  q->fixedColorR = l->coldata[0];
  q->fixedColorG = l->coldata[1];
  q->fixedColorB = l->coldata[2];
  q->objSize = l->obsel >> 5;
  q->objTileAdr1 = (uint16_t)((l->obsel & 7) << 13);
  q->objTileAdr2 = (uint16_t)(q->objTileAdr1 + ((((l->obsel >> 3) & 3) + 1) << 12));
  q->m7extBg_always_zero = (l->setini & 0x40) != 0;
}

static void WritePpm(const char *path, const uint32_t *px) {
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", kW, kH);
  for (int i = 0; i < kW * kH; i++) {
    uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

static void LineKey(const s64_line_t *l, char *out, size_t n) {
  snprintf(out, n, "m%d%s tm%02x ts%02x tmw%02x tsw%02x cgwsel%02x cgadsub%02x win%02x%02x%02x mos%02x bri%d%s",
           s64_mode(l), (l->bgmode & 8) ? "+" : "", l->tm, l->ts, l->tmw, l->tsw, l->cgwsel, l->cgadsub, l->w12sel,
           l->w34sel, l->wobjsel, l->mosaic, s64_brightness(l), s64_forced_blank(l) ? " blank" : "");
}

// The list in the console's order (see the top).
// The ops the drawing pass may take (s64_sched_need). A kind missing here is drawn twice, the second time over
// everything.
static bool PassKind(int kind) {
  return kind == S64_OP_FILL || kind == S64_OP_PLANE || kind == S64_OP_IMAGE || kind == S64_OP_SCALED ||
         kind == S64_OP_MOSAIC;
}

static void Scheduled(int frame, const s64_drawlist_t *dl, s64_drawlist_t *out) {
  if (!g_sched.steps) {
    g_sched.cap = 1 << 16;
    g_sched.steps = malloc(sizeof(s64_step_t) * g_sched.cap);
    g_sched_ops = malloc(sizeof(s64_op_t) * g_sched.cap);
  }
  s64_schedule(&g_sched, dl);
  *out = *dl;
  out->ops = g_sched_ops;
  out->n = 0;
  for (int i = 0; i < g_sched.n; i++) {
    s64_op_t op = dl->ops[g_sched.steps[i].op];
    op.y1 = g_sched.steps[i].y1;
    out->ops[out->n++] = op;
  }
  for (int c = 0; c < dl->nbands; c++) {
    for (int k = dl->band[c].first; k < dl->band[c + 1].first; k++) {
      const s64_op_t *op = &dl->ops[k];
      if (PassKind(op->kind) &&
          !s64_sched_need(op, dl->band[c].math)) {
        S.sched_drawn--;
        out->ops[out->n++] = *op;
      }
    }
  }
  for (int k = 0; k < dl->n; k++) {
    const s64_op_t *op = &dl->ops[k];
    if (!PassKind(op->kind))
      out->ops[out->n++] = *op;
    else S.sched_drawn++;
  }
  if (frame == g_ops_frame) {
    fprintf(stderr, "STEPS frame %d: %d steps, %d merged, %d states\n", frame, g_sched.n, g_sched.merged, g_sched.states);
    for (int i = 0; i < g_sched.n; i++)
      fprintf(stderr, "%4d op %4d need %d rows %3d-%3d\n", i, g_sched.steps[i].op, g_sched.steps[i].need,
              dl->ops[g_sched.steps[i].op].y0, g_sched.steps[i].y1);
  }
  S.sched_steps += g_sched.n;
  S.sched_states += g_sched.states;
}

static FILE *g_frames_out;      // SNAP_FRAMES

/*
 * The overlap (builder.h): the console builds a frame while the RDP still draws the one before, so the build must write
 * nothing that one's list reads, until it has called wait_drawn or returned. ares draws at once and cannot show such a
 * write; so here: each frame's list, and all of the builder's that it points to except the texels, is copied, and drawn
 * again when the next build first says "drawn". It must give the same picture.
 */
/* The console's RSP writes a frame's cells after the build has gone on (s64_planes_put_by): here as late as it may, just
 * before the frame is drawn, or when the builder waits for them. */
static struct { const uint32_t *jobs; int n; const uint64_t *images; uint8_t *slab; } g_put;

static void PutRun(void) {
  for (int i = 0; i < g_put.n; i++) {
    uint32_t j = g_put.jobs[i];
    for (int r = 0; r < 8; r++)
      memcpy(g_put.slab + (j & 0xfffff) * 8 + r * (j >> 20 & 1 ? 512 : 256), g_put.images + (j >> 21) * 8 + r, 8);
  }
  g_put.n = 0;
}

static void PutCells(const uint32_t *jobs, int n, const uint64_t *images, uint8_t *slab) {
  if (g_put.n) s64_fail("snapshot_check: a second put before the first was waited for");
  g_put.jobs = jobs, g_put.n = n, g_put.images = images, g_put.slab = slab;
}

static struct {
  bool valid;
  int frame, n, cap, lines;
  s64_op_t *ops;
  s64_sample_t samples[S64_MOS_JOBS];
  s64_drawlist_t dl;
  s64_plane_t planes[S64_PLANES];
  uint16_t hofs[4][S64_MAX_LINES], cgram[256];
  uint32_t pic[kW * kH], again[kW * kH];
} g_over;

static void OverlapKeep(int frame, const s64_drawlist_t *dl) {
  if (g_over.cap < dl->n) g_over.ops = realloc(g_over.ops, sizeof(s64_op_t) * (g_over.cap = dl->n * 2));
  memcpy(g_over.ops, dl->ops, sizeof(s64_op_t) * dl->n);
  memcpy(g_over.planes, g_builder->planes.planes, sizeof(g_over.planes));
  memcpy(g_over.hofs, g_builder->hofs, sizeof(g_over.hofs));
  memcpy(g_over.cgram, g_frame.cgram, sizeof(g_over.cgram));
  memcpy(g_over.pic, g_model, sizeof(g_over.pic));
  for (int k = 0; k < dl->n; k++) {
    s64_op_t *op = &g_over.ops[k];
    if (op->kind != S64_OP_PLANE) continue;
    op->plane.plane = g_over.planes + (op->plane.plane - g_builder->planes.planes);
    if (op->plane.lines) op->plane.lines = g_over.hofs[0] + (op->plane.lines - g_builder->hofs[0]);
  }
  memcpy(g_over.samples, dl->samples, sizeof(s64_sample_t) * dl->nsamples);
  for (int k = 0; k < dl->nsamples; k++)
    g_over.samples[k].plane = g_over.planes + (dl->samples[k].plane - g_builder->planes.planes);
  g_over.dl = *dl;
  g_over.dl.ops = g_over.ops;
  g_over.dl.samples = g_over.samples;
  g_over.lines = g_frame.lines;
  g_over.frame = frame;
  g_over.valid = true;
}

static void OverlapCheck(void *ctx) {     // the builder's wait_drawn, and after each build that did not call it
  (void)ctx;
  if (!g_over.valid) return;
  g_over.valid = false;
  s64_raster(&g_over.dl, g_over.cgram, kW, g_over.lines, g_over.again);
  S.race_checks++;
  if (memcmp(g_over.again, g_over.pic, sizeof(uint32_t) * kW * g_over.lines) && !S.races++) S.first_race = g_over.frame;
}

static const uint16_t *g_idle_vram;   // SnapFrameEnd: cells decoded ahead, as in the console's idle time (SNAP_IDLE, 600)

static int g_model_ops;                             // the last frame's drawing operations, as the SNES shows it (WIDE_COST)

static void ModelCheck(int frame, const uint32_t *pixels) {
  s64_drawlist_t dl;
  g_builder->mosaic_old_path = !(g_flags & kPpuRenderFlags_NewRenderer);   // the reference path being compared
  uint64_t cells0 = g_builder->planes.cells_decoded, kept0 = g_builder->planes.cells_kept, memo0 = g_builder->planes.cells_memo;
  bool m7_frame = false, other_mode = false;
  for (int y = 0; y < g_frame.lines; y++) {
    const s64_line_t *l = &g_frame.line[y];
    if (s64_forced_blank(l)) continue;
    if (s64_mode(l) == 7) m7_frame = true; else other_mode = true;
  }
  if (m7_frame) {
    S.m7_frames++;
    if (g_m7_prev_valid) {
      uint32_t map = 0, chr = 0;
      for (int t = 0; t < 256; t++) {     // a tile's 64 pixels: the high bytes of words 64 t to 64 t + 63
        bool changed = false;
        for (int w = t * 64; w < t * 64 + 64; w++) {
          if ((g_frame.vram[w] ^ g_m7_prev[w]) & 0xff) map++;
          changed |= ((g_frame.vram[w] ^ g_m7_prev[w]) & 0xff00) != 0;
        }
        chr += changed;
      }
      S.m7_follow++;
      S.m7_follow_changed += map || chr;
      S.m7_map_changed += map;
      S.m7_chr_changed += chr;
      if (map > S.m7_map_changed_max) S.m7_map_changed_max = map;
      if (chr > S.m7_chr_changed_max) S.m7_chr_changed_max = chr;
    }
    memcpy(g_m7_prev, g_frame.vram, sizeof(g_m7_prev));
  }
  g_m7_prev_valid = m7_frame;
  WatchDirect(g_frame.vram);
  g_frame.vram_same_pages = ~g_direct_pages & 0xFFFF;
  memcpy(g_frame.vram_nmi_chunks, g_nmi_chunks, sizeof(g_nmi_chunks));
  g_direct_pages = 0;
  memset(g_nmi_chunks, 0, sizeof(g_nmi_chunks));
  s64_build_frame(g_builder, &g_frame, &dl);
  OverlapCheck(NULL);
  s64_build_finish(g_builder);    // the cells the build deferred (overlap, as on the console)
  g_model_ops = dl.n;
  PutRun();
  g_idle_vram = g_frame.vram;
  if (frame == g_ops_frame) {     // SNAP_OPS=frame: that frame's draw list on stderr
    static const char *const kKind[] = { "?", "FILL", "PLANE", "IMAGE", "MATH", "BRIGHT", "FALLBACK", "SCALED" };
    fprintf(stderr, "OPS frame %d: %d ops\n", frame, dl.n);
    for (int y = 0; y < g_frame.lines; y += 8) {   // the lines' layer and window registers, every 8th
      const s64_line_t *l = &g_frame.line[y];
      fprintf(stderr, "LINE %3d tm %02x tmw %02x ts %02x tsw %02x w12 %02x w34 %02x wobj %02x wh %3d %3d %3d %3d "
              "log %02x %02x cgwsel %02x cgadsub %02x mode %d\n", y, l->tm, l->tmw, l->ts, l->tsw, l->w12sel, l->w34sel,
              l->wobjsel, l->wh0, l->wh1, l->wh2, l->wh3, l->wbglog, l->wobjlog, l->cgwsel, l->cgadsub, s64_mode(l));
    }
    for (int k = 0; k < dl.n; k++) {
      const s64_op_t *op = &dl.ops[k];
      fprintf(stderr, "%4d %-8s %s m%d x %3d-%3d y %3d-%3d", k, kKind[op->kind < 8 ? op->kind : 0],
              op->target ? "sub " : "main", op->mark, op->x0, op->x1, op->y0, op->y1);
      if (op->kind == S64_OP_FILL) fprintf(stderr, " colour %04x", op->fill.color);
      if (op->kind == S64_OP_PLANE) fprintf(stderr, " plane %p uv %d,%d%s", (const void *)op->plane.plane, op->plane.u, op->plane.v, op->plane.lines ? " lines" : "");
      if (op->kind == S64_OP_IMAGE)
        fprintf(stderr, " image %p stride %d uv %d,%d", (const void *)op->image.texels, op->image.stride, op->image.u, op->image.v);
      if (op->kind == S64_OP_MATH)
        fprintf(stderr, " effect %d clip_only %d sub %d half %d", op->math.effect, op->math.clip_only, op->math.subtract, op->math.half);
      if (op->kind == S64_OP_BRIGHTNESS) fprintf(stderr, " level %d", op->brightness.level);
      if (op->kind == S64_OP_SCALED) fprintf(stderr, " w %d s %d/256 ds %d/256", op->scaled.w, op->scaled.s, op->scaled.ds);
      fputc('\n', stderr);
    }
  }
  uint32_t cells = (uint32_t)(g_builder->planes.cells_decoded - cells0);
  uint32_t kept = (uint32_t)(g_builder->planes.cells_kept - kept0);
  uint32_t memo = (uint32_t)(g_builder->planes.cells_memo - memo0);
  static uint64_t mops0, mxops0;
  uint32_t mops = (uint32_t)(g_builder->mos_ops - mops0), mxops = (uint32_t)(g_builder->mos_ops_across - mxops0);
  mops0 = g_builder->mos_ops;
  mxops0 = g_builder->mos_ops_across;
  if (g_frames_out) {             // SNAP_FRAMES=file: one line a frame, for the console's slow frames
    int vis = 0, nb = 0;
    for (int c = 0; c < dl.nbands; c++) {
      nb++;
      if (dl.band[c].level > 0)
        for (int y = dl.band[c].y0; y < dl.band[c].y1; y++)
          vis += !s64_forced_blank(&g_frame.line[y]);
    }
    int hmoves = 0;                 // lines whose horizontal scrolls differ from the line above's
    for (int y = 1; y < g_frame.lines; y++)
      for (int i = 0; i < 3; i++)
        if (g_frame.line[y].bg[i].hofs != g_frame.line[y - 1].bg[i].hofs) { hmoves++; break; }
    fprintf(g_frames_out, "%d vis %d cells %u bands %d ops %d mos %d span %d words %u kept %u memo %u mops %u across %u | y112 bri %d tm %02x ts %02x tmw %02x wh %d-%d bg1 %d,%d sc %02x bg2 %d,%d sc %02x nba %x hmoves %d\n", frame,
            vis, cells, nb, dl.n, g_builder->mos_rows, g_builder->span_bytes, (unsigned)g_builder->planes.words_changed, kept,
            memo, mops, mxops, s64_forced_blank(&g_frame.line[112]) ? -1 : s64_brightness(&g_frame.line[112]),
            g_frame.line[112].tm, g_frame.line[112].ts, g_frame.line[112].tmw, g_frame.line[112].wh0, g_frame.line[112].wh1,
            g_frame.line[112].bg[0].hofs, g_frame.line[112].bg[0].vofs, g_frame.line[112].bg[0].sc,
            g_frame.line[112].bg[1].hofs, g_frame.line[112].bg[1].vofs, g_frame.line[112].bg[1].sc, g_frame.line[112].bg[0].nba, hmoves);
  }
  S.cells_decoded += cells;
  S.cells_kept += kept;
  S.cells_memo += memo;
  if (cells > S.cells_max) S.cells_max = cells;
  S.vram_words_changed += g_builder->planes.words_changed;
  if (g_builder->plane_units > S.units_max) S.units_max = g_builder->plane_units, S.units_max_at = frame;
  if (g_builder->mos_rows > S.mos_rows_max) S.mos_rows_max = g_builder->mos_rows, S.mos_rows_max_at = frame;
  if (g_builder->span_bytes > S.span_max) S.span_max = g_builder->span_bytes, S.span_max_at = frame;
  S.units_hist[g_builder->plane_units < 32 ? g_builder->plane_units : 32]++;
  if (m7_frame && other_mode) {
    S.m7_mixed++;
    if (g_builder->plane_units > S.m7_mixed_units_max) S.m7_mixed_units_max = g_builder->plane_units;
  }
  S.spr_decoded += g_builder->sprites.decoded;
  if (g_builder->sprites.decoded > S.spr_decoded_max) S.spr_decoded_max = g_builder->sprites.decoded;
  S.spr_masked += g_builder->sprites.masked_count;
  S.spr_limit_lines += g_builder->sprites.limit_lines;
  S.spr_eval_lines += g_builder->sprites.eval_lines;
  S.ops_total += dl.n;
  if (dl.n > S.ops_max) S.ops_max = dl.n;
  if (dl.overflow) { S.model_overflow++; s64_raster_samples(&dl); return; }
  // Mode 7: pixels where a class 1 or 2 sprite (on the main screen) meets an opaque BG1 pixel. zelda3 draws BG1 there,
  // the SNES the sprite. Counted before the comparison, on the builder's own sprite images and mode 7 lines.
  {
    uint64_t px = 0;
    for (int y = 0; y < g_frame.lines; y++) {
      const s64_line_t *l = &g_frame.line[y];
      if (s64_forced_blank(l) || s64_mode(l) != 7 || (l->tm & 0x11) != 0x11) continue;
      for (int i = 0; i < 128; i++) {
        const s64_sprite_t *sp = &g_builder->sprites.spr[i];
        if (!sp->shown || (sp->cls != 1 && sp->cls != 2)) continue;
        int row = (y - sp->y) & 0xff;
        if (row >= sp->size) continue;
        for (int c = 0; c < sp->size; c++) {
          int x = sp->x + c;
          if (x >= 0 && x < 256 && sp->image[row * sp->size + c] && g_builder->m7_seen[y][x]) px++;
        }
      }
    }
    if (px) { S.m7_sprite12_over_bg++; S.m7_sprite12_pixels += px; if (S.m7_first < 0) S.m7_first = frame; }
  }
  if (g_unscheduled) {
    s64_raster(&dl, g_frame.cgram, kW, g_frame.lines, g_model);
    OverlapKeep(frame, &dl);
  } else {
    s64_drawlist_t sl;
    Scheduled(frame, &dl, &sl);
    s64_raster(&sl, g_frame.cgram, kW, g_frame.lines, g_model);
    OverlapKeep(frame, &sl);
  }
  if (frame == g_dump_frame) {
    char p[700];
    snprintf(p, sizeof(p), "%s/model-r%02d-f%07d.ppm", g_dump_dir, S.replay + 1, frame); WritePpm(p, g_model);
    snprintf(p, sizeof(p), "%s/real-r%02d-f%07d.ppm", g_dump_dir, S.replay + 1, frame); WritePpm(p, pixels);
  }
  if (dl.fallback_rows) {
    S.model_fallback++;
    for (int k = 0; k < dl.n; k++)
      if (dl.ops[k].kind == S64_OP_FALLBACK && dl.ops[k].fallback.reason < 5) { S.fb_reason[dl.ops[k].fallback.reason]++; break; }
    return;
  }
  int bad_row = -1;
  for (int i = 0; i < kW * kH; i++) {
    if ((g_model[i] ^ pixels[i]) & 0xffffff) { bad_row = i / kW; break; }
  }
  if (bad_row < 0) { S.model_same++; return; }
  S.model_differs++;
  if (S.model_first_bad < 0) S.model_first_bad = frame;
  char key[96];
  LineKey(&g_frame.line[bad_row], key, sizeof(key));
  for (int k = 0; k < g_nkeys; k++) {
    if (!strcmp(g_keys[k].key, key)) { g_keys[k].frames++; return; }
  }
  if (g_nkeys < kMaxKeys) {
    DiffKey *dk = &g_keys[g_nkeys++];
    snprintf(dk->key, sizeof(dk->key), "%s", key);
    dk->frames = 1, dk->first = frame, dk->first_row = bad_row;
  }
}

// ---- The wide view (SNAP_WIDE=1) ----

enum { kVW = 320, kVH = 240, kRefX = 96 };
static bool g_wide;
static s64_builder_t *g_wide_builder;
static s64_frame_t g_wide_frame;
static uint32_t g_wide_pic[kVW * kVH];
static Ppu *g_qw;
static struct { uint64_t frames, same, differs, rows, rows_narrow, rows_skipped, ops, cells, fallback; int first_bad, first_row, first_col; } W;

static bool WindowsOn(const s64_line_t *l) { return ((l->w12sel | l->w34sel | l->wobjsel) & 0xaa) != 0; }

// A window that touches the SNES screen's edge goes on past it in the builder, not in zelda3: such a row is compared inside only.
static bool WindowAtEdge(const s64_line_t *l) {
  int on = l->w12sel | l->w34sel | l->wobjsel;
  return ((on & 0x22) && l->wh0 <= l->wh1 && (l->wh0 == 0 || l->wh1 == 255)) ||
         ((on & 0x88) && l->wh2 <= l->wh3 && (l->wh2 == 0 || l->wh3 == 255));
}

static void WideOam(uint16_t *to, const uint16_t *oam, int oy) {    // sprites oy rows further down; the hidden ones stay hidden
  memcpy(to, oam, 0x110 * 2);
  for (int i = 0; i < 0x100; i += 2)
    if (oam[i] >> 8 != 0xf0) {
      int y = (oam[i] >> 8) + oy;       // (one below the picture: not at its top again)
      to[i] = (uint16_t)((oam[i] & 0xff) | (oam[i] >> 8 < 0xf0 && y >= kVH ? 0xf0 : y & 0xff) << 8);
    }
}

// Mode 7's rows, whose sprites stay where they are: those the game hides (y 0xf0) and those below the picture would show in the
// rows above the SNES's screen, whose numbers are theirs less 256.
static void HiddenAside(uint16_t *oam, int oy) {
  for (int i = 0; i < 128; i++)
    if (oam[i * 2] >> 8 <= 0xf0 && (oam[i * 2] >> 8) + oy >= kVH)
      oam[i * 2] = 0xf000, oam[0x100 + (i >> 3)] |= (uint16_t)(1 << (i & 7) * 2);   // x -256
}

static void WideCheck(int frame) {
  static const int16_t kViews[][4] = {      // ox, oy, x0, x1
    { 32, 8, 0, 320 }, { 32, 0, 0, 320 }, { 0, 8, 0, 320 }, { 64, 16, 0, 320 }, { 40, 8, 0, 320 }, { 27, 3, 0, 320 },
    { 32, 8, 32, 288 }, { 32, 8, 16, 301 }, { 53, 11, 0, 320 }, { 32, 8, 0, 288 },
  };
  s64_frame_t *w = &g_wide_frame;
  bool mosaic = false, mode7 = false;
  for (int y = 0; y < g_frame.lines; y++) {
    const s64_line_t *l = &g_frame.line[y];
    if (s64_forced_blank(l)) continue;
    mosaic |= (l->mosaic >> 4) && (l->mosaic & 15);
    mode7 |= s64_mode(l) == 7;
  }
  const int16_t *v = kViews[frame / 5 % (sizeof(kViews) / sizeof(kViews[0]))];
  int ox = v[0], oy = v[1], x0 = v[2], x1 = v[3];
  if (mode7) ox &= ~7;
  if (mosaic) {                       // zelda3 reads before its table at columns left of the SNES's screen
    ox = 0, x0 = 0, x1 = kVW;
    if (mode7) oy = 0;
  }
  if (x0 > ox) x0 = ox;
  if (x1 < ox + 256) x1 = ox + 256;
  bool bg3_short = frame / 50 & 1;
  *w = g_frame;
  w->lines = kVH;
  w->view = (s64_view_t){ kVW, (int16_t)x0, (int16_t)x1, (int16_t)ox, (int16_t)(ox + 256), (int16_t)(bg3_short ? oy : 0),
                          (int16_t)(bg3_short ? oy + kH : kVH), (int16_t)ox, (int16_t)oy };
  for (int r = 0; r < kVH; r++) {
    int y = r - oy < 0 ? 0 : r - oy > kH - 1 ? kH - 1 : r - oy;
    s64_line_t *l = &w->line[r];
    *l = g_frame.line[y];
    for (int i = 0; i < 4; i++) {
      l->bg[i].hofs = (l->bg[i].hofs - ox) & 0x3ff;
      l->bg[i].vofs = (l->bg[i].vofs - oy) & 0x3ff;
    }
    w->same[r] = r == 0 ? 0 : r <= oy || r > oy + kH - 1 ? S64_SAME_ALL | S64_SAME_BUT_M7 | S64_SAME_BUT_HOFS : g_frame.same[y];
  }
  uint64_t cells0 = g_wide_builder->planes.cells_decoded;
  s64_drawlist_t dl, sl;
  s64_build_frame(g_wide_builder, w, &dl);
  s64_build_finish(g_wide_builder);
  W.frames++;
  W.cells += g_wide_builder->planes.cells_decoded - cells0;
  W.ops += dl.n;
  s64_raster_samples(&dl);
  if (dl.fallback_rows || dl.overflow) { W.fallback++; return; }
  SnapStats keep = S;                 // the drawing pass's counts are the normal picture's
  Scheduled(-2, &dl, &sl);
  S = keep;
  s64_raster(&sl, w->cgram, kVW, kVH, g_wide_pic);

  static uint32_t ref[256 + 2 * kRefX];
  static uint16_t oam[2][0x110];
  WideOam(oam[0], g_frame.oam, oy);
  memcpy(oam[1], g_frame.oam, sizeof(oam[1]));
  HiddenAside(oam[1], oy);
  memcpy(g_qw->vram, g_frame.vram, 0x8000 * 2);
  memcpy(g_qw->cgram, g_frame.cgram, 0x100 * 2);
  ApplyLine(g_qw, &g_frame.start);
  __real_PpuBeginDrawing(g_qw, (uint8_t *)ref, sizeof(ref), g_flags | kPpuRenderFlags_NoSpriteLimits);
  g_qw->extraLeftCur = ox - x0;
  g_qw->extraRightCur = x1 - ox - 256;
  g_qw->extraBottomCur = 16;
  int bad_row = -1, bad_col = -1, have = -1;
  for (int r = 0; r < kVH && bad_row < 0; r++) {
    int y = r - oy < 0 ? 0 : r - oy > kH - 1 ? kH - 1 : r - oy;
    s64_line_t l = g_frame.line[y];
    bool m7 = s64_mode(&l) == 7 && !s64_forced_blank(&l);
    int line = m7 ? r + 1 - oy : r + 1;           // mode 7 counts from the SNES's screen
    if (!m7)
      for (int i = 0; i < 4; i++) l.bg[i].vofs = (l.bg[i].vofs - oy) & 0x3ff;
    if (bg3_short && (r < oy || r >= oy + kH)) l.tm &= ~4, l.ts &= ~4;
    if (line == 0) { W.rows_skipped++; continue; }    // ppu_runLine draws no line 0
    if (have != m7) memcpy(g_qw->oam, oam[m7], sizeof(oam[0])), have = m7;
    ApplyLine(g_qw, &l);
    g_qw->renderBuffer = (uint8_t *)ref - (size_t)((uint32_t)(line - 1) * (uint32_t)sizeof(ref));
    __real_ppu_runLine(g_qw, line);
    int a = 0, b = kVW;
    if (WindowsOn(&l) && WindowAtEdge(&l)) a = ox, b = ox + 256, W.rows_narrow++;
    // zelda3's mosaic goes on to the next page of the tile map once a line: enough for 256 columns, not always for more.
    if (l.mosaic >> 4 && !m7)
      for (int i = 0; i < 3; i++)
        if ((l.mosaic >> i & 1) && b > 512 - (l.bg[i].hofs & 255)) b = 512 - (l.bg[i].hofs & 255);
    W.rows++;
    const uint32_t *p = g_wide_pic + r * kVW, *q = ref + kRefX - ox;
    for (int c = a; c < b; c++)
      if ((p[c] ^ q[c]) & 0xffffff) { bad_row = r, bad_col = c; break; }
    if (bad_row >= 0 && W.differs < 3) {
      fprintf(stderr, "ours / zelda3's from there:");
      for (int c = bad_col; c < bad_col + 12 && c < kVW; c++) fprintf(stderr, " %06x/%06x", p[c] & 0xffffff, q[c] & 0xffffff);
      fputc('\n', stderr);
      for (int k = 0; k < sl.n; k++) {
        const s64_op_t *op = &sl.ops[k];
        if (op->y0 <= r && r < op->y1 && op->x0 <= bad_col && bad_col < op->x1)
          fprintf(stderr, "  op %d kind %d target %d mark %d x %d-%d y %d-%d\n", k, op->kind, op->target, op->mark, op->x0, op->x1, op->y0, op->y1);
      }
    }
  }
  if (frame == g_dump_frame) {
    char p[700];
    snprintf(p, sizeof(p), "%s/wide-r%02d-f%07d.ppm", g_dump_dir, S.replay + 1, frame);
    FILE *f = fopen(p, "wb");
    fprintf(f, "P6\n%d %d\n255\n", kVW, kVH);
    for (int i = 0; i < kVW * kVH; i++)
      fputc(g_wide_pic[i] >> 16 & 255, f), fputc(g_wide_pic[i] >> 8 & 255, f), fputc(g_wide_pic[i] & 255, f);
    fclose(f);
  }
  if (bad_row < 0) { W.same++; return; }
  if (!W.differs++) W.first_bad = frame, W.first_row = bad_row, W.first_col = bad_col;
  if (W.differs <= 10) {
    char key[160];
    LineKey(&w->line[bad_row], key, sizeof(key));
    fprintf(stderr, "WIDE frame %d row %d col %d (view %d,%d show %d-%d) wh %d-%d %d-%d: %s\n", frame, bad_row, bad_col, ox, oy, x0, x1,
            w->line[bad_row].wh0, w->line[bad_row].wh1, w->line[bad_row].wh2, w->line[bad_row].wh3, key);
  }
}

// The wide view as the console makes it (WIDE_VIEW).

static void ViewDump(int frame) {
  const zn_wide_t *v = g_view;
  if (g_view_a < 0 || frame < g_view_a || frame > g_view_b)
    return;
  s64_frame_t *w = &g_wide_frame;
  *w = g_frame;
  for (int y = 0; y < kH; y++) {
    w->line[y + v->view.oy] = g_frame.line[y];
    zn_wide_line(v, &w->line[y + v->view.oy]);
    w->same[y + v->view.oy] = g_frame.same[y];
  }
  zn_wide_finish(v, w);
  for (int r = 1; r < kWideH; r++)
    if ((w->same[r] & S64_SAME_ALL) && !s64_line_same(&w->line[r], &w->line[r - 1])) {
      fprintf(stderr, "wide view: frame %d row %d is said to be the row above, and is not\n", frame, r);
      exit(1);
    }
  s64_drawlist_t dl;
  s64_build_frame(g_wide_builder, w, &dl);
  s64_build_finish(g_wide_builder);
  s64_raster_samples(&dl);
  if (getenv("WIDE_COST")) {                        // what the wide view costs beside the SNES's own: bands and operations, where far more
    static long long ops, wide_ops, n;
    static struct { int first, frames; } seen[32][64];    // and which of the game's modules the recording has, to look at
    if (!seen[main_module_index & 31][submodule_index & 63].frames++)
      seen[main_module_index & 31][submodule_index & 63].first = frame;
    ops += g_model_ops, wide_ops += dl.n, n++;
    if (g_wide_builder->bands > 2 * g_builder->bands + 6 || dl.n > 2 * g_model_ops + 40)
      printf("COST %d module %d/%d: bands %d, ops %d; the SNES's %d, %d\n", frame, main_module_index, submodule_index,
             (int)g_wide_builder->bands, dl.n, (int)g_builder->bands, g_model_ops);
    if (frame == g_view_b || frame + 1 == S.frames) {
      printf("COST all: %lld frames, ops a frame %.1f, the SNES's %.1f\n", n, (double)wide_ops / n, (double)ops / n);
      for (int m = 0; m < 32 * 64; m++)
        if (seen[m / 64][m % 64].frames)
          printf("SEEN COST module %d/%d: %d frames from %d\n", m / 64, m % 64, seen[m / 64][m % 64].frames, seen[m / 64][m % 64].first);
    }
    return;
  }
  if ((frame - g_view_a) % g_view_step) return;
  s64_raster(&dl, w->cgram, kWideW, kWideH, g_wide_pic);
  if (getenv("WIDE_HASH")) {                        // as the console's replay test prints them (replay.c, vmode=3)
    static uint16_t cut[kWideW * kWideH];
    for (int i = 0; i < kWideW * kWideH; i++)
      cut[i] = (uint16_t)((g_wide_pic[i] >> 19 & 31) | (g_wide_pic[i] >> 11 & 31) << 5 | (g_wide_pic[i] >> 3 & 31) << 10);
    printf("H15 %07d %016llx\n", frame, (unsigned long long)HashU16(cut, kWideW * kWideH));
    return;
  }
  char p[700];
  snprintf(p, sizeof(p), "%s/view-r%02d-f%07d.ppm", g_dump_dir, S.replay + 1, frame);
  FILE *f = fopen(p, "wb");
  if (!f) { fprintf(stderr, "cannot write %s\n", p); exit(1); }
  fprintf(f, "P6\n%d %d\n255\n", kWideW, kWideH);
  for (int i = 0; i < kWideW * kWideH; i++)
    fputc(g_wide_pic[i] >> 16 & 255, f), fputc(g_wide_pic[i] >> 8 & 255, f), fputc(g_wide_pic[i] & 255, f);
  fclose(f);
  fprintf(stderr, "VIEW %d module %d/%d at %d,%d show %d-%d rows %d-%d%s\n", frame, main_module_index, submodule_index, v->view.ox,
          v->view.oy, v->view.x0, v->view.x1, v->y0, v->y1, dl.fallback_rows ? " FALLBACK" : "");
}

static int CmpKeys(const void *a, const void *b) {
  const DiffKey *x = a, *y = b;
  return x->frames < y->frames ? 1 : x->frames > y->frames ? -1 : 0;
}

void SnapBegin(int replay, int frames) {
  memset(&S, 0, sizeof(S));
  S.replay = replay;
  S.frames = frames;
  S.first_bad = -1;
  S.model_first_bad = -1;
  S.m7_first = -1;
  g_m7_prev_valid = false;
  g_nkeys = 0;
  if (!g_builder) {
    g_builder = s64_builder_new(1 << 16);
    if (!getenv("SNAP_NOPUT")) s64_planes_put_by(&g_builder->planes, PutCells, PutRun);
  }
  g_builder->incremental = getenv("SNAP_INCREMENTAL") != NULL;   // planes kept between frames, as on the console
  g_builder->wait_drawn = OverlapCheck;
  g_over.valid = false;
  g_builder->overlap = 1;         // cells decoded after the build, sprite images and mode 7 lines in two sets, as on the console
  g_wide = getenv("SNAP_WIDE") != NULL;
  memset(&W, 0, sizeof(W));
  const char *wv = getenv("WIDE_VIEW");
  if (wv && sscanf(wv, "%d-%d/%d", &g_view_a, &g_view_b, &g_view_step) < 2) {
    fprintf(stderr, "WIDE_VIEW=A-B[/STEP]\n");
    exit(1);
  }
  zelda_wide_view = wv != NULL;
  if ((g_wide || wv) && !g_wide_builder) {
    g_wide_builder = s64_builder_new(1 << 16);
    g_wide_builder->incremental = g_builder->incremental;
    g_wide_builder->overlap = 1;
    g_qw = ppu_init();
    ppu_reset(g_qw);
    g_qw->extraLeftRight = kRefX;
  }
  const char *d = getenv("SNAP_DUMP");
  g_dump_frame = d ? atoi(d) : -1;
  const char *o = getenv("SNAP_OPS");
  g_ops_frame = o ? atoi(o) : -1;
  g_unscheduled = getenv("SNAP_UNSCHEDULED") != NULL;
  const char *fo = getenv("SNAP_FRAMES");
  if (fo && !(g_frames_out = fopen(fo, "w"))) {
    fprintf(stderr, "cannot write %s\n", fo);
    exit(1);
  }
  const char *dd = getenv("SNAP_DUMP_DIR");
  snprintf(g_dump_dir, sizeof(g_dump_dir), "%s", dd ? dd : ".");
  g_q = ppu_init();
  ppu_reset(g_q);
  g_q->extraLeftRight = 0;
}

void SnapFrameEnd(int frame, const uint32_t *pixels) {
  if (!g_in_frame)
    return;
  g_in_frame = false;
  Ppu *real = g_zenv.ppu;
  if (MemHash(real) != g_mem_hash_start)
    S.mem_changed++;
  if (g_frame.mid_frame_writes)
    S.mid_frame_writes++;

  // Statistics over the snapshot.
  int bands = 1;
  bool bri_differs = false;
  for (int y = 0; y < g_frame.lines; y++) {
    if (y > 0 && !s64_line_same(&g_frame.line[y], &g_frame.line[y - 1]))
      bands++;
    if (!s64_forced_blank(&g_frame.line[y]) && s64_brightness(&g_frame.line[y]) != s64_brightness(&g_frame.start))
      bri_differs = true;
  }
  S.bands_total += bands;
  S.lines_total += g_frame.lines;
  if (bands > S.bands_max) S.bands_max = bands, S.bands_max_at = frame;
  S.bands_hist[bands == 1 ? 0 : bands == 2 ? 1 : bands <= 4 ? 2 : bands <= 16 ? 3 : bands <= 64 ? 4 : 5]++;
  if (bri_differs) S.bri_differs++;
  if (!s64_line_same(&g_frame.line[0], &g_frame.start)) S.start_differs++;

  // Draw the frame again from the snapshot alone.
  memcpy(g_q->vram, g_frame.vram, 0x8000 * 2);
  memcpy(g_q->cgram, g_frame.cgram, 0x100 * 2);
  memcpy(g_q->oam, g_frame.oam, 0x110 * 2);
  ApplyLine(g_q, &g_frame.start);
  __real_PpuBeginDrawing(g_q, (uint8_t *)g_out, kW * 4, g_flags);
  for (int line = 0; line <= kH; line++) {
    if (line >= 1)
      ApplyLine(g_q, &g_frame.line[line - 1]);
    __real_ppu_runLine(g_q, line);
  }
  S.checked++;
  bool same = true;
  for (int i = 0; i < kW * kH; i++) {
    if ((g_out[i] ^ pixels[i]) & 0xffffff) {
      same = false;
      break;
    }
  }
  if (same)
    S.identical++;
  else if (S.first_bad < 0)
    S.first_bad = frame;
  ModelCheck(frame, pixels);
  if (g_wide && (g_flags & kPpuRenderFlags_NewRenderer))
    WideCheck(frame);
  if (g_view_a >= 0)
    ViewDump(frame);
  static int idle = -1;
  if (idle < 0) idle = getenv("SNAP_IDLE") ? atoi(getenv("SNAP_IDLE")) : 600;
  if (g_idle_vram && g_builder->incremental && idle)
    s64_planes_idle(&g_builder->planes, g_idle_vram, idle);
  g_idle_vram = NULL;
}

void SnapEnd(const char *path) {
  FILE *f = fopen(path, "a");
  if (!f) {
    fprintf(stderr, "cannot write %s\n", path);
    exit(1);
  }
  fprintf(f, "replay %d: frames %llu, redrawn from the snapshot identical %llu (first different %d); "
          "memory changed mid-frame %llu (by register writes %llu); line brightness differs from the start %llu; "
          "first line differs from the start %llu; bands per frame avg %.2f max %d (frame %d); "
          "bands 1:%llu 2:%llu 3-4:%llu 5-16:%llu 17-64:%llu 65+:%llu\n",
          S.replay + 1, (unsigned long long)S.checked, (unsigned long long)S.identical, S.first_bad,
          (unsigned long long)S.mem_changed, (unsigned long long)S.mid_frame_writes,
          (unsigned long long)S.bri_differs, (unsigned long long)S.start_differs,
          S.checked ? (double)S.bands_total / S.checked : 0.0, S.bands_max, S.bands_max_at,
          (unsigned long long)S.bands_hist[0], (unsigned long long)S.bands_hist[1], (unsigned long long)S.bands_hist[2],
          (unsigned long long)S.bands_hist[3], (unsigned long long)S.bands_hist[4], (unsigned long long)S.bands_hist[5]);
  fprintf(f, "  model%s: identical %llu, with fallback rows %llu (mode %llu, mosaic %llu, mid-frame memory %llu, "
          "unsupported %llu), different %llu (first %d), list overflow %llu; ops per frame avg %.0f max %d\n",
          g_builder->incremental ? " (incremental planes)" : "", (unsigned long long)S.model_same, (unsigned long long)S.model_fallback, (unsigned long long)S.fb_reason[1],
          (unsigned long long)S.fb_reason[2], (unsigned long long)S.fb_reason[3], (unsigned long long)S.fb_reason[4],
          (unsigned long long)S.model_differs, S.model_first_bad, (unsigned long long)S.model_overflow,
          S.checked ? (double)S.ops_total / S.checked : 0.0, S.ops_max);
  fprintf(f, "  overlap: %llu frames drawn again during the next build, %llu DRAWN OVER (first %d)\n",
          (unsigned long long)S.race_checks, (unsigned long long)S.races, S.races ? S.first_race : -1);
  fprintf(f, "  the NMI's video RAM: %llu NMIs, %llu chunks changed, %llu of them NOT LISTED\n", (unsigned long long)g_nmi_runs,
          (unsigned long long)g_nmi_chunks_changed, (unsigned long long)g_nmi_chunks_missed);
  fprintf(f, "  drawing pass%s: ops drawn per frame avg %.1f, as steps (merged) avg %.1f; state changes per frame avg %.2f\n",
          g_unscheduled ? " (not used: SNAP_UNSCHEDULED)" : "", S.checked ? (double)S.sched_drawn / S.checked : 0.0,
          S.checked ? (double)S.sched_steps / S.checked : 0.0, S.checked ? (double)S.sched_states / S.checked : 0.0);
  if (g_builder)
    fprintf(f, "  scroll bands %llu, their ops with a scroll a row %llu\n", (unsigned long long)g_builder->scroll_bands_made,
            (unsigned long long)g_builder->scroll_ops);
  if (g_builder)
    fprintf(f, "  mosaic samples: images drawn again %llu\n", (unsigned long long)g_builder->mos_again);
  if (g_builder)
    fprintf(f, "  mosaic by the RDP: ops %llu, samples %llu; mosaic rows still made on the CPU %llu (the option "
            "off %llu, - %llu, refused %llu)\n",
            (unsigned long long)g_builder->mos_ops, (unsigned long long)g_builder->mos_samples,
            (unsigned long long)g_builder->mos_cpu_rows, (unsigned long long)g_builder->mos_cpu_why[0],
            (unsigned long long)g_builder->mos_cpu_why[1], (unsigned long long)g_builder->mos_cpu_why[2]);
  fprintf(f, "  planes: cells decoded per frame avg %.0f max %u (kept, all 0 where 0 was: %.1f%%; tile from the memo: %.1f%%); video RAM words changed per frame avg %.0f\n",
          S.checked ? (double)S.cells_decoded / S.checked : 0.0, S.cells_max,
          S.cells_decoded ? 100.0 * (double)S.cells_kept / (double)S.cells_decoded : 0.0,
          S.cells_decoded ? 100.0 * (double)S.cells_memo / (double)S.cells_decoded : 0.0,
          S.checked ? (double)S.vram_words_changed / S.checked : 0.0);
  fprintf(f, "  cells put by the machine %llu, from %llu images\n", (unsigned long long)g_builder->planes.cells_put,
          (unsigned long long)g_builder->planes.images_put);
  fprintf(f, "  memory a frame needs: plane units (64 KB) max %u (frame %d), mosaic rows max %u (frame %d), mode 7 span "
          "bytes max %u (frame %d); plane slab %d units, planes that gave up their units %lu; frames by plane units:",
          S.units_max, S.units_max_at, S.mos_rows_max, S.mos_rows_max_at, S.span_max, S.span_max_at, S64_PLANE_UNITS,
          g_builder ? (unsigned long)g_builder->planes.evictions : 0ul);
  for (int u = 0; u <= 32; u++)
    if (S.units_hist[u]) fprintf(f, " %d:%llu", u, (unsigned long long)S.units_hist[u]);
  fputc('\n', f);
  fprintf(f, "  sprites: decoded per frame avg %.1f max %d; masked per frame avg %.2f; lines at a limit per frame avg %.2f; "
          "lines evaluated per frame avg %.2f\n",
          S.checked ? (double)S.spr_decoded / S.checked : 0.0, S.spr_decoded_max,
          S.checked ? (double)S.spr_masked / S.checked : 0.0, S.checked ? (double)S.spr_limit_lines / S.checked : 0.0,
          S.checked ? (double)S.spr_eval_lines / S.checked : 0.0);
  fprintf(f, "  mode 7: frames with a class 1-2 sprite over an opaque BG1 pixel %llu (%llu pixels, first frame %d)\n",
          (unsigned long long)S.m7_sprite12_over_bg, (unsigned long long)S.m7_sprite12_pixels, S.m7_first);
  {
    const __typeof__(g_builder->m7stat) *m = &g_builder->m7stat;
    fprintf(f, "  mode 7 lines made %llu, unrotated %llu (tiles gathered avg %.1f; same texel row as the line before %llu; "
            "outside clipped %llu; magnified %llu); scaled by the RDP %llu (span bytes avg %.0f; the line before's read again %llu; texels outside 0-1023: none %llu, 8 %llu, 16 %llu, 17-32 %llu, more %llu; from mode 7's plane %llu, its tiles decoded %llu, frames "
            "with it %llu, without units for it %llu); on the CPU where they "
            "could have been: rotated %llu, not clipped %llu, flipped %llu, step %llu, fill outside %llu, wider than 1024 %llu, span set full %llu\n",
            (unsigned long long)m->lines, (unsigned long long)m->rows,
            m->rows ? (double)m->tiles / m->rows : 0.0, (unsigned long long)m->row_same, (unsigned long long)m->clip,
            (unsigned long long)m->magnified, (unsigned long long)m->scaled,
            m->scaled ? (double)m->span_bytes / m->scaled : 0.0, (unsigned long long)m->span_reused,
            (unsigned long long)m->pad_hist[0], (unsigned long long)m->pad_hist[1], (unsigned long long)m->pad_hist[2],
            (unsigned long long)m->pad_hist[3], (unsigned long long)m->pad_hist[4], (unsigned long long)m->plane_lines,
            (unsigned long long)m->plane_tiles, (unsigned long long)m->plane_frames, (unsigned long long)m->plane_none,
            (unsigned long long)m->cpu_why[0],
            (unsigned long long)m->cpu_why[1], (unsigned long long)m->cpu_why[2], (unsigned long long)m->cpu_why[3],
            (unsigned long long)m->cpu_why[4], (unsigned long long)m->cpu_why[5], (unsigned long long)m->cpu_why[6]);
  }
  fprintf(f, "  mode 7 frames %llu, with lines of another mode %llu (plane units max %u); after a mode 7 frame %llu, of "
          "them with mode 7's video RAM changed %llu: map entries changed avg %.1f max %u, tiles changed avg %.2f max %u\n",
          (unsigned long long)S.m7_frames, (unsigned long long)S.m7_mixed, S.m7_mixed_units_max,
          (unsigned long long)S.m7_follow, (unsigned long long)S.m7_follow_changed,
          S.m7_follow ? (double)S.m7_map_changed / S.m7_follow : 0.0, S.m7_map_changed_max,
          S.m7_follow ? (double)S.m7_chr_changed / S.m7_follow : 0.0, S.m7_chr_changed_max);
  if (g_wide)
    fprintf(f, "  wide view: frames %llu, identical to zelda3's %llu, WIDE DIFFERS %llu (first %d row %d column %d), with fallback rows %llu; "
            "rows compared %llu (%llu of them inside the SNES's columns only), skipped %llu; ops per frame avg %.1f, cells decoded per frame avg %.1f\n",
            (unsigned long long)W.frames, (unsigned long long)W.same, (unsigned long long)W.differs, W.differs ? W.first_bad : -1,
            W.first_row, W.first_col, (unsigned long long)W.fallback, (unsigned long long)W.rows, (unsigned long long)W.rows_narrow,
            (unsigned long long)W.rows_skipped, W.frames ? (double)W.ops / W.frames : 0.0, W.frames ? (double)W.cells / W.frames : 0.0);
  qsort(g_keys, g_nkeys, sizeof(g_keys[0]), CmpKeys);
  for (int k = 0; k < g_nkeys && k < 12; k++)
    fprintf(f, "    differs %6llu frames, first %d row %d: %s\n", (unsigned long long)g_keys[k].frames, g_keys[k].first,
            g_keys[k].first_row, g_keys[k].key);
  fclose(f);
}
