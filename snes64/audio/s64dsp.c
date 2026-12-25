/* The S-DSP, exact to zelda3's snes/dsp.c, one voice at a time: see s64dsp.h. */
#include "s64dsp.h"

#include <stddef.h>
#include <string.h>

/* Timers: 32-bit stamps of the count register, and the difference taken in 32 bits, which is right across the
 * register's wrap (every 91.6 s). With 64-bit stamps, GCC 16.2 turned `sum += (uint32_t)(CLOCK() - t)` into
 * `sum + CLOCK() - t` in s64dsp_plan_voices, dropping the truncation: a stretch the wrap falls in then takes 2^32 ticks
 * off the sum. */
#ifdef N64
#include <libdragon.h>
#define CLOCK() ((uint32_t)C0_COUNT())
#else
#define CLOCK() ((uint32_t)0)
#endif

#define RUN 64                  /* samples computed together; zelda3's driver writes every 64 samples */

/* The plan's records (entries, pieces, spans) are written uncached on the console, doubleword stores, and never take
 * a data cache line: the RSP reads them from RAM (dspvoices.c writes none back) and nothing on the CPU reads them but
 * the C model (dsp_glue.c invalidates them first). A span goes in once final: the walk keeps each voice's last one in
 * pw.last while it may grow. In heavy music the records are about 530 lines a frame, more than the whole 8 KB cache:
 * through it, they would evict each other and the walk's own state. The words are the records' bytes as the big-endian
 * CPU lays them out (an entry: kon, header, six zero bytes; then its 8 data bytes). */
#ifdef N64
#define ENTRY_PUT(e, kon, header, data)                                                                    \
    do {                                                                                                   \
        volatile uint64_t *u_ = (volatile uint64_t *)UncachedAddr(e);                                      \
        u_[0] = (uint64_t)(kon) << 56 | (uint64_t)(header) << 48;                                          \
        u_[1] = (data);                                                                                    \
    } while (0)
#endif

/* Voice ch's last span (pw.last) into the plan, as its record n. */
static inline __attribute__((always_inline)) void span_put(s64dsp_t *d, s64dsp_plan_t *p, int ch, unsigned n) {
#ifdef N64
    *(volatile uint64_t *)UncachedAddr(&p->span[ch][n]) =
        (uint64_t)d->pw.last[ch].lanes << 48 | (uint64_t)d->pw.last[ch].counter << 32 |
        (uint64_t)d->pw.last[ch].pitch << 16 | d->pw.last[ch].env;
#else
    s64dsp_vspan_t *q = &p->span[ch][n];
    q->lanes = d->pw.last[ch].lanes;
    q->counter = d->pw.last[ch].counter;
    q->pitch = d->pw.last[ch].pitch;
    q->env = d->pw.last[ch].env;
#endif
}
_Static_assert(sizeof(s64dsp_ventry_t) == 16 && sizeof(s64dsp_vpiece_t) == 16 && sizeof(s64dsp_vspan_t) == 8,
               "a record a line, or two spans");
_Static_assert(offsetof(s64dsp_plan_t, span) % 16 == 0 && offsetof(s64dsp_plan_t, entry) % 16 == 0 &&
               offsetof(s64dsp_plan_t, piece) % 16 == 0 && S64DSP_VSPANS % 2 == 0,
               "each voice's records start on a line");

/* The plan's walk and every function it calls, side by side in one section (about 10 KB): in the VR4300's 16 KB
 * direct-mapped instruction cache no part of it can then evict another, wherever the link puts it. Out of line and
 * apart, plan_piece shares lines with the silent voices' block loop, and each call evicts it. */
#ifdef N64
#define WALK_TEXT __attribute__((section(".text.s64dsp_walk")))
#else
#define WALK_TEXT
#endif

enum {
    R_ENVX = 0x08, R_OUTX = 0x09,
    R_MVOLL = 0x0c, R_MVOLR = 0x1c, R_EVOLL = 0x2c, R_EVOLR = 0x3c, R_KON = 0x4c, R_KOF = 0x5c, R_FLG = 0x6c,
    R_ENDX = 0x7c, R_EFB = 0x0d, R_PMON = 0x2d, R_NON = 0x3d, R_EON = 0x4d, R_DIR = 0x5d, R_ESA = 0x6d,
    R_EDL = 0x7d,
};

static const uint16_t kRates[32] = {
    0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1,
};

/* The interpolation table (fullsnes; zelda3's gaussValues). */
static const int16_t kGauss[512] = {
    0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000,
    0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x002, 0x002, 0x002, 0x002, 0x002,
    0x002, 0x002, 0x003, 0x003, 0x003, 0x003, 0x003, 0x004, 0x004, 0x004, 0x004, 0x004, 0x005, 0x005, 0x005, 0x005,
    0x006, 0x006, 0x006, 0x006, 0x007, 0x007, 0x007, 0x008, 0x008, 0x008, 0x009, 0x009, 0x009, 0x00A, 0x00A, 0x00A,
    0x00B, 0x00B, 0x00B, 0x00C, 0x00C, 0x00D, 0x00D, 0x00E, 0x00E, 0x00F, 0x00F, 0x00F, 0x010, 0x010, 0x011, 0x011,
    0x012, 0x013, 0x013, 0x014, 0x014, 0x015, 0x015, 0x016, 0x017, 0x017, 0x018, 0x018, 0x019, 0x01A, 0x01B, 0x01B,
    0x01C, 0x01D, 0x01D, 0x01E, 0x01F, 0x020, 0x020, 0x021, 0x022, 0x023, 0x024, 0x024, 0x025, 0x026, 0x027, 0x028,
    0x029, 0x02A, 0x02B, 0x02C, 0x02D, 0x02E, 0x02F, 0x030, 0x031, 0x032, 0x033, 0x034, 0x035, 0x036, 0x037, 0x038,
    0x03A, 0x03B, 0x03C, 0x03D, 0x03E, 0x040, 0x041, 0x042, 0x043, 0x045, 0x046, 0x047, 0x049, 0x04A, 0x04C, 0x04D,
    0x04E, 0x050, 0x051, 0x053, 0x054, 0x056, 0x057, 0x059, 0x05A, 0x05C, 0x05E, 0x05F, 0x061, 0x063, 0x064, 0x066,
    0x068, 0x06A, 0x06B, 0x06D, 0x06F, 0x071, 0x073, 0x075, 0x076, 0x078, 0x07A, 0x07C, 0x07E, 0x080, 0x082, 0x084,
    0x086, 0x089, 0x08B, 0x08D, 0x08F, 0x091, 0x093, 0x096, 0x098, 0x09A, 0x09C, 0x09F, 0x0A1, 0x0A3, 0x0A6, 0x0A8,
    0x0AB, 0x0AD, 0x0AF, 0x0B2, 0x0B4, 0x0B7, 0x0BA, 0x0BC, 0x0BF, 0x0C1, 0x0C4, 0x0C7, 0x0C9, 0x0CC, 0x0CF, 0x0D2,
    0x0D4, 0x0D7, 0x0DA, 0x0DD, 0x0E0, 0x0E3, 0x0E6, 0x0E9, 0x0EC, 0x0EF, 0x0F2, 0x0F5, 0x0F8, 0x0FB, 0x0FE, 0x101,
    0x104, 0x107, 0x10B, 0x10E, 0x111, 0x114, 0x118, 0x11B, 0x11E, 0x122, 0x125, 0x129, 0x12C, 0x130, 0x133, 0x137,
    0x13A, 0x13E, 0x141, 0x145, 0x148, 0x14C, 0x150, 0x153, 0x157, 0x15B, 0x15F, 0x162, 0x166, 0x16A, 0x16E, 0x172,
    0x176, 0x17A, 0x17D, 0x181, 0x185, 0x189, 0x18D, 0x191, 0x195, 0x19A, 0x19E, 0x1A2, 0x1A6, 0x1AA, 0x1AE, 0x1B2,
    0x1B7, 0x1BB, 0x1BF, 0x1C3, 0x1C8, 0x1CC, 0x1D0, 0x1D5, 0x1D9, 0x1DD, 0x1E2, 0x1E6, 0x1EB, 0x1EF, 0x1F3, 0x1F8,
    0x1FC, 0x201, 0x205, 0x20A, 0x20F, 0x213, 0x218, 0x21C, 0x221, 0x226, 0x22A, 0x22F, 0x233, 0x238, 0x23D, 0x241,
    0x246, 0x24B, 0x250, 0x254, 0x259, 0x25E, 0x263, 0x267, 0x26C, 0x271, 0x276, 0x27B, 0x280, 0x284, 0x289, 0x28E,
    0x293, 0x298, 0x29D, 0x2A2, 0x2A6, 0x2AB, 0x2B0, 0x2B5, 0x2BA, 0x2BF, 0x2C4, 0x2C9, 0x2CE, 0x2D3, 0x2D8, 0x2DC,
    0x2E1, 0x2E6, 0x2EB, 0x2F0, 0x2F5, 0x2FA, 0x2FF, 0x304, 0x309, 0x30E, 0x313, 0x318, 0x31D, 0x322, 0x326, 0x32B,
    0x330, 0x335, 0x33A, 0x33F, 0x344, 0x349, 0x34E, 0x353, 0x357, 0x35C, 0x361, 0x366, 0x36B, 0x370, 0x374, 0x379,
    0x37E, 0x383, 0x388, 0x38C, 0x391, 0x396, 0x39B, 0x39F, 0x3A4, 0x3A9, 0x3AD, 0x3B2, 0x3B7, 0x3BB, 0x3C0, 0x3C5,
    0x3C9, 0x3CE, 0x3D2, 0x3D7, 0x3DC, 0x3E0, 0x3E5, 0x3E9, 0x3ED, 0x3F2, 0x3F6, 0x3FB, 0x3FF, 0x403, 0x408, 0x40C,
    0x410, 0x415, 0x419, 0x41D, 0x421, 0x425, 0x42A, 0x42E, 0x432, 0x436, 0x43A, 0x43E, 0x442, 0x446, 0x44A, 0x44E,
    0x452, 0x455, 0x459, 0x45D, 0x461, 0x465, 0x468, 0x46C, 0x470, 0x473, 0x477, 0x47A, 0x47E, 0x481, 0x485, 0x488,
    0x48C, 0x48F, 0x492, 0x496, 0x499, 0x49C, 0x49F, 0x4A2, 0x4A6, 0x4A9, 0x4AC, 0x4AF, 0x4B2, 0x4B5, 0x4B7, 0x4BA,
    0x4BD, 0x4C0, 0x4C3, 0x4C5, 0x4C8, 0x4CB, 0x4CD, 0x4D0, 0x4D2, 0x4D5, 0x4D7, 0x4D9, 0x4DC, 0x4DE, 0x4E0, 0x4E3,
    0x4E5, 0x4E7, 0x4E9, 0x4EB, 0x4ED, 0x4EF, 0x4F1, 0x4F3, 0x4F5, 0x4F6, 0x4F8, 0x4FA, 0x4FB, 0x4FD, 0x4FF, 0x500,
    0x502, 0x503, 0x504, 0x506, 0x507, 0x508, 0x50A, 0x50B, 0x50C, 0x50D, 0x50E, 0x50F, 0x510, 0x511, 0x511, 0x512,
    0x513, 0x514, 0x514, 0x515, 0x516, 0x516, 0x517, 0x517, 0x517, 0x518, 0x518, 0x518, 0x518, 0x518, 0x519, 0x519,
};

