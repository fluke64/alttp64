/*
 * The SNES sound chip's DSP (S-DSP), as zelda3's snes/dsp.c models it, for the port.
 * Every output sample equals that file's, bit for bit; only the order of the work changes, for speed.
 *
 * zelda3's DSP is driven one sample at a time (dsp_cycle), and its register writes come from the sound driver
 * (spc_player.c) only between runs of samples, never inside one. So a run of n samples with no write in it is a pure
 * function of the state and the sound RAM, and this file computes it one voice at a time: each voice's n samples in
 * a tight loop with its state in registers, mixed into the run's accumulators in voice order (the same additions and
 * clamps in the same order as dsp_cycle), then the master volume, echo and output one sample at a time. A voice
 * that has finished its release (envelope 0) only advances its pitch counter and sample decoding, as dsp_cycle does.
 *
 * Differences from the reference that cannot change the output, and how they are covered:
 *   - Within a run, a voice reads its BRR sample data before the run's echo writes, where dsp_cycle interleaves
 *     them. The two differ only if a voice plays from inside the echo buffer while echo writes are on. Every such
 *     block is counted (echo_overlaps); the replays' check reports the count.
 *   - ENVX and OUTX (registers x8, x9) are written once at the end of a run, with the last sample's values. Nothing
 *     reads them during a run.
 *
 * The state is this file's own; zelda3's glue (platform/dsp_glue.c) converts it to and from zelda3's Dsp for
 * snapshots. The gain rule (what a GAIN increase does past the maximum) is zelda3's: it wraps to 0.
 */
#ifndef SNES64_AUDIO_S64DSP_H
#define SNES64_AUDIO_S64DSP_H

#include <stdbool.h>
#include <stdint.h>

#define S64DSP_FRAME 534        /* samples a frame at 32,040 Hz, zelda3's buffer */
#define S64DSP_FRAME_GROUPS 67  /* the frame in groups of 8 samples (536) */
#define S64DSP_SUMS_GROUPS 72   /* the sums arrays: whole windows of 64 samples (the RSP reads windows) */
#define S64DSP_SEGS 64          /* segments in a split job (s64dsp_render_voices) */

typedef struct {
    uint16_t pitch;             /* VxPITCH, 14 bits */
    uint16_t counter;           /* pitch counter: bits 15-12 the sample in the block, 11-4 the interpolation point */
    bool pmod;                  /* PMON bit */
    int16_t buf[19];            /* [0..2] the previous block's last three samples, [3..18] the current block */
    uint8_t srcn;
    uint16_t addr;              /* the next BRR byte in sound RAM */
    uint8_t flags;              /* the current block's end and loop flags, acted on when the next block starts */
    int16_t old, older;         /* the BRR filter's last two samples */
    bool noise;                 /* NON bit */
    uint16_t rates[4];          /* attack, decay, sustain, gain: samples between envelope steps (0: never) */
    uint16_t rate_counter;
    uint8_t state;              /* 0 attack, 1 decay, 2 sustain, 3 gain, 4 release */
    uint16_t sustain;           /* the decay ends below this envelope level */
    bool use_gain;              /* ADSR1 bit 7 clear */
    uint8_t gain_mode;          /* GAIN bits 6-5 in the gain modes */
    bool direct_gain;           /* GAIN bit 7 clear */
    uint16_t gain_value;        /* the direct gain level */
    uint16_t env;               /* the envelope, 11 bits */
    bool key_on, key_off;       /* the last KON and KOF bits (zelda3 acts on them when written) */
    int16_t out;                /* the last sample, before the voice volumes */
    int8_t vol_l, vol_r;
    bool echo;                  /* EON bit */
} s64dsp_voice_t;

/* Where the time goes, counted per run and per block (cheap enough to stay on). Clock ticks are the CPU's count
 * register on the N64 (half the CPU clock), 0 elsewhere. Never reset by the DSP. */
typedef struct {
    uint64_t runs, samples;
    uint64_t voice_samples_sounding;    /* voice-samples computed in full */
    uint64_t voice_samples_silent;      /* voice-samples past the end of a release: counter and decoding only */
    uint64_t decodes_sounding, decodes_silent;  /* BRR blocks decoded by sounding and silent voices */
    uint64_t ticks_voices;              /* the voice loops, decoding included */
    uint64_t ticks_decode;              /* decoding alone */
    uint64_t ticks_out;                 /* master volume, echo and output */
} s64dsp_stats_t;

