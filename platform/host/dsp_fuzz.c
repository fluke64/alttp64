// The shared DSP (snes64/audio/s64dsp.c) against zelda3's (engine/snes/dsp.c) on random register streams, beyond what
// the game's replays reach: each feature to the rule, not fitted to one game's frames. This game uses no noise, no
// pitch modulation and no GAIN modes; here every voice feature, the envelope's every mode, FLG's reset and mute, echo
// with every delay and both DSPs' handling of sample data that loops, ends and restarts are driven at random.
//
// Each trial lays out a sound RAM (random BRR blocks, a directory of random starts and loop points, an echo buffer),
// gives both DSPs the same copy, resets them, and then repeats: a few random register writes to both, a run of 1-64
// samples on both (zelda3: dsp_run, n calls of dsp_cycle; shared: s64dsp_run), and a comparison of everything: the
// whole Dsp state (the shared one exported into a copy of zelda3's), the output buffer and the sound RAM.
//
// Most trials keep the echo buffer apart from the sample data and the directory, as the game does: samples below
// 0x8000 (the last block ends every voice that reaches it), the echo buffer in pages 0x80-0xbf however its position
// and delay change (delay at most 3), the directory at page 0xc0 or 0xc4 (DIR moves between the two). There any echo
// overlap the shared DSP counts is a failure. Some trials ("overlap" trials) put the echo buffer and loop points anywhere: there the two may differ,
// but only in runs the shared DSP counts as echo overlaps (s64dsp.h); a difference in any other run is a failure.
// Overlap runs that differ are counted, and the two are brought back together (zelda3's state copied over) so the
// trial goes on.
//
// The random stream is the same on every host: no call takes two random values as arguments, whose order of
// evaluation C leaves open.
//
// Half the trials (chosen at random) drive the shared DSP as a split job instead (s64dsp_render_voices, then
// s64dsp_post: the echo and output apart): its writes are logged with their sample positions and a frame of
// 1-40 steps is made at once, then compared; zelda3's DSP steps along as usual. A frame counts as an overlap run
// when the job counted an echo overlap.
//
// Half of those ("plan" trials) make the voices' half through the plan instead (s64dsp_plan_voices, then the C model
// of the RSP's arithmetic, s64dsp_exec_voices), falling back to s64dsp_render_voices for a job the
// plan refuses. There noise and pitch modulation are written as 0 but for 5 in 100 such writes, so most jobs are
// planned and some are refused.
//
//   dsp_fuzz [TRIALS] [SEED]       exit status 0: no difference outside the counted overlap runs
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snes/dsp.h"
#include "dsp_glue.h"

static uint64_t g_rng;
static uint32_t rnd(void) {
  g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
  return (uint32_t)(g_rng >> 16);
}
static uint32_t rn(uint32_t n) { return rnd() % n; }
static bool chance(int percent) { return rn(100) < (uint32_t)percent; }

static uint8_t g_ram_ref[0x10000], g_ram_s64[0x10000];
static s64dsp_t g_s64;
static Dsp *g_ref;

enum { kDirPage = 0xc0, kDirPage2 = 0xc4, kBlocksEnd = 0x8000 };

// BRR blocks at 9-byte steps below kBlocksEnd; headers mostly without an end flag, all shifts and filters.
static void make_sound_ram(bool overlap_trial) {
  for (int i = 0; i < 0x10000; i++) g_ram_ref[i] = (uint8_t)rnd();
  for (int a = 0; a + 9 <= kBlocksEnd; a += 9) {
    uint32_t r = rn(100);
    int flags = r < 70 ? 0 : r < 80 ? 2 : r < 90 ? 1 : 3;
    if (a + 18 > kBlocksEnd) flags = 1 | (int)(rn(2) << 1);    // the last block ends (1) or loops (3)
    int shift = chance(85) ? (int)rn(13) : 13 + (int)rn(3);
    int filter = (int)rn(4);
    g_ram_ref[a] = (uint8_t)(shift << 4 | filter << 2 | flags);
  }
  // Two directories: 256 entries of start and loop address, each a block start (or anywhere, in overlap trials).
  for (int dir = kDirPage; dir <= kDirPage2; dir += kDirPage2 - kDirPage) {
    for (int i = 0; i < 256; i++) {
      for (int k = 0; k < 2; k++) {
        uint16_t a = overlap_trial && chance(30) ? (uint16_t)rnd() : (uint16_t)(rn(kBlocksEnd / 9 - 1) * 9);
        g_ram_ref[dir * 256 + i * 4 + k * 2] = (uint8_t)a;
        g_ram_ref[dir * 256 + i * 4 + k * 2 + 1] = (uint8_t)(a >> 8);
      }
    }
  }
  memcpy(g_ram_s64, g_ram_ref, sizeof(g_ram_s64));
}