_Static_assert(sizeof(s64dsp_t) <= 8192 - 64, "s64dsp_t must fit the data cache with room to spare (s64dsp.h)");
_Static_assert(RUN == sizeof(((s64dsp_t *)0)->work.ml) / sizeof(int16_t), "work arrays hold a run");

/* The four weights for interpolation point o, oldest sample first, side by side: one cache line holds two points. */
static void gauss4_init(s64dsp_t *d) {
    for (int o = 0; o < 256; o++) {
        d->gauss4[o][0] = kGauss[0xff - o];
        d->gauss4[o][1] = kGauss[0x1ff - o];
        d->gauss4[o][2] = kGauss[0x100 + o];
        d->gauss4[o][3] = kGauss[o];
    }
    d->gauss4_ready = true;
}

static inline int clamp16(int x) {
    return x < -0x8000 ? -0x8000 : (x > 0x7fff ? 0x7fff : x);
}

/* dsp_getSample: the four samples around the pitch counter, weighted. The first three sums wrap to 16 bits, the
 * last one clamps. */
static inline int gauss(const int16_t (*g4)[4], const int16_t *buf, unsigned counter) {
    const int16_t *b = buf + (counter >> 12);
    const int16_t *w = g4[(counter >> 4) & 0xff];
    int out = (w[0] * b[0]) >> 10;
    out += (w[1] * b[1]) >> 10;
    out += (w[2] * b[2]) >> 10;
    out = (int16_t)out;
    out += (w[3] * b[3]) >> 10;
    return clamp16(out) >> 1;
}

/* Whether [a, a + len) of sound RAM meets the echo buffer, the stretch the echo can still write before it wraps
 * included, while echo writes are on (s64dsp.h: the one order difference). */
static inline __attribute__((always_inline)) bool in_region(unsigned esa, unsigned size, unsigned a, unsigned len) {
    if (size > 0x10000 - len)
        return true;
    return ((a - esa) & 0xffff) < size || ((esa - a) & 0xffff) < len;
}

static inline __attribute__((always_inline)) bool in_echo(const s64dsp_t *d, unsigned a, unsigned len) {
    if (d->split.on) {          /* every echo buffer the job writes: its echo writes come after all its voices */
        for (int i = 0; i < d->split.n; i++)
            if (in_region(d->split.esa[i], d->split.size, a, len))
                return true;
        return false;
    }
    if (!d->echo_writes)
        return false;
    unsigned size = (unsigned)d->edl * 4;
    unsigned reach = ((unsigned)d->echo_index + d->echo_remain) * 4;
    if (reach > size)
        size = reach;
    if (size > 0x10000 - len)
        return true;
    return ((a - d->esa) & 0xffff) < size || ((d->esa - a) & 0xffff) < len;
}

/* One BRR sample: the nibble n (-8..7) scaled by the block's shift ((n << shift) >> 1; shifts 13-15 give -4096 or 0,
 * which is ((n >> 3) << 13) >> 1, so rs and ls carry both), the filter, the clamp and the cut to 15 bits. */
#define BRR_STEP(n, FILTER)                                             \
    do {                                                                \
        int s_ = (int)((unsigned)((n) >> rs) << ls) >> 1;               \
        s_ += FILTER;                                                   \
        s_ = clamp16(s_);                                               \
        s_ = (int)((unsigned)s_ << 17) >> 17;                           \
        older = old;                                                    \
        old = s_;                                                       \
        *o++ = (int16_t)s_;                                             \
    } while (0)

/* The block's 16 samples for one filter: each byte's high nibble first. */
#define BRR_BLOCK(FILTER)                                               \
    for (int k = 0; k < 8; k++) {                                       \
        int hi = (int)((unsigned)bytes[k] << 24) >> 28;                 \
        int lo = (int)((unsigned)bytes[k] << 28) >> 28;                 \
        BRR_STEP(hi, FILTER);                                           \
        BRR_STEP(lo, FILTER);                                           \
    }

/* dsp_decodeBrr: the next block of 16 samples. Returns true where the last block ended without a loop, which puts
 * the voice in release with its envelope at 0 (the caller holds those in registers). */
static bool decode_brr(s64dsp_t *d, s64dsp_voice_t *v, int ch) {
    const uint8_t *ram = d->aram;
    int16_t *b = v->buf;
    bool released = false;
    b[0] = b[16];
    b[1] = b[17];
    b[2] = b[18];
    if (v->flags == 1 || v->flags == 3) {
        uint16_t sp = (uint16_t)(d->dir + 4 * v->srcn);
        if (in_echo(d, (uint16_t)(sp + 2), 2))
            d->echo_overlaps++;
        v->addr = (uint16_t)(ram[(uint16_t)(sp + 2)] | ram[(uint16_t)(sp + 3)] << 8);
        released = v->flags == 1;
        d->regs[R_ENDX] |= (uint8_t)(1 << ch);
    }
    unsigned a = v->addr;
    if (in_echo(d, a, 9))
        d->echo_overlaps++;
    unsigned header = ram[a];
    uint8_t bytes[8];
    if (a <= 0xffff - 8) {
        memcpy(bytes, ram + a + 1, 8);
    } else {
        for (int k = 0; k < 8; k++)
            bytes[k] = ram[(a + 1 + k) & 0xffff];
    }
    v->addr = (uint16_t)(a + 9);
    v->flags = header & 3;
    int shift = header >> 4;
    const int rs = shift <= 12 ? 0 : 3, ls = shift <= 12 ? shift : 13;
    int old = v->old, older = v->older;
    int16_t *o = b + 3;
    switch ((header >> 2) & 3) {
    case 0: BRR_BLOCK(0); break;
    case 1: BRR_BLOCK(old + (-old >> 4)); break;
    case 2: BRR_BLOCK(2 * old + ((3 * -old) >> 5) - older + (older >> 4)); break;
    case 3: BRR_BLOCK(2 * old + ((13 * -old) >> 6) - older + ((3 * older) >> 4)); break;
    }
    v->old = (int16_t)old;
    v->older = (int16_t)older;
    return released;
}

/* A write to voice register r (0-7) of v: s64dsp_write's and the plan's (plan_write_voice). */
static inline __attribute__((always_inline)) void voice_reg(s64dsp_voice_t *v, unsigned r, unsigned val) {
    switch (r) {
    case 0x0: v->vol_l = (int8_t)val; break;
    case 0x1: v->vol_r = (int8_t)val; break;
    case 0x2: v->pitch = (uint16_t)((v->pitch & 0x3f00) | val); break;
    case 0x3: v->pitch = (uint16_t)(((v->pitch & 0x00ff) | (val << 8)) & 0x3fff); break;
    case 0x4: v->srcn = (uint8_t)val; break;
    case 0x5:
        v->rates[0] = kRates[(val & 0xf) * 2 + 1];
        v->rates[1] = kRates[((val & 0x70) >> 4) * 2 + 16];
        v->use_gain = (val & 0x80) == 0;
        break;
    case 0x6:
        v->rates[2] = kRates[val & 0x1f];
        v->sustain = (uint16_t)((((val & 0xe0) >> 5) + 1) * 0x100);
        break;
    case 0x7:
        v->direct_gain = (val & 0x80) == 0;
        if (val & 0x80) {
            v->gain_mode = (uint8_t)((val & 0x60) >> 5);
            v->rates[3] = kRates[val & 0x1f];
        } else {
            v->gain_value = (uint16_t)((val & 0x7f) * 16);
        }
        break;
    }
}

/* A key-on of voice ch (KON), as s64dsp_write makes it, with dir for DIR. */
static inline __attribute__((always_inline)) void voice_kon(s64dsp_t *d, int ch, unsigned dir) {
    s64dsp_voice_t *k = &d->v[ch];
    k->flags = 0;
    uint16_t sp = (uint16_t)(dir + 4 * k->srcn);
    if (d->split.on && in_echo(d, sp, 2))
        d->echo_overlaps++;
    k->addr = (uint16_t)(d->aram[sp] | d->aram[(uint16_t)(sp + 1)] << 8);
    volatile int16_t *b = k->buf;       /* stores, not a call to memset (the walk's section: WALK_TEXT) */
    for (int i = 0; i < 19; i++)
        b[i] = 0;
    k->env = 0;
    k->state = k->use_gain ? 3 : 0;
}

/* The pitch under pitch modulation by the previous voice's sample. */
static inline unsigned pmod_pitch(unsigned pitch, int prev_out) {
    int factor = (prev_out >> 4) + 0x400;
    unsigned p = (uint16_t)(((int)pitch * factor) >> 10);
    return p > 0x3fff ? 0x3fff : p;
}

static inline uint16_t exp_decrease(uint16_t env) {
    return (uint16_t)(env - ((((int)env - 1) >> 8) + 1));
}

/* The voice loop's common case: m samples with nothing happening in them but the samples themselves. No block
 * starts (the pitch counter stays at or below 0xffff), the envelope is constant (rel false) or takes release steps
 * (rel true: 8 a sample, down to 0), no noise, no pitch modulation, no reset. The same arithmetic as the exact path
 * below, without its tests. Returns the last sample. */
static inline __attribute__((always_inline)) int stretch(const int16_t (*g4)[4], const int16_t *buf,
                                                         unsigned *counter_io, unsigned pitch,
                                                         uint16_t *env_io, int m, int vl, int vr, int16_t *ml,
                                                         int16_t *mr, int16_t *el, int16_t *er, const bool echo,
                                                         const bool rel) {
    unsigned counter = *counter_io;
    unsigned env = *env_io;
    int out = 0;
    for (int j = 0; j < m; j++) {
        counter += pitch;
        int s = gauss(g4, buf, counter);
        if (rel)
            env = env >= 8 ? env - 8 : 0;
        out = (s * (int)env) >> 11;
        int cl = (out * vl) >> 6, cr = (out * vr) >> 6;
        ml[j] = (int16_t)clamp16(ml[j] + cl);
        mr[j] = (int16_t)clamp16(mr[j] + cr);
        if (echo) {
            el[j] = (int16_t)clamp16(el[j] + cl);
            er[j] = (int16_t)clamp16(er[j] + cr);
        }
    }
    *counter_io = counter;
    *env_io = (uint16_t)env;
    return out;
}