typedef struct {
    uint8_t *aram;              /* the 64 KB sound RAM: BRR samples, directory, echo buffer */
    uint8_t regs[128];          /* the registers as read back */
    s64dsp_voice_t v[8];
    uint16_t dir;               /* DIR << 8 */
    bool even_cycle, mute, reset;
    int8_t mvol_l, mvol_r;
    int16_t noise;              /* the noise generator's sample */
    uint16_t noise_rate, noise_counter;
    bool echo_writes;           /* FLG bit 5 clear */
    int8_t evol_l, evol_r, efb;
    uint16_t esa;               /* ESA << 8 */
    uint16_t edl;               /* the echo delay in samples (EDL * 512, 1 for EDL 0) */
    uint16_t echo_remain, echo_index;
    uint8_t fir_index;
    int8_t fir[8];
    int16_t fir_l[8], fir_r[8]; /* the last eight echo samples read, halved, as a ring at fir_index */
    int16_t samples[S64DSP_FRAME * 2];  /* the frame's output so far, stereo */
    uint16_t nsamples;
    /* Counted for the checks, never reset by the DSP. */
    uint32_t echo_overlaps;     /* BRR blocks or loop pointers read from inside the echo buffer, echo writes on */
    uint32_t bad_writes;        /* writes to registers 0x80-0xff (zelda3 would write past its register array) */
    s64dsp_stats_t stats;
    /* A split job (s64dsp_render_voices) runs the voices of all its samples before their echo writes: the echo
     * buffers it uses, for the overlap count. Each region starts at esa[i] and is `size` bytes long. */
    struct {
        bool on;
        uint8_t n;
        uint16_t esa[8];
        uint32_t size;
    } split;
    /* The plan walk's own bookkeeping, here in the block that fits the data cache: in the plan, its lines and the
     * voices' meet in the direct-mapped cache and evict each other at every step. The window headers and counts go into
     * the plan when the walk ends. */
    struct {
        uint16_t nentry[8], npiece[8], nspan[8];
        int8_t span_w[8];       /* the window of the voice's last span */
        int8_t piece_w[8];      /* the window of its last piece */
        int8_t pvl[8], pvr[8];  /* that piece's volumes */
        bool pecho[8];
        uint8_t k[8];           /* the voice's buffer state in its window vw */
        int8_t vw[8];           /* the window of the voice's last record */
        int endx_at;            /* the job's position of its last ENDX write (-1: none) */
        uint8_t hdr[17][8][4];  /* s64dsp_vhdr_t's: nentries, mask, npieces, nspans */
        /* The voice's last span, as s64dsp_vspan_t: here while it may still grow, into the plan once the next span
         * starts or the walk ends (the plan's records are written once each: uncached on the console, s64dsp.c). */
        struct { uint16_t lanes, counter, pitch, env; } last[8];
    } pw;
    /* Working memory: kept here, with the interpolation table, so that everything a run touches but the sound RAM
     * is one block smaller than the CPU's 8 KB direct-mapped data cache (s64dsp.c checks the size), and no part
     * of it can evict another. Not state: nothing in it outlives a run but the table. */
    struct {
        int16_t ml[64], mr[64], el[64], er[64];     /* the run's main and echo sums, left and right */
        int16_t noise_at[64], pm[2][64];
        int16_t hl[64 + 7], hr[64 + 7];             /* the echo filter's history (run()) */
    } work;
    bool gauss4_ready;
    int16_t gauss4[256][4] __attribute__((aligned(16)));    /* the interpolation weights, oldest sample first */
    /* The plan's walk by part, in clock ticks (as s64dsp_stats_t), and counts; never reset by the DSP. Last, so that
     * adding it moved nothing above in the data cache. */
    struct {
        uint64_t all;           /* s64dsp_plan_voices, its check included */
        uint64_t check;         /* plan_check */
        uint64_t pass1;         /* pass 1: the writes' global effects, the segments, the voices' lists of writes */
        uint64_t silent;        /* pass 2's silent tails, their blocks included (pass 2 in all: stats.ticks_voices) */
        uint64_t blocks;        /* the sounding voices' blocks */
        uint64_t end;           /* the headers and counts into the plan */
        uint64_t writes;        /* writes in the planned jobs */
        uint64_t stops;         /* writes applied by a voice's walk (plan_write_voice) */
        uint64_t stretches;     /* sounding stretches (voice_plan's m > 0 path, a span or not) */
        uint64_t steps;         /* sounding one-sample steps (voice_plan's exact path) */
        uint64_t spans_new, spans_merged;
        uint64_t edges;         /* sounding stretches that ended at a window's edge, the voice going on past it */
    } ptick;
} s64dsp_t;