// Split trials: the job being logged (the shared DSP's writes and the samples counted since the last frame).
static bool g_split, g_plan_trial;
static s64dsp_write_t g_log[1024];
static int g_nlog, g_pos;
static s64dsp_frame_t g_frame;
static s64dsp_plan_t g_plan;
static uint64_t g_plans[S64DSP_PLAN_REASONS];

static void write_both(uint8_t reg, uint8_t val) {
  dsp_write(g_ref, reg, val);
  if (g_split) {
    g_log[g_nlog].at = (uint16_t)g_pos;
    g_log[g_nlog].reg = reg;
    g_log[g_nlog].val = val;
    g_nlog++;
  } else {
    s64dsp_write(&g_s64, reg, val);
  }
}

// An echo buffer position and size: apart from the sample data and the directory (pages 0x80-0xbf), unless this is
// an overlap trial. The echo finishes its current pass at the old delay from the new position, so the safe layout
// keeps delay 3 (24 pages) of room after any position.
static void write_echo_layout(bool overlap_trial) {
  int edl, esa;
  if (overlap_trial) {
    edl = (int)rn(16);
    esa = (int)rn(256);
  } else {
    edl = (int)rn(4);
    esa = 0x80 + (int)rn(0x40 - 24 + 1);
  }
  write_both(0x6d, (uint8_t)esa);
  write_both(0x7d, (uint8_t)edl);
}

static void random_write(bool overlap_trial) {
  int ch = (int)rn(8);
  switch (rn(25)) {
  case 0: case 1: { uint8_t v = (uint8_t)rnd(); write_both((uint8_t)(ch << 4 | 0), v); break; }   // volume
  case 2: case 3: { uint8_t v = (uint8_t)rnd(); write_both((uint8_t)(ch << 4 | 1), v); break; }
  case 4: write_both((uint8_t)(ch << 4 | 2), (uint8_t)rnd()); break;               // pitch
  case 5: write_both((uint8_t)(ch << 4 | 3), (uint8_t)(chance(80) ? rn(0x20) : rnd())); break;
  case 6: write_both((uint8_t)(ch << 4 | 4), (uint8_t)rnd()); break;               // SRCN
  case 7: write_both((uint8_t)(ch << 4 | 5), (uint8_t)rnd()); break;               // ADSR1 (bit 7: ADSR or gain)
  case 8: write_both((uint8_t)(ch << 4 | 6), (uint8_t)rnd()); break;               // ADSR2
  case 9: case 10: write_both((uint8_t)(ch << 4 | 7), (uint8_t)rnd()); break;      // GAIN, every mode
  case 11: write_both(0x4c, (uint8_t)(rnd() & rnd())); break;                      // KON
  case 12: write_both(0x5c, (uint8_t)(rnd() & rnd() & rnd())); break;              // KOF
  case 13: {                                                                         // FLG
    uint8_t v = (uint8_t)rn(32);
    if (chance(5)) v |= 0x80;           // reset
    if (chance(10)) v |= 0x40;          // mute
    if (chance(15)) v |= 0x20;          // echo writes off
    write_both(0x6c, v);
    break;
  }
  case 14: { uint8_t v = (uint8_t)(rnd() & rnd()); write_both(0x2d, g_plan_trial && !chance(5) ? 0 : v); break; }   // PMON
  case 15: { uint8_t v = (uint8_t)(rnd() & rnd() & rnd()); write_both(0x3d, g_plan_trial && !chance(5) ? 0 : v); break; }   // NON
  case 16: write_both(0x4d, (uint8_t)rnd()); break;                                // EON
  case 17: { uint8_t r = (uint8_t)(rn(8) << 4 | 0xf); uint8_t v = (uint8_t)rnd(); write_both(r, v); break; }   // FIR
  case 18: write_both(0x0d, (uint8_t)rnd()); break;                                // EFB
  case 19: { uint8_t r = (uint8_t)(rn(4) << 4 | 0xc); uint8_t v = (uint8_t)rnd(); write_both(r, v); break; }   // MVOL, EVOL
  case 20: write_both(0x7c, (uint8_t)rnd()); break;                                // ENDX (clears)
  case 21: { uint8_t r = (uint8_t)(ch << 4 | (8 + rn(2))); uint8_t v = (uint8_t)rnd(); write_both(r, v); break; }   // ENVX, OUTX (no effect)
  case 22: if (chance(10)) write_echo_layout(overlap_trial); break;
  case 23: { uint8_t r = (uint8_t)(rn(8) << 4 | (0xa + rn(2))); uint8_t v = (uint8_t)rnd(); write_both(r, v); break; }   // unused registers
  case 24: write_both(0x5d, (uint8_t)(chance(50) ? kDirPage : kDirPage2)); break;   // DIR, one directory or the other
  }
}