/* One voice's n samples (dsp_cycleChannel n times), mixed into the run's accumulators: main l/r always, echo l/r
 * when the voice's echo bit is on, each addition clamped as dsp_cycle and dsp_handleEcho clamp it. pm_in: the
 * previous voice's samples where this voice is pitch modulated; pm_out: where to leave this voice's samples for
 * the next one. */
static void voice_run(s64dsp_t *d, int ch, int n, int16_t *ml, int16_t *mr, int16_t *el, int16_t *er,
                      const int16_t *noise_at, const int16_t *pm_in, int16_t *pm_out) {
    s64dsp_voice_t *v = &d->v[ch];
    unsigned counter = v->counter;
    const unsigned pitch = v->pitch;
    unsigned state = v->state;
    uint16_t env = v->env;
    uint16_t rc = v->rate_counter;
    int out = v->out;
    const int vl = v->vol_l, vr = v->vol_r;
    const bool echo = v->echo, noise = v->noise, reset = d->reset;
    const bool direct_ok = v->use_gain && v->direct_gain;
    const bool plain = !noise && !pm_in && !pm_out && !reset;
    int i = 0;
    while (i < n) {
        if (state == 4 && env == 0)
            break;              /* released and silent from here on: see below */
        if (plain) {
            /* How many samples from here hold no event: no block start, no envelope step but release's. */
            int m = n - i;
            if (pitch != 0 && (0xffff - counter) / pitch < (unsigned)m)
                m = (int)((0xffff - counter) / pitch);
            bool rel = state == 4;
            if (!rel) {
                unsigned rate = v->rates[state];
                if (!direct_ok && rate != 0) {
                    unsigned q = (unsigned)rc + 1 >= rate ? 0 : rate - rc - 1;
                    if (q < (unsigned)m)
                        m = (int)q;
                }
            }
            if (m > 0) {
                if (!rel && direct_ok)
                    env = v->gain_value;        /* direct gain: set every sample */
                else if (!rel && v->rates[state] != 0)
                    rc = (uint16_t)(rc + m);    /* counted towards the next step, which is not in these m */
                if (rel)
                    out = echo ? stretch(d->gauss4, v->buf, &counter, pitch, &env, m, vl, vr, ml + i, mr + i, el + i, er + i, true, true)
                               : stretch(d->gauss4, v->buf, &counter, pitch, &env, m, vl, vr, ml + i, mr + i, el + i, er + i, false, true);
                else if (env == 0) {
                    counter += (unsigned)m * pitch;     /* every sample 0, nothing added */
                    out = 0;
                } else
                    out = echo ? stretch(d->gauss4, v->buf, &counter, pitch, &env, m, vl, vr, ml + i, mr + i, el + i, er + i, true, false)
                               : stretch(d->gauss4, v->buf, &counter, pitch, &env, m, vl, vr, ml + i, mr + i, el + i, er + i, false, false);
                i += m;
                continue;
            }
        }
        /* One sample exactly as dsp_cycleChannel: a block starts, the envelope steps, noise, pitch modulation or
         * reset. */
        unsigned p = pm_in ? pmod_pitch(pitch, pm_in[i]) : pitch;
        counter += p;
        if (counter > 0xffff) {
            counter &= 0xffff;
            uint32_t t0 = CLOCK();
            bool released = decode_brr(d, v, ch);
            d->stats.ticks_decode += (uint32_t)(CLOCK() - t0);
            d->stats.decodes_sounding++;
            if (released) {
                state = 4;
                env = 0;
            }
        }
        int s = noise ? noise_at[i] : gauss(d->gauss4, v->buf, counter);
        if (reset) {
            state = 4;
            env = 0;
        }
        /* The envelope. */
        bool direct = state != 4 && direct_ok;
        unsigned rate = state == 4 ? 0 : v->rates[state];
        if (state != 4 && !direct && rate != 0)
            rc++;
        if (state == 4 || (!direct && rc >= rate && rate != 0)) {
            if (state != 4)
                rc = 0;
            switch (state) {
            case 0:     /* attack */
                env += v->rates[0] == 1 ? 1024 : 32;
                if (env >= 0x7e0)
                    state = 1;
                if (env > 0x7ff)
                    env = 0x7ff;
                break;
            case 1:     /* decay */
                env = exp_decrease(env);
                if (env < v->sustain)
                    state = 2;
                break;
            case 2:     /* sustain */
                env = exp_decrease(env);
                break;
            case 3:     /* gain */
                switch (v->gain_mode) {
                case 0: env -= 32; if (env > 0x7ff) env = 0; break;        /* linear decrease */
                case 1: env = exp_decrease(env); break;                      /* exponential decrease */
                case 2: env += 32; if (env > 0x7ff) env = 0; break;        /* linear increase: zelda3 wraps */
                case 3: env += env < 0x600 ? 32 : 8; if (env > 0x7ff) env = 0; break;   /* bent increase */
                }
                break;
            case 4:     /* release */
                env -= 8;
                if (env > 0x7ff)
                    env = 0;
                break;
            }
        }
        if (direct)
            env = v->gain_value;
        out = (int16_t)((s * env) >> 11);
        if (pm_out)
            pm_out[i] = (int16_t)out;
        int cl = (out * vl) >> 6, cr = (out * vr) >> 6;
        ml[i] = (int16_t)clamp16(ml[i] + cl);
        mr[i] = (int16_t)clamp16(mr[i] + cr);
        if (echo) {
            el[i] = (int16_t)clamp16(el[i] + cl);
            er[i] = (int16_t)clamp16(er[i] + cr);
        }
        i++;
    }
    d->stats.voice_samples_sounding += (uint64_t)i;
    d->stats.voice_samples_silent += (uint64_t)(n - i);
    if (i < n) {
        /* Release at envelope 0 is a fixed point: each step takes 8 and wraps back to 0, a block's end flag sets
         * the same, and only a key-on (between runs) leaves it. Every sample from here is 0 and adds nothing to
         * the clamped sums; the pitch counter and the sample decoding still move on, as in dsp_cycle. */
        for (; i < n; i++) {
            unsigned p = pm_in ? pmod_pitch(pitch, pm_in[i]) : pitch;
            counter += p;
            if (counter > 0xffff) {
                counter &= 0xffff;
                uint32_t t0 = CLOCK();
                decode_brr(d, v, ch);
                d->stats.ticks_decode += (uint32_t)(CLOCK() - t0);
                d->stats.decodes_silent++;
            }
            if (pm_out)
                pm_out[i] = 0;
        }
        out = 0;
    }
    v->counter = (uint16_t)counter;
    v->state = (uint8_t)state;
    v->env = env;
    v->rate_counter = rc;
    v->out = (int16_t)out;
    d->regs[(ch << 4) | R_ENVX] = (uint8_t)(env >> 4);
    d->regs[(ch << 4) | R_OUTX] = (uint8_t)(out >> 7);
}

/* The voices of n samples (n <= RUN) into the sums ml, mr, el, er (the run's work arrays, or a split job's frame). */
static void voices(s64dsp_t *d, int n, int16_t *ml, int16_t *mr, int16_t *el, int16_t *er) {
    int16_t *noise_at = d->work.noise_at;
    int16_t (*pm)[RUN] = d->work.pm;

    /* The noise generator steps after the voices in each sample: a voice in sample i hears its value before
     * step i. */
    bool any_noise = false;
    for (int ch = 0; ch < 8; ch++)
        any_noise |= d->v[ch].noise;
    if (any_noise || d->noise_rate != 0) {
        int16_t ns = d->noise;
        uint16_t nc = d->noise_counter;
        const uint16_t nr = d->noise_rate;
        for (int i = 0; i < n; i++) {
            noise_at[i] = ns;
            if (nr != 0) {
                nc++;
                if (nc >= nr) {
                    int bit = (ns & 1) ^ ((ns >> 1) & 1);
                    ns = (int16_t)(((ns >> 1) & 0x3fff) | (bit << 14));
                    ns = (int16_t)(((int16_t)((ns & 0x7fff) << 1)) >> 1);
                    nc = 0;
                }
            }
        }
        d->noise = ns;
        d->noise_counter = nc;
    }

    memset(ml, 0, n * sizeof(ml[0]));
    memset(mr, 0, n * sizeof(mr[0]));
    memset(el, 0, n * sizeof(el[0]));
    memset(er, 0, n * sizeof(er[0]));
    const int16_t *pm_in = NULL;
    uint32_t t_voices = CLOCK();
    for (int ch = 0; ch < 8; ch++) {
        int16_t *pm_out = ch < 7 && d->v[ch + 1].pmod ? pm[ch & 1] : NULL;
        voice_run(d, ch, n, ml, mr, el, er, noise_at, ch > 0 && d->v[ch].pmod ? pm_in : NULL, pm_out);
        pm_in = pm_out;
    }
    d->stats.ticks_voices += (uint32_t)(CLOCK() - t_voices);
    d->stats.runs++;
    d->stats.samples += (uint64_t)n;
}

/* The registers the echo and output step reads. */
static void post_params(const s64dsp_t *d, s64dsp_post_t *p) {
    p->mvol_l = d->mvol_l;
    p->mvol_r = d->mvol_r;
    p->evol_l = d->evol_l;
    p->evol_r = d->evol_r;
    p->efb = d->efb;
    p->flags = (uint8_t)((d->mute ? S64DSP_POST_MUTE : 0) | (d->echo_writes ? S64DSP_POST_ECHO_WRITES : 0));
    p->esa = d->esa;
    p->edl = d->edl;
    memcpy(p->fir, d->fir, sizeof(p->fir));
}