/* The state after zelda3's dsp_reset, with `aram` as the sound RAM. Leaves the counters alone. */
void s64dsp_reset(s64dsp_t *d, uint8_t *aram);
/* A register write, as zelda3's dsp_write (KON and KOF act at once). */
void s64dsp_write(s64dsp_t *d, uint8_t reg, uint8_t val);
uint8_t s64dsp_read(const s64dsp_t *d, uint8_t reg);
/* n samples with no register write between them (zelda3: n calls of dsp_cycle). Samples past S64DSP_FRAME in the
 * frame's buffer are computed and dropped, as zelda3 drops them. */
void s64dsp_run(s64dsp_t *d, int n);

/*
 * A frame's work as one job, the form the RSP takes: the driver's register writes in order, each with the number of the
 * job's samples made before it. s64dsp_render makes nsamples samples and applies each write once `at` of them are made
 * (a write at nsamples, after the last): the same writes and runs in the same order as calling s64dsp_write and
 * s64dsp_run as they came.
 */
typedef struct {
    uint16_t at;
    uint8_t reg, val;
} s64dsp_write_t;

void s64dsp_render(s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples);

/*
 * The same job split in two, for the RSP: s64dsp_render_voices makes the voices of all its samples and leaves, per
 * sample, the sums the echo and output step reads, and per segment (a stretch with no write between) the registers that
 * step reads; s64dsp_post then makes the echo and output, here in C, the reference for the RSP's version. Together they
 * give what s64dsp_render gives, except where a voice plays from the echo buffer (counted in echo_overlaps, as for a
 * run). A job has at most S64DSP_SEGS - 1 write positions.
 */
typedef struct {
    uint16_t start, n;          /* the segment's first sample in the job, its length */
    int8_t mvol_l, mvol_r, evol_l, evol_r, efb;
    uint8_t flags;              /* S64DSP_POST_MUTE, S64DSP_POST_ECHO_WRITES */
    uint16_t esa, edl;
    int8_t fir[8];
} s64dsp_post_t;

#define S64DSP_POST_MUTE        1
#define S64DSP_POST_ECHO_WRITES 2

typedef struct {
    /* Per sample, the voices' sums: [0] main left, [1] main right, [2] echo left, [3] echo right. The RSP reads a
     * window of 64 samples from each. */
    int16_t sums[4][S64DSP_SUMS_GROUPS * 8];
    s64dsp_post_t seg[S64DSP_SEGS];
    uint16_t nseg, nsamples;
} s64dsp_frame_t;

void s64dsp_render_voices(s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples, s64dsp_frame_t *f);    /* nsamples <= 536 */
void s64dsp_post(s64dsp_t *d, const s64dsp_frame_t *f);

/*
 * The voices' half for the RSP. s64dsp_plan_voices walks a job as s64dsp_render_voices does and makes the same control
 * decisions (the pitch counter, the envelope, block starts, key-ons, the registers), but computes no sample: it writes
 * a plan, and s64dsp_exec_voices (C) or the RSP (snes64/n64/dspvoices.h) makes the voices' sums from it, then
 * s64dsp_voices_end takes the plan's end state into the DSP. Together they give what s64dsp_render_voices gives.
 *
 * The plan works in windows of S64DSP_VWIN samples. Within a window each voice's decoded buffer goes through states
 * numbered from 0 (the buffer as the window starts), laid out 16 samples apart in one array: a block start makes
 * the next state (its first 3 samples, the old block's last 3, are already in place), a key-on skips one and zeroes
 * the one after (24 samples). The samples with a sounding envelope come as spans: lanes over which the pitch counter
 * steps by the pitch, the state going on to the next each time the counter passes 0xffff (a block starts there: its
 * state is the next), and the envelope stays or takes release steps (8 a lane, down to 0). Expanded, a span gives
 * per lane, as rsp_dspvoices.S makes them:
 *   ob   the byte offset of its four samples in the array: 32 * state + 2 * (counter >> 12)
 *   ow   4 * the interpolation point ((counter >> 4) & 0xff)
 *   e32  the envelope << 5
 * and every lane no span covers 0, 0, 0 (it adds nothing). The array holds the samples doubled and the weights
 * times 32, so each term (w * s) >> 10 is the middle of one 16 x 16 product. Pieces give the volumes and echo bit
 * over a window's lanes (each to the next piece's start, or the window's end).
 *
 * A job is planned only when it is sure to fit (checked from the writes before anything changes): no noise, no
 * pitch modulation, at least one sample, at most S64DSP_VKON_WIN key-ons of a voice and S64DSP_VPIECES_WIN - 1
 * positions with its volume or echo bit written in one window; with S64DSP_PLAN_EDL8, no echo delay under 8.
 */