// Where the two differ, by field name, for the report.
static void describe(const Dsp *a, const Dsp *b) {
  for (int i = 0; i < 8; i++) {
    const DspChannel *x = &a->channel[i], *y = &b->channel[i];
#define F(f) if (x->f != y->f) fprintf(stderr, "  voice %d %s: zelda3 %d, shared %d\n", i, #f, (int)x->f, (int)y->f)
    F(pitch); F(pitchCounter); F(srcn); F(decodeOffset); F(previousFlags); F(old); F(older); F(rateCounter);
    F(adsrState); F(gain); F(sampleOut); F(keyOn); F(keyOff);
#undef F
    if (memcmp(x->decodeBuffer, y->decodeBuffer, sizeof(x->decodeBuffer))) fprintf(stderr, "  voice %d decodeBuffer\n", i);
  }
  for (int r = 0; r < 128; r++)
    if (a->ram[r] != b->ram[r]) fprintf(stderr, "  register %02x: zelda3 %02x, shared %02x\n", r, a->ram[r], b->ram[r]);
#define G(f) if (a->f != b->f) fprintf(stderr, "  %s: zelda3 %d, shared %d\n", #f, (int)a->f, (int)b->f)
  G(noiseSample); G(noiseCounter); G(echoRemain); G(echoBufferIndex); G(firBufferIndex); G(sampleOffset); G(evenCycle);
#undef G
  if (memcmp(a->firBufferL, b->firBufferL, sizeof(a->firBufferL)) || memcmp(a->firBufferR, b->firBufferR, sizeof(a->firBufferR)))
    fprintf(stderr, "  FIR buffers\n");
  if (memcmp(a->sampleBuffer, b->sampleBuffer, sizeof(a->sampleBuffer))) {
    for (int i = 0; i < 534 * 2; i++)
      if (a->sampleBuffer[i] != b->sampleBuffer[i]) {
        fprintf(stderr, "  output sample %d (%s): zelda3 %d, shared %d\n", i / 2, i & 1 ? "R" : "L", a->sampleBuffer[i], b->sampleBuffer[i]);
        break;
      }
  }
}

// 0 when the two agree: the whole state and the sound RAM.
static int compare(Dsp *tmp) {
  *tmp = *g_ref;
  zn_dsp_export(tmp, &g_s64);
  int d = memcmp(&tmp->ram, &g_ref->ram, sizeof(Dsp) - offsetof(Dsp, ram)) != 0;
  if (memcmp(g_ram_ref, g_ram_s64, sizeof(g_ram_ref)) != 0) d |= 2;
  return d;
}