/* The echo and output of n samples (n <= RUN) from their sums, with the registers in p. */
static void post_run(s64dsp_t *d, const int16_t *ml, const int16_t *mr, const int16_t *el, const int16_t *er, int n,
                     const s64dsp_post_t *p) {
    uint32_t t_out = CLOCK();
    /* Master volume, echo and output, one sample at a time (dsp_cycle after its voices, dsp_handleEcho). The echo
     * filter's history runs as a flat array, oldest first: h[0..6] the seven values before this run, h[7 + i]
     * sample i's, so sample i's taps are h[i..i+7] (zelda3: the ring at fir_index + 1 + k). */
    uint8_t *ram = d->aram;
    const unsigned fi = d->fir_index;
    int16_t *hl = d->work.hl, *hr = d->work.hr;
    for (int j = 0; j < 7; j++) {
        hl[j] = d->fir_l[(fi + 1 + j) & 7];
        hr[j] = d->fir_r[(fi + 1 + j) & 7];
    }
    const int c0 = p->fir[0], c1 = p->fir[1], c2 = p->fir[2], c3 = p->fir[3];
    const int c4 = p->fir[4], c5 = p->fir[5], c6 = p->fir[6], c7 = p->fir[7];
    uint16_t eidx = d->echo_index, erem = d->echo_remain;
    const unsigned esa = p->esa;
    const uint16_t edl = p->edl;
    const int mvl = p->mvol_l, mvr = p->mvol_r, evl = p->evol_l, evr = p->evol_r, efb = p->efb;
    const bool writes = (p->flags & S64DSP_POST_ECHO_WRITES) != 0, mute = (p->flags & S64DSP_POST_MUTE) != 0;
    int16_t *outp = d->samples + d->nsamples * 2;
    int room = S64DSP_FRAME - d->nsamples;
    for (int i = 0; i < n; i++) {
        int l = clamp16((ml[i] * mvl) >> 7);
        int r = clamp16((mr[i] * mvr) >> 7);
        unsigned adr = (esa + eidx * 4u) & 0xffff;
        hl[7 + i] = (int16_t)((int16_t)(ram[adr] | ram[(adr + 1) & 0xffff] << 8) >> 1);
        hr[7 + i] = (int16_t)((int16_t)(ram[(adr + 2) & 0xffff] | ram[(adr + 3) & 0xffff] << 8) >> 1);
        const int16_t *x = hl + i, *y = hr + i;
        int sl = ((x[0] * c0) >> 6) + ((x[1] * c1) >> 6) + ((x[2] * c2) >> 6) + ((x[3] * c3) >> 6) +
                 ((x[4] * c4) >> 6) + ((x[5] * c5) >> 6) + ((x[6] * c6) >> 6);
        int sr = ((y[0] * c0) >> 6) + ((y[1] * c1) >> 6) + ((y[2] * c2) >> 6) + ((y[3] * c3) >> 6) +
                 ((y[4] * c4) >> 6) + ((y[5] * c5) >> 6) + ((y[6] * c6) >> 6);
        sl = clamp16((int16_t)sl + ((x[7] * c7) >> 6));     /* the first seven wrap to 16 bits, the last clamps */
        sr = clamp16((int16_t)sr + ((y[7] * c7) >> 6));
        l = clamp16(l + ((sl * evl) >> 7));
        r = clamp16(r + ((sr * evr) >> 7));
        if (writes) {
            int il = clamp16(el[i] + ((sl * efb) >> 7)) & 0xfffe;
            int ir = clamp16(er[i] + ((sr * efb) >> 7)) & 0xfffe;
            ram[adr] = (uint8_t)il;
            ram[(adr + 1) & 0xffff] = (uint8_t)(il >> 8);
            ram[(adr + 2) & 0xffff] = (uint8_t)ir;
            ram[(adr + 3) & 0xffff] = (uint8_t)(ir >> 8);
        }
        eidx++;
        if (--erem == 0) {
            erem = edl;
            eidx = 0;
        }
        if (mute)
            l = r = 0;
        if (i < room) {
            outp[i * 2] = (int16_t)l;
            outp[i * 2 + 1] = (int16_t)r;
        }
    }
    if (room > 0)
        d->nsamples = (uint16_t)(d->nsamples + (n < room ? n : room));
    /* The ring as zelda3 leaves it: the eight newest values, the oldest at the new fir_index. */
    const unsigned fn = (fi + n) & 7;
    for (int j = 0; j < 8; j++) {
        d->fir_l[(fn + j) & 7] = hl[n - 1 + j];
        d->fir_r[(fn + j) & 7] = hr[n - 1 + j];
    }
    d->fir_index = (uint8_t)fn;
    d->echo_index = eidx;
    d->echo_remain = erem;
    d->even_cycle ^= n & 1;
    d->stats.ticks_out += (uint32_t)(CLOCK() - t_out);
}

static void run(s64dsp_t *d, int n) {
    voices(d, n, d->work.ml, d->work.mr, d->work.el, d->work.er);
    s64dsp_post_t p;
    post_params(d, &p);
    post_run(d, d->work.ml, d->work.mr, d->work.el, d->work.er, n, &p);
}

void s64dsp_run(s64dsp_t *d, int n) {
    if (!d->gauss4_ready)
        gauss4_init(d);
    while (n > 0) {
        int k = n < RUN ? n : RUN;
        run(d, k);
        n -= k;
    }
}

void s64dsp_render(s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples) {
    int pos = 0, k = 0;
    for (;;) {
        while (k < nw && w[k].at <= pos)
            s64dsp_write(d, w[k].reg, w[k].val), k++;
        int next = k < nw && w[k].at < nsamples ? w[k].at : nsamples;
        if (next > pos) {
            s64dsp_run(d, next - pos);
            pos = next;
        } else if (pos >= nsamples) {
            while (k < nw)
                s64dsp_write(d, w[k].reg, w[k].val), k++;
            return;
        }
    }
}

/* The job's voices for n more samples (n <= RUN) at sample pos, into the frame and its segment table. */
static void split_run(s64dsp_t *d, int pos, int n, s64dsp_frame_t *f) {
    s64dsp_post_t p;
    post_params(d, &p);
    s64dsp_post_t *last = f->nseg ? &f->seg[f->nseg - 1] : NULL;
    p.start = last ? last->start : 0;
    p.n = last ? last->n : 0;
    if (!last || memcmp(&p, last, sizeof(p)) != 0 || last->start + last->n != pos) {
        /* a new segment (S64DSP_SEGS - 1 write positions at most) */
        if (f->nseg == S64DSP_SEGS)
            __builtin_trap();
        p.start = (uint16_t)pos;
        p.n = 0;
        f->seg[f->nseg++] = p;
        last = &f->seg[f->nseg - 1];
        /* its echo buffer, for the overlap count */
        if (p.flags & S64DSP_POST_ECHO_WRITES) {
            bool known = false;
            for (int i = 0; i < d->split.n; i++)
                known |= d->split.esa[i] == p.esa;
            if (!known) {
                if (d->split.n < 8)
                    d->split.esa[d->split.n++] = p.esa;
                else
                    d->split.size = 0x10000;        /* too many: count every block (none expected) */
            }
        }
        if ((uint32_t)p.edl * 4 > d->split.size)
            d->split.size = (uint32_t)p.edl * 4;
    }
    /* The voices add into the run's work arrays, inside the block that fits the data cache, and the sums are copied
     * out after: adding into the frame in place made its lines and the block's (the interpolation table, the
     * voices' sample buffers) evict each other sample by sample. */
    voices(d, n, d->work.ml, d->work.mr, d->work.el, d->work.er);
    memcpy(f->sums[0] + pos, d->work.ml, (size_t)n * sizeof(int16_t));
    memcpy(f->sums[1] + pos, d->work.mr, (size_t)n * sizeof(int16_t));
    memcpy(f->sums[2] + pos, d->work.el, (size_t)n * sizeof(int16_t));
    memcpy(f->sums[3] + pos, d->work.er, (size_t)n * sizeof(int16_t));
    last->n = (uint16_t)(last->n + n);
}

void s64dsp_render_voices(s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples, s64dsp_frame_t *f) {
    if (nsamples < 0 || nsamples > S64DSP_FRAME_GROUPS * 8)
        __builtin_trap();               /* a job is at most a frame's samples */
    if (!d->gauss4_ready)
        gauss4_init(d);
    f->nseg = 0;
    f->nsamples = (uint16_t)nsamples;
    /* The echo buffer as the job starts: the stretch it can still write before it wraps. */
    d->split.on = true;
    d->split.n = 0;
    d->split.size = ((uint32_t)d->echo_index + d->echo_remain) * 4;
    if (d->echo_writes)
        d->split.esa[d->split.n++] = d->esa;
    int pos = 0, k = 0;
    for (;;) {
        while (k < nw && w[k].at <= pos)
            s64dsp_write(d, w[k].reg, w[k].val), k++;
        int next = k < nw && w[k].at < nsamples ? w[k].at : nsamples;
        if (next > pos) {
            while (pos < next) {
                int n = next - pos < RUN ? next - pos : RUN;
                split_run(d, pos, n, f);
                pos += n;
            }
        } else if (pos >= nsamples) {
            while (k < nw)
                s64dsp_write(d, w[k].reg, w[k].val), k++;
            break;
        }
    }
    d->split.on = false;
}

void s64dsp_post(s64dsp_t *d, const s64dsp_frame_t *f) {
    for (int g = 0; g < f->nseg; g++) {
        const s64dsp_post_t *p = &f->seg[g];
        for (int done = 0; done < p->n;) {
            int n = p->n - done < RUN ? p->n - done : RUN;
            int s = p->start + done;
            post_run(d, f->sums[0] + s, f->sums[1] + s, f->sums[2] + s, f->sums[3] + s, n, p);
            done += n;
        }
    }
}

/* ---- The voices' plan (s64dsp.h: s64dsp_plan_voices) ----
 *
 * The walk goes voice by voice. Pass 1 applies each write's effect on the DSP as a whole (the registers as read back,
 * the echo and output step's segments, the noise generator) and touches no voice. Pass 2 then takes each voice through
 * the whole job, applying the writes that concern it at their positions (its registers; its bits of KON, KOF, EON, PMON
 * and NON; FLG's reset and DIR, as the voice sees them there) and stopping only at those. In a plan the voices are
 * independent (no noise, no pitch modulation), so the order of the work changes no result; going by position instead
 * made every voice load and store its state at every write and every window (about 25 runs a frame, 8 voices each), and
 * kept 24 of the plan's lines in use at once.
 */