#define S64DSP_VWIN 32              /* samples in a window of the plan */
#define S64DSP_VWINS 17             /* windows in a job (536 samples) */
#define S64DSP_VSTATES 23           /* buffer states of a voice in a window: 1 + 8 blocks + 2 per key-on */
#define S64DSP_VKON_WIN 7           /* key-ons of a voice in a window */
#define S64DSP_VENTRIES 160         /* blocks and key-ons of a voice in a job */
#define S64DSP_VPIECES_WIN 8        /* pieces of a voice in a window */
#define S64DSP_VPIECES 64           /* pieces of a voice in a job */
#define S64DSP_VSPANS (S64DSP_FRAME_GROUPS * 8)    /* spans of a voice in a job: at most one a sample */
#define S64DSP_PLAN_EDL8 1          /* s64dsp_plan_voices: refuse echo delays under 8 samples (the RSP's echo) */

typedef struct {
    uint16_t lanes;             /* the first lane | (lanes - 1) << 5 | state << 10 | release << 15 */
    uint16_t counter;           /* the pitch counter at the first lane; past 0xffff, it wraps and the state steps */
    uint16_t pitch;
    uint16_t env;               /* the envelope at the first lane */
} s64dsp_vspan_t;

/* The 16-byte records are 16-byte aligned (as the plan lays them out), so that clearing one is two stores, not a call
 * to memset: the walk calls nothing outside its section in the instruction cache (s64dsp.c, WALK_TEXT). */
typedef struct __attribute__((aligned(16))) {
    uint8_t kon;                /* 1: a key-on (the buffer zeroed); 0: a sample block */
    uint8_t header;             /* the block's header byte */
    uint8_t pad[6];
    uint8_t data[8];            /* its 16 samples, high nibble first */
} s64dsp_ventry_t;

typedef struct __attribute__((aligned(16))) {
    uint8_t start;              /* the first lane of the window it covers */
    uint8_t echo;               /* 1: into the echo sums too */
    uint8_t pad[6];
    int16_t vl_hi;              /* vol << 10 = hi << 16 + lo: (out * vol) >> 6 is the middle of out * that */
    uint16_t vl_lo;
    int16_t vr_hi;
    uint16_t vr_lo;
} s64dsp_vpiece_t;

typedef struct {
    uint8_t nentries;           /* the voice's entries in the window */
    uint8_t mask;               /* its groups of eight with a span's lane (bits 0-3) */
    uint8_t npieces;
    uint8_t nspans;
} s64dsp_vhdr_t;

typedef struct {
    int16_t buf[19];            /* the decoded buffer, doubled */
    int16_t old, older;         /* the decoder's history */
    int16_t pad[3];
} s64dsp_vstate_t;

typedef struct s64dsp_plan_s {
    /* What the RSP reads and writes (the layout is rsp_dspvoices.S's: dspvoices.c checks it). */
    s64dsp_vspan_t span[8][S64DSP_VSPANS];
    s64dsp_ventry_t entry[8][S64DSP_VENTRIES];
    s64dsp_vpiece_t piece[8][S64DSP_VPIECES];
    s64dsp_vhdr_t hdr[S64DSP_VWINS][8];
    s64dsp_vstate_t state[8];   /* each voice's buffer and history: at the job's start, then its end */
    int16_t lastout[8][8];      /* the last group's output samples, where lastg is the job's last group */
    uint16_t lastg[8];
    /* The CPU's own. */
    uint16_t nsamples;
    uint16_t nentry[8], npiece[8], nspan[8];
    bool outx[8];               /* OUTX is the last sample's output (no write to it since the last run) */
} s64dsp_plan_t;

/* Why a job is not planned (s64dsp_plan_voices returns 0 when it is). */
enum {
    S64DSP_PLAN_OK = 0, S64DSP_PLAN_EMPTY, S64DSP_PLAN_NOISE_PMOD, S64DSP_PLAN_KEYONS, S64DSP_PLAN_PIECES,
    S64DSP_PLAN_EDL, S64DSP_PLAN_ENTRIES, S64DSP_PLAN_REASONS
};

int s64dsp_plan_voices(s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples, s64dsp_frame_t *f,
                       s64dsp_plan_t *p, unsigned flags);
void s64dsp_exec_voices(s64dsp_plan_t *p, s64dsp_frame_t *f);  /* the C model of the RSP's: sums, end state */
void s64dsp_voices_end(s64dsp_t *d, const s64dsp_plan_t *p);

#endif