int main(int argc, char **argv) {
  int trials = argc > 1 ? atoi(argv[1]) : 2000;
  uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
  static Dsp tmp;
  uint64_t runs = 0, samples = 0, overlap_runs = 0, overlap_diffs = 0, overlap_trials = 0;
  int failures = 0;
  for (int t = 0; t < trials && failures < 5; t++) {
    g_rng = (seed * 0x9e3779b97f4a7c15ull) ^ (uint64_t)(t + 1) * 0xbf58476d1ce4e5b9ull;
    if (!g_rng) g_rng = 1;
    bool overlap_trial = chance(15);
    g_split = false;                    // set below, after the setup writes
    bool split_trial = chance(50);
    g_plan_trial = split_trial && chance(50);
    overlap_trials += overlap_trial;
    make_sound_ram(overlap_trial);
    if (!g_ref) g_ref = dsp_init(g_ram_ref);
    dsp_reset(g_ref);
    s64dsp_reset(&g_s64, g_ram_s64);
    if (compare(&tmp)) {
      fprintf(stderr, "trial %d: differ after reset\n", t);
      describe(g_ref, &tmp);
      failures++;
      continue;
    }
    write_both(0x5d, kDirPage);
    write_both(0x6c, 0x00);             // out of reset, sound on, echo writes on
    write_both(0x0c, 0x60); write_both(0x1c, 0x60);
    write_echo_layout(overlap_trial);
    int steps = 1000 + (int)rn(1000);
    g_split = split_trial;
    g_nlog = g_pos = 0;
    int frame_steps = 1 + (int)rn(40), in_frame = 0;
    uint32_t ov_frame = g_s64.echo_overlaps;
    for (int s = 0; s < steps; s++) {
      int writes = (int)rn(6);
      for (int w = 0; w < writes; w++) random_write(overlap_trial);
      int n = 1 + (int)rn(64);
      uint32_t ov0 = g_s64.echo_overlaps;
      dsp_run(g_ref, n);
      if (g_split) {
        g_pos += n;
        if (++in_frame < frame_steps && g_nlog < 900 && g_pos <= S64DSP_FRAME_GROUPS * 8 - 64) {
          runs++;
          samples += (uint64_t)n;
          continue;                     // the frame goes on: nothing to compare yet
        }
        int why = S64DSP_PLAN_REASONS;
        if (g_plan_trial) {
          why = s64dsp_plan_voices(&g_s64, g_log, g_nlog, g_pos, &g_frame, &g_plan, chance(50) ? S64DSP_PLAN_EDL8 : 0);
          g_plans[why]++;
        }
        if (why == S64DSP_PLAN_OK) {
          s64dsp_exec_voices(&g_plan, &g_frame);
          s64dsp_voices_end(&g_s64, &g_plan);
        } else {
          s64dsp_render_voices(&g_s64, g_log, g_nlog, g_pos, &g_frame);
        }
        s64dsp_post(&g_s64, &g_frame);
        ov0 = ov_frame;
        g_nlog = g_pos = 0;
        frame_steps = 1 + (int)rn(40);
        in_frame = 0;
      } else {
        s64dsp_run(&g_s64, n);
      }
      runs++;
      samples += (uint64_t)n;
      bool overlapped = g_s64.echo_overlaps != ov0;
      overlap_runs += overlapped;
      int d = compare(&tmp);
      if (overlapped && !overlap_trial) {
        fprintf(stderr, "trial %d step %d: an echo overlap in a trial laid out without one (the test is wrong)\n", t, s);
        failures++;
        break;
      }
      if (d && overlapped) {
        overlap_diffs++;
        zn_dsp_import(&g_s64, g_ref);   // back together: zelda3's state and sound RAM
        g_s64.aram = g_ram_s64;
        memcpy(g_ram_s64, g_ram_ref, sizeof(g_ram_s64));
      } else if (d) {
        fprintf(stderr, "trial %d step %d (%d samples): DIFFER (%s%s)\n", t, s, n, d & 1 ? "state" : "",
                d & 2 ? " sound RAM" : "");
        describe(g_ref, &tmp);
        failures++;
        break;
      }
      if (g_ref->sampleOffset >= 534 || chance(3)) {     // the frame's samples taken (dsp_getSamples)
        g_ref->sampleOffset = 0;
        g_s64.nsamples = 0;
      }
      ov_frame = g_s64.echo_overlaps;
    }
  }
  printf("dsp_fuzz: %d trials (%llu with the echo buffer anywhere), %llu runs, %llu samples; runs with an echo overlap "
         "%llu, of them differing %llu; failures %d\n", trials, (unsigned long long)overlap_trials,
         (unsigned long long)runs, (unsigned long long)samples, (unsigned long long)overlap_runs,
         (unsigned long long)overlap_diffs, failures);
  printf("dsp_fuzz plan: jobs planned %llu; not planned: empty %llu, noise or pitch modulation %llu, key-ons %llu, "
         "pieces %llu, echo delay %llu, entries %llu\n", (unsigned long long)g_plans[0], (unsigned long long)g_plans[1],
         (unsigned long long)g_plans[2], (unsigned long long)g_plans[3], (unsigned long long)g_plans[4],
         (unsigned long long)g_plans[5], (unsigned long long)g_plans[6]);
  printf("%s\n", failures ? "DSP FUZZ FAILED" : "DSP FUZZ PASSED");
  return failures != 0;
}