/* Whether the job can be planned: from the DSP's state and the writes, before anything changes. */
static WALK_TEXT int plan_check(const s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples, unsigned flags) {
    if (nsamples <= 0)
        return S64DSP_PLAN_EMPTY;
    const int last = (nsamples - 1) / S64DSP_VWIN;
    uint8_t noise = 0, pmod = 0;
    for (int ch = 0; ch < 8; ch++) {
        noise |= (uint8_t)(d->v[ch].noise << ch);
        pmod |= (uint8_t)(d->v[ch].pmod << ch);
    }
    if (noise || (pmod & 0xfe))
        return S64DSP_PLAN_NOISE_PMOD;
    if ((flags & S64DSP_PLAN_EDL8) && d->edl < 8)
        return S64DSP_PLAN_EDL;
    uint8_t kons[S64DSP_VWINS][8], pieces[S64DSP_VWINS][8];
    uint16_t kons_all[8] = { 0 }, pieces_all[8] = { 0 };
    memset(kons, 0, sizeof(kons));
    memset(pieces, 0, sizeof(pieces));
    int vol_at[8];                  /* the last position counted for a voice's volume or echo bit */
    for (int ch = 0; ch < 8; ch++)
        vol_at[ch] = -1;
    for (int i = 0; i < nw; i++) {
        const unsigned reg = w[i].reg, val = w[i].val;
        if ((reg == R_NON && val) || (reg == R_PMON && (val & 0xfe)))
            return S64DSP_PLAN_NOISE_PMOD;
        if ((flags & S64DSP_PLAN_EDL8) && reg == R_EDL && (val & 0xf) == 0)
            return S64DSP_PLAN_EDL;
        unsigned touched;           /* voices whose volume or echo bit this write sets */
        if (reg == R_KON) {
            const int win = w[i].at / S64DSP_VWIN > last ? last : w[i].at / S64DSP_VWIN;
            for (int ch = 0; ch < 8; ch++) {
                if (val & (1u << ch)) {
                    if (++kons[win][ch] > S64DSP_VKON_WIN)
                        return S64DSP_PLAN_KEYONS;
                    kons_all[ch]++;
                }
            }
            continue;
        } else if (reg == R_EON) {
            touched = 0xff;
        } else if (reg < 0x80 && (reg & 0xf) <= 1) {
            touched = 1u << (reg >> 4);
        } else {
            continue;
        }
        const int win = w[i].at / S64DSP_VWIN > last ? last : w[i].at / S64DSP_VWIN;
        for (int ch = 0; ch < 8; ch++) {
            if ((touched >> ch & 1) && vol_at[ch] != w[i].at) {
                vol_at[ch] = w[i].at;
                if (++pieces[win][ch] > S64DSP_VPIECES_WIN - 1)
                    return S64DSP_PLAN_PIECES;
                pieces_all[ch]++;
            }
        }
    }
    for (int ch = 0; ch < 8; ch++) {
        if (8 * (last + 1) + kons_all[ch] > S64DSP_VENTRIES || (last + 1) + pieces_all[ch] > S64DSP_VPIECES)
            return S64DSP_PLAN_ENTRIES;
    }
    return S64DSP_PLAN_OK;
}

/* For pass 2: the voices whose walk must apply this write at its position (bit ch: voice ch's), as pass 1 meets it
 * (d: the DSP before the write; eon: the echo bits before it). Its own registers but the shared ones; its bits of KON
 * (a key-on) and KOF (a key-off); EON's bits that change; every voice where FLG changes the reset bit or DIR the
 * directory. Every other effect on a voice is pass 1's (plan_write_global): nothing the walk reads. */
static inline __attribute__((always_inline)) unsigned write_stops(const s64dsp_t *d, unsigned eon, unsigned reg,
                                                                  unsigned val) {
    if (reg < 0x80 && (reg & 0xf) <= 9)
        return 1u << (reg >> 4);
    switch (reg) {
    case R_KON: case R_KOF: return val;
    case R_EON: return (eon ^ val) & 0xff;
    case R_FLG: return ((val & 0x80) != 0) != d->reset ? 0xff : 0;
    case R_DIR: return (val << 8) != d->dir ? 0xff : 0;
    }
    return 0;
}

/* Pass 1: a write as s64dsp_write makes it, but what the voices' walks read (pass 2: plan_write_voice). Of a voice's
 * state it sets only key_on, key_off, pmod and noise, which nothing in the walk reads. at: its position (ENDX: see
 * plan_block). */
static WALK_TEXT void plan_write_global(s64dsp_t *d, unsigned reg, unsigned val, int at) {
    if (reg >= 0x80) {
        d->bad_writes++;
        return;
    }
    switch (reg) {
    case R_KON:
        for (int ch = 0; ch < 8; ch++)
            d->v[ch].key_on = false;            /* zelda3 sets the bit and clears it at once */
        break;
    case R_KOF:
        for (int ch = 0; ch < 8; ch++)
            d->v[ch].key_off = (val >> ch) & 1;
        break;
    case R_PMON: for (int ch = 0; ch < 8; ch++) d->v[ch].pmod = (val >> ch) & 1; break;
    case R_NON: for (int ch = 0; ch < 8; ch++) d->v[ch].noise = (val >> ch) & 1; break;
    case R_MVOLL: d->mvol_l = (int8_t)val; break;
    case R_MVOLR: d->mvol_r = (int8_t)val; break;
    case R_EVOLL: d->evol_l = (int8_t)val; break;
    case R_EVOLR: d->evol_r = (int8_t)val; break;
    case R_FLG:
        d->reset = (val & 0x80) != 0;
        d->mute = (val & 0x40) != 0;
        d->echo_writes = (val & 0x20) == 0;
        d->noise_rate = kRates[val & 0x1f];
        break;
    case R_ENDX: val = 0; d->pw.endx_at = at; break;     /* any write clears it */
    case R_EFB: d->efb = (int8_t)val; break;
    case R_DIR: d->dir = (uint16_t)(val << 8); break;
    case R_ESA: d->esa = (uint16_t)(val << 8); break;
    case R_EDL:
        d->edl = (uint16_t)((val & 0xf) * 512);
        if (d->edl == 0)
            d->edl = 1;
        break;
    default:
        if ((reg & 0xf) == 0xf)
            d->fir[reg >> 4] = (int8_t)val;
        break;
    }
    d->regs[reg] = (uint8_t)val;
}

/* Voice ch's window for a record at sample s: a new window starts its buffer states from 0. */
static inline __attribute__((always_inline)) int plan_win(s64dsp_t *d, int ch, unsigned s) {
    const int w = (int)(s / S64DSP_VWIN);
    if (w != d->pw.vw[ch]) {
        d->pw.vw[ch] = (int8_t)w;
        d->pw.k[ch] = 0;
    }
    return w;
}

/* A key-on of voice ch before sample s: its buffer zeroed, two states on. */
static WALK_TEXT void plan_kon(s64dsp_t *d, s64dsp_plan_t *p, int ch, unsigned s) {
    const int w = plan_win(d, ch, s);
    s64dsp_ventry_t *e = &p->entry[ch][d->pw.nentry[ch]++];
#ifdef N64
    ENTRY_PUT(e, 1, 0, 0);
#else
    /* every byte by a store (memset stays a call here, out of the walk's section) */
    e->kon = 1;
    e->header = 0;
    e->pad[0] = e->pad[1] = e->pad[2] = e->pad[3] = e->pad[4] = e->pad[5] = 0;
    e->data[0] = e->data[1] = e->data[2] = e->data[3] = e->data[4] = e->data[5] = e->data[6] = e->data[7] = 0;
#endif
    d->pw.hdr[w][ch][0]++;
    d->pw.k[ch] = (uint8_t)(d->pw.k[ch] + 2);
}

/* Pass 2: a write's effect on voice ch, at the job's position at (the job has nsamples): one write_stops gave it.
 * dir and reset are DIR and FLG's reset bit as the voice sees them there. With pass 1's, every effect of s64dsp_write. */
static WALK_TEXT void plan_write_voice(s64dsp_t *d, s64dsp_plan_t *p, int ch, unsigned reg, unsigned val, int at,
                                       int nsamples, unsigned *dir, bool *reset) {
    s64dsp_voice_t *v = &d->v[ch];
    const unsigned bit = 1u << ch;
    if (reg >> 4 == (unsigned)ch) {
        const unsigned r = reg & 0xf;
        if (r <= 7) {
            voice_reg(v, r, val);
            return;
        }
        if (r == R_ENVX || r == R_OUTX) {
            d->regs[reg] = (uint8_t)val;        /* in order with the voice's runs, which write ENVX (voice_plan) */
            if (r == R_OUTX)
                p->outx[ch] = false;            /* the written value stays, unless a run follows */
            return;
        }
    }
    switch (reg) {
    case R_KON:
        if (val & bit) {
            voice_kon(d, ch, *dir);
            plan_kon(d, p, ch, (unsigned)(at < nsamples ? at : nsamples - 1));
        }
        break;
    case R_KOF:
        if (val & bit)
            v->state = 4;
        break;
    case R_FLG: *reset = (val & 0x80) != 0; break;
    case R_EON: v->echo = (val & bit) != 0; break;
    case R_DIR: *dir = val << 8; break;
    }
}

/* decode_brr without the decoding: the block that starts at sample s, its end and loop as there (dir: DIR), its
 * bytes into the plan. ENDX takes the voice's bit unless a later write cleared it (pass 1 applied them all).
 *
 * The plan's walk keeps its every-sample and every-block code in one function (always_inline): out of line, the
 * helpers and the walk landed on the same lines of the 16 KB instruction cache and evicted each other at every
 * call, about 1,000 cycles an event on the console. Only rare paths stay out of line. */
static inline __attribute__((always_inline)) bool plan_block(s64dsp_t *d, s64dsp_voice_t *v, int ch, s64dsp_plan_t *p,
                                                             unsigned s, unsigned dir) {
    const int w = plan_win(d, ch, s);
    const uint8_t *ram = d->aram;
    bool released = false;
    if (v->flags == 1 || v->flags == 3) {
        uint16_t sp = (uint16_t)(dir + 4 * v->srcn);
        if (in_echo(d, (uint16_t)(sp + 2), 2))
            d->echo_overlaps++;
        v->addr = (uint16_t)(ram[(uint16_t)(sp + 2)] | ram[(uint16_t)(sp + 3)] << 8);
        released = v->flags == 1;
        if ((int)s >= d->pw.endx_at)
            d->regs[R_ENDX] |= (uint8_t)(1 << ch);
    }
    unsigned a = v->addr;
    if (in_echo(d, a, 9))
        d->echo_overlaps++;
    s64dsp_ventry_t *e = &p->entry[ch][d->pw.nentry[ch]++];
    const unsigned header = ram[a];
#ifdef N64
    uint64_t data;
    if (a <= 0xffff - 8) {
        memcpy(&data, ram + a + 1, 8);      /* the bytes in order: big-endian, as the record holds them */
    } else {
        data = 0;
        for (int k = 0; k < 8; k++)
            data = data << 8 | ram[(a + 1 + k) & 0xffff];
    }
    ENTRY_PUT(e, 0, header, data);
#else
    e->kon = 0;
    e->header = (uint8_t)header;
    e->pad[0] = e->pad[1] = e->pad[2] = e->pad[3] = e->pad[4] = e->pad[5] = 0;
    if (a <= 0xffff - 8) {
        memcpy(e->data, ram + a + 1, 8);
    } else {
        for (int k = 0; k < 8; k++)
            e->data[k] = ram[(a + 1 + k) & 0xffff];
    }
#endif
    d->pw.hdr[w][ch][0]++;
    d->pw.k[ch]++;
    v->addr = (uint16_t)(a + 9);
    v->flags = header & 3;
    return released;
}

/* c << (16 - k) as hi << 16 + lo (hi signed, lo unsigned): (x * c) >> k is the middle of x times that. */
static void split_coef(int c, int k, int16_t *hi, uint16_t *lo) {
    *hi = (int16_t)(c >> k);
    *lo = (uint16_t)((c & ((1 << k) - 1)) << (16 - k));
}

/* A new piece for voice ch from lane s % S64DSP_VWIN of its window: the voice's volumes and echo bit. Rare (a
 * window's first span, a change of volume), so out of line, in the walk's section. */
static WALK_TEXT __attribute__((noinline)) void plan_piece(s64dsp_t *d, s64dsp_plan_t *p, int ch, unsigned s) {
    const s64dsp_voice_t *v = &d->v[ch];
    const int w = (int)(s / S64DSP_VWIN);
    s64dsp_vpiece_t *q = &p->piece[ch][d->pw.npiece[ch]++];
    int16_t vl_hi, vr_hi;
    uint16_t vl_lo, vr_lo;
    split_coef(v->vol_l, 6, &vl_hi, &vl_lo);
    split_coef(v->vol_r, 6, &vr_hi, &vr_lo);
#ifdef N64
    volatile uint64_t *u = (volatile uint64_t *)UncachedAddr(q);  /* start, echo, six zero bytes; the volumes */
    u[0] = (uint64_t)(s % S64DSP_VWIN) << 56 | (uint64_t)v->echo << 48;
    u[1] = (uint64_t)(uint16_t)vl_hi << 48 | (uint64_t)vl_lo << 32 | (uint64_t)(uint16_t)vr_hi << 16 | vr_lo;
#else
    q->pad[0] = q->pad[1] = q->pad[2] = q->pad[3] = q->pad[4] = q->pad[5] = 0;   /* not memset: see plan_kon */
    q->start = (uint8_t)(s % S64DSP_VWIN);
    q->echo = v->echo;
    q->vl_hi = vl_hi;
    q->vl_lo = vl_lo;
    q->vr_hi = vr_hi;
    q->vr_lo = vr_lo;
#endif
    d->pw.hdr[w][ch][2]++;
    d->pw.piece_w[ch] = (int8_t)w;
    d->pw.pvl[ch] = v->vol_l;
    d->pw.pvr[ch] = v->vol_r;
    d->pw.pecho[ch] = v->echo;
}

/* Voice ch's m sounding samples from the job's sample s (inside one window): at the first the state is k0 and the
 * counter c, then the counter steps by pitch, wrapping past 0xffff to the next state; the envelope at the first is
 * e, then stays (rel false) or takes release steps. Continues the voice's last span where that one simply goes on,
 * else starts a new one; the window's groups that hold the lanes have sound. */
static inline __attribute__((always_inline)) void plan_span(s64dsp_t *d, s64dsp_plan_t *p, int ch, unsigned s,
                                                            unsigned m, unsigned c, unsigned pitch, unsigned e,
                                                            bool rel, unsigned k0) {
    const s64dsp_voice_t *v = &d->v[ch];
    const int w = (int)(s / S64DSP_VWIN);
    const unsigned lane = s % S64DSP_VWIN;
    if (d->pw.piece_w[ch] != w || d->pw.pvl[ch] != v->vol_l || d->pw.pvr[ch] != v->vol_r || d->pw.pecho[ch] != v->echo)
        plan_piece(d, p, ch, s);
    uint8_t *h = d->pw.hdr[w][ch];
    if (d->pw.span_w[ch] == w) {
        typeof(d->pw.last[0]) *q = &d->pw.last[ch];     /* the voice's last span, not yet in the plan */
        const unsigned qn = ((q->lanes >> 5) & 31) + 1;
        const unsigned qe = (q->lanes & 0x8000) ? (q->env >= 8 * qn ? q->env - 8 * qn : 0) : q->env;
        const unsigned qc = q->counter + qn * pitch;    /* the counter after its last lane, and its wraps */
        if ((q->lanes & 31) + qn == lane && ((q->lanes >> 10) & 31) + (qc >> 16) == k0 && q->pitch == pitch &&
            (bool)(q->lanes & 0x8000) == rel && (qc & 0xffff) == c && qe == e) {
            q->lanes = (uint16_t)(q->lanes + (m << 5));     /* the same span, m lanes longer */
            d->ptick.spans_merged++;
            goto mask;
        }
    }
    if (d->pw.nspan[ch])
        span_put(d, p, ch, d->pw.nspan[ch] - 1u);       /* the last span is final now */
    d->pw.nspan[ch]++;
    typeof(d->pw.last[0]) *q = &d->pw.last[ch];
    q->lanes = (uint16_t)(lane | (m - 1) << 5 | k0 << 10 | (unsigned)rel << 15);
    q->counter = (uint16_t)c;
    q->pitch = (uint16_t)pitch;
    q->env = (uint16_t)e;
    h[3]++;
    d->ptick.spans_new++;
    d->pw.span_w[ch] = (int8_t)w;
mask:;
    const unsigned g0 = lane >> 3, g1 = (lane + m - 1) >> 3;
    h[1] |= (uint8_t)(((2u << g1) - 1) & ~((1u << g0) - 1));
}

/* The next block starts at the t-th sample from here: the first t with counter + t * pitch past 0xffff (pitch not
 * 0). Once a block has started, counter < pitch, and t is q0 or q0 + 1 (q0 = 0x10000 / pitch): no division. */
static inline __attribute__((always_inline)) unsigned next_block(unsigned counter, unsigned pitch, unsigned q0) {
    if (counter < pitch)
        return counter + q0 * pitch > 0xffff ? q0 : q0 + 1;
    return (0xffff - counter) / pitch + 1;
}

/* voice_run's decisions for voice ch's n samples from the job's sample pos, without its arithmetic (no noise, no
 * pitch modulation: plan_check), into the plan's records; dir and reset: DIR and FLG's reset bit for these samples.
 * Every decision is voice_run's, but a stretch here goes on through the blocks that start inside it (a span's
 * counter passing 0xffff takes it to the next state), and stops at the window's edge (no span crosses one). A
 * silent voice's blocks come a block at a time. */
static WALK_TEXT void voice_plan(s64dsp_t *d, int ch, int pos, int n, s64dsp_plan_t *p, unsigned dir, bool reset) {
    s64dsp_voice_t *v = &d->v[ch];
    unsigned counter = v->counter;
    const unsigned pitch = v->pitch;
    unsigned state = v->state;
    uint16_t env = v->env;
    uint16_t rc = v->rate_counter;
    const bool direct_ok = v->use_gain && v->direct_gain;
    const unsigned q0 = pitch != 0 ? 0x10000u / pitch : 0;
    int i = 0;
    while (i < n) {
        if (state == 4 && env == 0)
            break;
        if (!reset) {
            /* A stretch: samples with no event but the samples themselves and the blocks that start inside, at
             * most to the window's edge (no span crosses one). A block at its first sample, and one that ends a
             * sample without a loop (the voice released there), go to the exact path below. */
            int m = n - i;
            const int to_edge = S64DSP_VWIN - (pos + i) % S64DSP_VWIN;
            if (m > to_edge)
                m = to_edge;
            if (pitch != 0 && 0xffff - counter < pitch)
                m = 0;
            bool rel = state == 4;
            if (!rel) {
                unsigned rate = v->rates[state];
                if (!direct_ok && rate != 0) {
                    unsigned q = (unsigned)rc + 1 >= rate ? 0 : rate - rc - 1;
                    if (q < (unsigned)m)
                        m = (int)q;
                }
            }
            if (m > 0) {
                d->ptick.stretches++;
                const unsigned s0 = (unsigned)(pos + i);
                plan_win(d, ch, s0);
                const unsigned k0 = d->pw.k[ch], c0 = counter + pitch;     /* the first sample's state, counter */
                /* The blocks inside, each into the plan at its sample (the span goes on into its state). */
                int mm = 0;                     /* samples up to the last block's */
                if (pitch != 0) {
                    for (;;) {
                        const unsigned t = next_block(counter, pitch, q0);
                        if (t > (unsigned)(m - mm))
                            break;
                        if (v->flags == 1) {    /* that block releases the voice: the stretch ends before it */
                            m = mm + (int)t - 1;
                            break;
                        }
                        mm += (int)t;
                        counter = counter + t * pitch - 0x10000;
                        uint32_t tb = CLOCK();
                        plan_block(d, v, ch, p, s0 + (unsigned)mm - 1, dir);   /* not released: flags != 1 */
                        d->ptick.blocks += (uint32_t)(CLOCK() - tb);
                        d->stats.decodes_sounding++;
                    }
                }
                counter += (unsigned)(m - mm) * pitch;
                if (!rel && direct_ok)
                    env = v->gain_value;
                else if (!rel && v->rates[state] != 0)
                    rc = (uint16_t)(rc + m);
                if (rel || env != 0) {          /* else every sample 0: no span */
                    /* stretch(): the counter steps before each sample, a release step comes before it */
                    unsigned e1 = rel ? (env >= 8 ? env - 8u : 0u) : env;
                    plan_span(d, p, ch, s0, (unsigned)m, c0, pitch, e1, rel, k0);
                    if (rel)
                        env = env >= 8u * (unsigned)m ? (uint16_t)(env - 8u * (unsigned)m) : 0;
                }
                i += m;
                d->ptick.edges += m == to_edge && i < n;
                continue;
            }
        }
        /* One sample exactly as voice_run's. */
        d->ptick.steps++;
        counter += pitch;
        if (counter > 0xffff) {
            counter &= 0xffff;
            uint32_t tb = CLOCK();
            bool released = plan_block(d, v, ch, p, (unsigned)(pos + i), dir);
            d->ptick.blocks += (uint32_t)(CLOCK() - tb);
            d->stats.decodes_sounding++;
            if (released) {
                state = 4;
                env = 0;
            }
        }
        if (reset) {
            state = 4;
            env = 0;
        }
        bool direct = state != 4 && direct_ok;
        unsigned rate = state == 4 ? 0 : v->rates[state];
        if (state != 4 && !direct && rate != 0)
            rc++;
        if (state == 4 || (!direct && rc >= rate && rate != 0)) {
            if (state != 4)
                rc = 0;
            switch (state) {
            case 0:
                env += v->rates[0] == 1 ? 1024 : 32;
                if (env >= 0x7e0)
                    state = 1;
                if (env > 0x7ff)
                    env = 0x7ff;
                break;
            case 1:
                env = exp_decrease(env);
                if (env < v->sustain)
                    state = 2;
                break;
            case 2:
                env = exp_decrease(env);
                break;
            case 3:
                switch (v->gain_mode) {
                case 0: env -= 32; if (env > 0x7ff) env = 0; break;
                case 1: env = exp_decrease(env); break;
                case 2: env += 32; if (env > 0x7ff) env = 0; break;
                case 3: env += env < 0x600 ? 32 : 8; if (env > 0x7ff) env = 0; break;
                }
                break;
            case 4:
                env -= 8;
                if (env > 0x7ff)
                    env = 0;
                break;
            }
        }
        if (direct)
            env = v->gain_value;
        if (env != 0) {
            plan_win(d, ch, (unsigned)(pos + i));
            plan_span(d, p, ch, (unsigned)(pos + i), 1, counter, pitch, env, false, d->pw.k[ch]);
        }
        i++;
    }
    d->stats.voice_samples_sounding += (uint64_t)i;
    d->stats.voice_samples_silent += (uint64_t)(n - i);
    if (i < n && pitch != 0) {
        /* Released and silent: the counter and the blocks only (voice_run), a block at a time. */
        uint32_t ts = CLOCK();
        for (;;) {
            const unsigned t = next_block(counter, pitch, q0);
            if (t > (unsigned)(n - i)) {
                counter += (unsigned)(n - i) * pitch;
                break;
            }
            i += (int)t;
            counter = counter + t * pitch - 0x10000;
            plan_block(d, v, ch, p, (unsigned)(pos + i - 1), dir);
            d->stats.decodes_silent++;
        }
        d->ptick.silent += (uint32_t)(CLOCK() - ts);
    }
    v->counter = (uint16_t)counter;
    v->state = (uint8_t)state;
    v->env = env;
    v->rate_counter = rc;
    d->regs[(ch << 4) | R_ENVX] = (uint8_t)(env >> 4);
    p->outx[ch] = true;
}

/* Whether two segments' registers are the same (split_run's memcmp without the call: it left the walk's section). */
static inline __attribute__((always_inline)) bool post_same(const s64dsp_post_t *a, const s64dsp_post_t *b) {
    _Static_assert(sizeof(s64dsp_post_t) == 22, "post_same compares every field");
    bool same = a->mvol_l == b->mvol_l && a->mvol_r == b->mvol_r && a->evol_l == b->evol_l &&
                a->evol_r == b->evol_r && a->efb == b->efb && a->flags == b->flags && a->esa == b->esa &&
                a->edl == b->edl;
    for (int k = 0; k < 8; k++)
        same &= a->fir[k] == b->fir[k];
    return same;
}

/* Pass 1's run of n samples from pos (no write between): split_run's segments, and the noise generator, which
 * steps with its rate as in voices() though no voice reads it in a plan. */
static WALK_TEXT void plan_segment(s64dsp_t *d, int pos, int n, s64dsp_frame_t *f) {
    s64dsp_post_t q;
    post_params(d, &q);
    s64dsp_post_t *last = f->nseg ? &f->seg[f->nseg - 1] : NULL;
    if (!last || !post_same(&q, last) || last->start + last->n != pos) {
        if (f->nseg == S64DSP_SEGS)
            __builtin_trap();
        q.start = (uint16_t)pos;
        q.n = 0;
        f->seg[f->nseg++] = q;
        last = &f->seg[f->nseg - 1];
        if (q.flags & S64DSP_POST_ECHO_WRITES) {
            bool known = false;
            for (int i = 0; i < d->split.n; i++)
                known |= d->split.esa[i] == q.esa;
            if (!known) {
                if (d->split.n < 8)
                    d->split.esa[d->split.n++] = q.esa;
                else
                    d->split.size = 0x10000;
            }
        }
        if ((uint32_t)q.edl * 4 > d->split.size)
            d->split.size = (uint32_t)q.edl * 4;
    }
    if (d->noise_rate != 0) {
        int16_t ns = d->noise;
        uint16_t nc = d->noise_counter;
        const uint16_t nr = d->noise_rate;
        for (int i = 0; i < n; i++) {
            nc++;
            if (nc >= nr) {
                int bit = (ns & 1) ^ ((ns >> 1) & 1);
                ns = (int16_t)(((ns >> 1) & 0x3fff) | (bit << 14));
                ns = (int16_t)(((int16_t)((ns & 0x7fff) << 1)) >> 1);
                nc = 0;
            }
        }
        d->noise = ns;
        d->noise_counter = nc;
    }
    d->stats.runs++;
    d->stats.samples += (uint64_t)n;
    last->n = (uint16_t)(last->n + n);
}

WALK_TEXT int s64dsp_plan_voices(s64dsp_t *d, const s64dsp_write_t *w, int nw, int nsamples, s64dsp_frame_t *f,
                                 s64dsp_plan_t *p, unsigned flags) {
    if (nsamples > S64DSP_FRAME_GROUPS * 8)
        __builtin_trap();
    const uint32_t t_all = CLOCK();
    int why = plan_check(d, w, nw, nsamples, flags);
    d->ptick.check += (uint32_t)(CLOCK() - t_all);
    if (why)
        return why;
    p->nsamples = (uint16_t)nsamples;
    memset(d->pw.hdr, 0, sizeof(d->pw.hdr));
    for (int ch = 0; ch < 8; ch++) {
        const s64dsp_voice_t *v = &d->v[ch];
        s64dsp_vstate_t *st = &p->state[ch];
        for (int i = 0; i < 19; i++)
            st->buf[i] = (int16_t)(v->buf[i] * 2);
        st->old = v->old;
        st->older = v->older;
        st->pad[0] = st->pad[1] = st->pad[2] = 0;
        d->pw.nentry[ch] = d->pw.npiece[ch] = d->pw.nspan[ch] = 0;
        d->pw.span_w[ch] = -1;
        d->pw.k[ch] = 0;
        d->pw.vw[ch] = -1;
        d->pw.piece_w[ch] = -1;
        p->outx[ch] = false;
    }
    f->nseg = 0;
    f->nsamples = (uint16_t)nsamples;
    d->split.on = true;
    d->split.n = 0;
    d->split.size = ((uint32_t)d->echo_index + d->echo_remain) * 4;
    if (d->echo_writes)
        d->split.esa[d->split.n++] = d->esa;
    d->pw.endx_at = -1;
    const unsigned dir0 = d->dir;
    const bool reset0 = d->reset;
    unsigned eon = 0;                       /* the echo bits as pass 1 goes (pass 2 sets the voices') */
    for (int ch = 0; ch < 8; ch++)
        eon |= (unsigned)d->v[ch].echo << ch;
    uint8_t stops[nw > 0 ? nw : 1];         /* per write, the voices whose walk applies it (write_stops) */
    uint16_t first[9];                      /* voice ch's writes: wlist[first[ch] .. first[ch + 1]) */
    unsigned nstops[8] = { 0 };

    /* Pass 1: the writes' global effects in order, with the segments of the runs between them. The echo buffers
     * pass 1 collects are all the job's, for every voice's overlap counts in pass 2 (the job's echo writes come
     * after all its voices: s64dsp_render_voices adds each as its segment comes, which can count fewer). */
    uint32_t tw = CLOCK();
    int pos = 0, k = 0;
    for (;;) {
        while (k < nw && (w[k].at <= pos || pos >= nsamples)) {     /* at the end, every write left */
            const unsigned reg = w[k].reg, val = w[k].val, m = write_stops(d, eon, reg, val);
            stops[k] = (uint8_t)m;
            if (reg < 0x80 && (reg & 0xf) <= 9)
                nstops[reg >> 4]++;             /* a voice's own register: its voice alone */
            else if (m != 0)
                for (int ch = 0; ch < 8; ch++)
                    nstops[ch] += (m >> ch) & 1;
            if (reg == R_EON)
                eon = val;
            plan_write_global(d, reg, val, w[k].at);
            k++;
        }
        const int next = k < nw && w[k].at < nsamples ? w[k].at : nsamples;
        if (next <= pos)
            break;                          /* pos is nsamples, and every write is applied */
        plan_segment(d, pos, next - pos, f);
        pos = next;
    }
    /* Each voice's writes, in order. */
    first[0] = 0;
    for (int ch = 0; ch < 8; ch++)
        first[ch + 1] = (uint16_t)(first[ch] + nstops[ch]);
    uint16_t wlist[first[8] > 0 ? first[8] : 1];
    uint16_t fill[8];
    for (int ch = 0; ch < 8; ch++)
        fill[ch] = first[ch];
    for (k = 0; k < nw; k++) {
        const unsigned m = stops[k], reg = w[k].reg;
        if (reg < 0x80 && (reg & 0xf) <= 9) {
            wlist[fill[reg >> 4]++] = (uint16_t)k;
        } else if (m != 0) {
            for (int ch = 0; ch < 8; ch++)
                if ((m >> ch) & 1)
                    wlist[fill[ch]++] = (uint16_t)k;
        }
    }
    d->ptick.pass1 += (uint32_t)(CLOCK() - tw);
    d->ptick.writes += (uint64_t)nw;

    /* Pass 2: each voice through the whole job, stopping at its writes. */
    uint32_t t_voices = CLOCK();
    for (int ch = 0; ch < 8; ch++) {
        unsigned dir = dir0;
        bool reset = reset0;
        pos = 0;
        for (int q = first[ch];; q++) {
            const int at = q < first[ch + 1] ? w[wlist[q]].at : nsamples;
            const int next = at < nsamples ? at : nsamples;
            if (next > pos) {
                voice_plan(d, ch, pos, next - pos, p, dir, reset);
                pos = next;
            }
            if (q == first[ch + 1])
                break;
            const s64dsp_write_t *x = &w[wlist[q]];
            plan_write_voice(d, p, ch, x->reg, x->val, x->at, nsamples, &dir, &reset);
            d->ptick.stops++;
        }
    }
    d->stats.ticks_voices += (uint32_t)(CLOCK() - t_voices);

    /* The walk's headers and counts into the plan, each voice's last span with them. */
    const uint32_t t_end = CLOCK();
    for (int ch = 0; ch < 8; ch++)
        if (d->pw.nspan[ch])
            span_put(d, p, ch, d->pw.nspan[ch] - 1u);
    _Static_assert(sizeof(d->pw.hdr) == sizeof(p->hdr), "the headers' layout");
    memcpy(p->hdr, d->pw.hdr, sizeof(p->hdr[0]) * (size_t)((nsamples + S64DSP_VWIN - 1) / S64DSP_VWIN));
    memcpy(p->nentry, d->pw.nentry, sizeof(p->nentry));
    memcpy(p->npiece, d->pw.npiece, sizeof(p->npiece));
    memcpy(p->nspan, d->pw.nspan, sizeof(p->nspan));
    d->split.on = false;
    d->ptick.end += (uint32_t)(CLOCK() - t_end);
    d->ptick.all += (uint32_t)(CLOCK() - t_all);
    return S64DSP_PLAN_OK;
}

/* ---- The C model of the RSP's half (rsp_dspvoices.S): the same steps on the same numbers ---- */

/* The interpolation weights in pairs, times 32: kPair[i] = { kGauss[i], kGauss[256 + i] }. For point o the four
 * weights, oldest sample first, are kPair[255 - o][0], kPair[255 - o][1], kPair[o][1], kPair[o][0]. */
static uint16_t gPair[256][2];
static bool gPairReady;

static void pair_init(void) {
    for (int i = 0; i < 256; i++) {
        gPair[i][0] = (uint16_t)(kGauss[i] * 32);
        gPair[i][1] = (uint16_t)(kGauss[256 + i] * 32);
    }
    gPairReady = true;
}

/* One block into o[0..15], doubled; the history in *old, *older. */
static void exec_decode(const s64dsp_ventry_t *e, int16_t *o, int *old_io, int *older_io) {
    const int shift = e->header >> 4, filter = (e->header >> 2) & 3;
    const int rs = shift <= 12 ? 0 : 3, ls = shift <= 12 ? shift : 13;
    int old = *old_io, older = *older_io;
    for (int i = 0; i < 16; i++) {
        int b = e->data[i >> 1];
        int n = (i & 1) ? (int)((unsigned)b << 28) >> 28 : (int)((unsigned)b << 24) >> 28;
        int s = (int)((unsigned)(n >> rs) << ls) >> 1;
        switch (filter) {
        case 1: s += old + (-old >> 4); break;
        case 2: s += 2 * old + ((3 * -old) >> 5) - older + (older >> 4); break;
        case 3: s += 2 * old + ((13 * -old) >> 6) - older + ((3 * older) >> 4); break;
        }
        s = clamp16(s);
        s = (int)((unsigned)s << 17) >> 17;
        older = old;
        old = s;
        o[i] = (int16_t)(s * 2);
    }
    *old_io = old;
    *older_io = older;
}

/* The middle of x * y (16 x 16 bits), as the RSP's accumulator gives it. */
static inline int mid(int x, int y) {
    return (int)(((int64_t)x * y) >> 16);
}

void s64dsp_exec_voices(s64dsp_plan_t *p, s64dsp_frame_t *f) {
    if (!gPairReady)
        pair_init();
    const int n = p->nsamples;
    const int nwin = (n + S64DSP_VWIN - 1) / S64DSP_VWIN;
    const int lastg = (n - 1) >> 3;
    int16_t dec[16 * S64DSP_VSTATES + 24];
    unsigned ecur[8] = { 0 }, pcur[8] = { 0 }, scur[8] = { 0 };
    for (int ch = 0; ch < 8; ch++) {
        p->lastg[ch] = 0xffff;
        memset(p->lastout[ch], 0, sizeof(p->lastout[ch]));
    }
    for (int w = 0; w < nwin; w++) {
        int16_t sums[4][S64DSP_VWIN];
        memset(sums, 0, sizeof(sums));
        for (int ch = 0; ch < 8; ch++) {
            const s64dsp_vhdr_t *h = &p->hdr[w][ch];
            if (h->nentries == 0 && h->mask == 0)
                continue;
            s64dsp_vstate_t *st = &p->state[ch];
            memcpy(dec, st->buf, sizeof(st->buf));
            int old = st->old, older = st->older;
            unsigned k = 0;
            for (unsigned i = 0; i < h->nentries; i++) {
                const s64dsp_ventry_t *e = &p->entry[ch][ecur[ch] + i];
                if (e->kon) {
                    k += 2;
                    memset(dec + 16 * k, 0, 24 * sizeof(int16_t));
                } else {
                    k += 1;
                    exec_decode(e, dec + 16 * k + 3, &old, &older);
                }
            }
            ecur[ch] += h->nentries;
            memcpy(st->buf, dec + 16 * k, sizeof(st->buf));
            st->old = (int16_t)old;
            st->older = (int16_t)older;
            if (h->mask == 0)
                continue;
            const s64dsp_vpiece_t *pc = &p->piece[ch][pcur[ch]];
            const int np = h->npieces;
            pcur[ch] += (unsigned)np;
            /* The spans into the window's records (rsp_dspvoices.S's Expand): every lane no span covers, 0. */
            uint16_t ob[S64DSP_VWIN], ow[S64DSP_VWIN], e32[S64DSP_VWIN];
            memset(ob, 0, sizeof(ob));
            memset(ow, 0, sizeof(ow));
            memset(e32, 0, sizeof(e32));
            for (unsigned i = 0; i < h->nspans; i++) {
                const s64dsp_vspan_t *q = &p->span[ch][scur[ch] + i];
                const unsigned lane = q->lanes & 31, m = ((q->lanes >> 5) & 31) + 1;
                unsigned kb = 32u * ((q->lanes >> 10) & 31);
                unsigned c = q->counter, e = q->env;
                for (unsigned j = lane; j < lane + m; j++) {
                    ob[j] = (uint16_t)(kb + ((c >> 11) & 0x1e));
                    ow[j] = (uint16_t)((c >> 2) & 0x3fc);
                    e32[j] = (uint16_t)(e << 5);
                    c += q->pitch;
                    kb += 32u * (c >> 16);          /* past 0xffff: the next block, the next state */
                    c &= 0xffff;
                    if (q->lanes & 0x8000)
                        e = e >= 8 ? e - 8 : 0;
                }
            }
            scur[ch] += h->nspans;
            for (int g = 0; g < S64DSP_VWIN / 8; g++) {
                if (!(h->mask >> g & 1))
                    continue;
                int out[8];
                for (int j = 0; j < 8; j++) {
                    const int s = g * 8 + j;
                    const int16_t *b = dec + ob[s] / 2;
                    const unsigned o = ow[s] / 4;
                    const int w0 = gPair[255 - o][0], w1 = gPair[255 - o][1], w2 = gPair[o][1], w3 = gPair[o][0];
                    int sum = (int16_t)(mid(b[0], w0) + mid(b[1], w1) + mid(b[2], w2));
                    int x = clamp16(sum + mid(b[3], w3));
                    int half = mid(x, 0x8000);
                    out[j] = mid(half, e32[s]);
                }
                if (w * (S64DSP_VWIN / 8) + g == lastg) {
                    p->lastg[ch] = (uint16_t)lastg;
                    for (int j = 0; j < 8; j++)
                        p->lastout[ch][j] = (int16_t)out[j];
                }
                for (int q = 0; q < np; q++) {
                    int a = pc[q].start, e = q + 1 < np ? pc[q + 1].start : S64DSP_VWIN;
                    if (a < g * 8)
                        a = g * 8;
                    if (e > g * 8 + 8)
                        e = g * 8 + 8;
                    const int vl = pc[q].vl_hi * 65536 + pc[q].vl_lo, vr = pc[q].vr_hi * 65536 + pc[q].vr_lo;
                    for (int lane = a; lane < e; lane++) {
                        const int cl = mid(out[lane - g * 8], vl), cr = mid(out[lane - g * 8], vr);
                        sums[0][lane] = (int16_t)clamp16(sums[0][lane] + cl);
                        sums[1][lane] = (int16_t)clamp16(sums[1][lane] + cr);
                        if (pc[q].echo) {
                            sums[2][lane] = (int16_t)clamp16(sums[2][lane] + cl);
                            sums[3][lane] = (int16_t)clamp16(sums[3][lane] + cr);
                        }
                    }
                }
            }
        }
        for (int c = 0; c < 4; c++)
            memcpy(f->sums[c] + w * S64DSP_VWIN, sums[c], sizeof(sums[c]));
    }
}

void s64dsp_voices_end(s64dsp_t *d, const s64dsp_plan_t *p) {
    const int n = p->nsamples;
    for (int ch = 0; ch < 8; ch++) {
        s64dsp_voice_t *v = &d->v[ch];
        const s64dsp_vstate_t *st = &p->state[ch];
        for (int i = 0; i < 19; i++)
            v->buf[i] = (int16_t)(st->buf[i] >> 1);
        v->old = st->old;
        v->older = st->older;
        v->out = p->lastg[ch] == (n - 1) >> 3 ? p->lastout[ch][(n - 1) & 7] : 0;
        if (p->outx[ch])
            d->regs[(ch << 4) | R_OUTX] = (uint8_t)(v->out >> 7);
    }
}

void s64dsp_reset(s64dsp_t *d, uint8_t *aram) {
    uint32_t overlaps = d->echo_overlaps, bad = d->bad_writes;
    s64dsp_stats_t stats = d->stats;
    __typeof__(d->ptick) ptick = d->ptick;
    memset(d, 0, sizeof(*d));
    d->aram = aram;
    d->echo_overlaps = overlaps;
    d->bad_writes = bad;
    d->stats = stats;
    d->ptick = ptick;
    d->regs[R_ENDX] = 0xff;
    d->mute = true;
    d->reset = true;
    d->noise = -0x4000;
    d->edl = 1;
    d->echo_remain = 1;
    if (!d->gauss4_ready)
        gauss4_init(d);
}

uint8_t s64dsp_read(const s64dsp_t *d, uint8_t reg) {
    return d->regs[reg & 0x7f];
}

void s64dsp_write(s64dsp_t *d, uint8_t reg, uint8_t val) {
    if (reg >= 0x80) {
        d->bad_writes++;
        return;
    }
    s64dsp_voice_t *v = &d->v[reg >> 4];
    switch (reg & 0xf) {
    case 0x0: case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6: case 0x7:
        voice_reg(v, reg & 0xf, val);
        break;
    case 0xf: d->fir[reg >> 4] = (int8_t)val; break;
    default:
        switch (reg) {
        case R_MVOLL: d->mvol_l = (int8_t)val; break;
        case R_MVOLR: d->mvol_r = (int8_t)val; break;
        case R_EVOLL: d->evol_l = (int8_t)val; break;
        case R_EVOLR: d->evol_r = (int8_t)val; break;
        case R_KON:
            for (int ch = 0; ch < 8; ch++) {
                s64dsp_voice_t *k = &d->v[ch];
                k->key_on = false;      /* zelda3 sets the bit and clears it at once */
                if (val & (1 << ch))
                    voice_kon(d, ch, d->dir);
            }
            break;
        case R_KOF:
            for (int ch = 0; ch < 8; ch++) {
                d->v[ch].key_off = (val >> ch) & 1;
                if (d->v[ch].key_off)
                    d->v[ch].state = 4;
            }
            break;
        case R_FLG:
            d->reset = (val & 0x80) != 0;
            d->mute = (val & 0x40) != 0;
            d->echo_writes = (val & 0x20) == 0;
            d->noise_rate = kRates[val & 0x1f];
            break;
        case R_ENDX: val = 0; break;    /* any write clears it */
        case R_EFB: d->efb = (int8_t)val; break;
        case R_PMON: for (int ch = 0; ch < 8; ch++) d->v[ch].pmod = (val >> ch) & 1; break;
        case R_NON: for (int ch = 0; ch < 8; ch++) d->v[ch].noise = (val >> ch) & 1; break;
        case R_EON: for (int ch = 0; ch < 8; ch++) d->v[ch].echo = (val >> ch) & 1; break;
        case R_DIR: d->dir = (uint16_t)(val << 8); break;
        case R_ESA: d->esa = (uint16_t)(val << 8); break;
        case R_EDL:
            d->edl = (uint16_t)((val & 0xf) * 512);
            if (d->edl == 0)
                d->edl = 1;
            break;
        }
        break;
    }
    d->regs[reg] = val;
}
