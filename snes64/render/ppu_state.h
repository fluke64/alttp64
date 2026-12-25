/*
 * The SNES picture state the shared renderer draws from.
 *
 * For every visible line, the whole PPU register state in force while that line is drawn, plus the frame's video
 * RAM, palette and sprite table. Each game's glue (platform/) fills it from its own PPU model at the point where
 * that model would draw the line; nothing in snes64/ knows a game.
 *
 * Rules:
 *   - Any register can change on any line, so every line carries the whole state. Bands of identical lines are
 *     found by comparing lines (s64_line_same), never by knowing which registers a game touches.
 *   - Fields hold register values with their SNES meaning, mostly as the bytes the game wrote. A field a game's
 *     PPU model does not keep (zelda3 has no 16x16 background tiles, no OAM priority rotation) is filled with the
 *     value that model implies, so a renderer can follow the SNES rule for all of them.
 *   - The scroll and mode 7 registers are written twice per value on the SNES; their fields hold the values the
 *     PPU latched, not the bytes.
 *
 * Every field of an s64_line_t is set, padding included (s64_line_clear), so lines can be compared with memcmp.
 */
#ifndef SNES64_RENDER_PPU_STATE_H
#define SNES64_RENDER_PPU_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define S64_MAX_LINES 240

typedef struct {
    uint16_t hofs, vofs;        /* BGnHOFS, BGnVOFS: 10 bits (BG1 in mode 7 uses m7hofs, m7vofs) */
    uint16_t sc;                /* BGnSC: bits 7-2 tile map base in 1K-word units, bit 0 64 wide, bit 1 64 tall */
    uint16_t nba;               /* tile data base, a VRAM word address (BG12NBA / BG34NBA nibble << 12) */
} s64_bg_t;

typedef struct {
    s64_bg_t bg[4];
    int16_t m7[6];              /* M7A, M7B, M7C, M7D (16 bits); M7X, M7Y (13 bits as latched, sign in bit 12) */
    uint16_t m7hofs, m7vofs;    /* M7HOFS, M7VOFS: 13 bits as latched, sign in bit 12 */
    uint8_t inidisp;            /* bit 7 forced blank, bits 3-0 brightness */
    uint8_t bgmode;             /* bits 2-0 mode, bit 3 BG3 priority in mode 1, bits 7-4 16x16 tiles on BG1-4 */
    uint8_t mosaic;             /* bits 7-4 size - 1, bits 3-0 on for BG1-4 */
    uint8_t m7sel;              /* bit 7 large field, bit 6 fill outside with tile 0, bit 1 V flip, bit 0 H flip */
    uint8_t w12sel, w34sel, wobjsel;    /* window enable and invert bits per layer; WOBJSEL's high nibble: colour */
    uint8_t wh0, wh1, wh2, wh3;         /* window 1 left, right; window 2 left, right */
    uint8_t wbglog, wobjlog;            /* window combine logic */
    uint8_t tm, ts, tmw, tsw;           /* main and sub screen layers; window masking on each */
    uint8_t cgwsel;             /* bits 7-6 clip to black, 5-4 prevent math, bit 1 add sub screen, bit 0 direct colour */
    uint8_t cgadsub;            /* bit 7 subtract, bit 6 half, bits 5-0 math on BG1-4, sprites, backdrop */
    uint8_t coldata[3];         /* the fixed colour: R, G, B, 5 bits each */
    uint8_t obsel;              /* bits 7-5 sprite sizes, 4-3 name select, 2-0 name base */
    uint8_t setini;             /* bit 6 EXTBG, bit 3 pseudo-hires, bit 2 overscan, bit 1 sprite interlace, bit 0 interlace */
    uint8_t oam_first;          /* the sprite evaluated first: OAM priority rotation (OAMADD bit 15); 0 without it */
    /* The wide view: where a window 1 that touches the SNES screen's left or right edge ends beyond it: 0, at the picture's own
     * edge; else after this less one columns. (A game that works its windows out in full, clipped for the SNES's registers.) */
    uint8_t w1_left, w1_right;
    uint8_t reserved[5];        /* zero */
} s64_line_t;

#define S64_MAX_W 320           /* the widest picture (the wide view) */

/*
 * The picture's size and what of it the layers may show (the wide view: more of the world around the SNES's 256 x 224).
 * All 0: the SNES's own, 256 columns by the frame's lines. Else picture column c and row r are counted from the
 * picture's own corner, and the frame's lines are its rows: the caller has moved each line's scrolls (BGnHOFS, BGnVOFS)
 * so that column 0 of row r reads the layer at (HOFS, VOFS + r + 1), as the SNES's does. What the SNES counts from its
 * own screen is moved here: sprites, the windows (one that touches the screen's edge, 0 or 255, goes on to the
 * picture's) and mode 7.
 */
typedef struct {
    int16_t width;              /* columns: 256 (or 0), up to S64_MAX_W; a multiple of 8 */
    int16_t x0, x1;             /* the layers' columns; the rest is black */
    int16_t bg3_x0, bg3_x1;     /* of them, BG3's columns and rows: a layer with nothing beside the SNES's screen */
    int16_t bg3_y0, bg3_y1;
    int16_t ox, oy;             /* the SNES screen's corner in the picture; ox a multiple of 8 in mode 7 */
} s64_view_t;

typedef struct {
    int lines;                  /* visible lines: 224, or 239 with overscan; the wide view's rows */
    /* The state when the frame's drawing began, before the first line's HDMA. The SNES has no such moment; it is
     * here because a reference renderer can read from it (zelda3 takes the brightness once a frame). */
    s64_line_t start;
    /* line[y]: the state while output row y is drawn. 16-byte aligned, each line five whole data cache lines on the
     * N64: the console's capture claims them without reading RAM (platform/n64/glue.c). */
    s64_line_t line[S64_MAX_LINES] __attribute__((aligned(16)));
    /* same[y] (y >= 1): what the capture knows of line y against line y - 1, S64_SAME_* bits. A line's 80 bytes cost
     * the builder cache misses (the frame's lines are 18 KB, the console's data cache 8 KB), and most lines are the
     * line above again. 0 says nothing, and is always correct: the builder then reads and compares the lines. */
    uint8_t same[S64_MAX_LINES];
    const uint16_t *vram;       /* 0x8000 words */
    const uint16_t *cgram;      /* 0x100 words, BGR555 */
    const uint16_t *oam;        /* 0x110 words: the 512-byte table as 256 byte pairs (low byte first), then the
                                 * 32-byte table as 16 */
    /* VRAM, CGRAM or OAM writes made while the frame's lines were drawn. The memory above is what it holds at the
     * end of the frame, so a frame with such writes cannot be drawn from this state alone. */
    uint32_t mid_frame_writes;
    /* The 4 KB pages of video RAM (bit i: words 2048 i to 2048 i + 2047) known to be unchanged since the builder last
     * read it, so it need not compare them with its copy. 0, the default, says nothing: every page is compared. The
     * console fills it from a write watch (snes64/n64/vramwatch.c). */
    uint32_t vram_same_pages;
    /* Of those pages, 64-word chunks (bit c of word c / 64: words 64 c .. 64 c + 63) written since the builder
     * last read video RAM: on the console the NMI's uploads go past the watch and are listed here
     * instead (platform/n64/glue.c), so a page written only by them has just these chunks compared. */
    uint64_t vram_nmi_chunks[8];
    s64_view_t view;            /* all 0: the SNES's screen */
    /* The wide view: OAM has no y for a sprite more than 15 rows above the SNES's screen (240 is hidden, less is its bottom). By
     * sprite, for one at OAM y 240: its y + 256, or 0 if it is hidden indeed. NULL: all are. */
    const uint8_t *oam_above;
} s64_frame_t;

/* The frame's view with its numbers filled in. */
static inline s64_view_t s64_frame_view(const s64_frame_t *f) {
    s64_view_t v = f->view;
    if (!v.width)
        v = (s64_view_t){ 256, 0, 256, 0, 256, 0, (int16_t)f->lines, 0, 0 };
    return v;
}

#define S64_SAME_ALL 1          /* the line above, byte for byte */
#define S64_SAME_BUT_M7 2       /* the line above but for m7[0..5] (M7A-M7D, M7X, M7Y) */
#define S64_SAME_BUT_HOFS 4     /* the line above but for the horizontal scrolls (s64_line_same_but_hofs) */

_Static_assert(sizeof(s64_line_t) == 80, "s64_line_t has no padding the compiler adds");
_Static_assert(offsetof(s64_frame_t, line) % 16 == 0 && sizeof(s64_line_t) % 16 == 0,
               "each captured line is whole 16-byte cache lines");

static inline void s64_line_clear(s64_line_t *l) { memset(l, 0, sizeof(*l)); }

static inline bool s64_line_same(const s64_line_t *a, const s64_line_t *b) {
    return memcmp(a, b, sizeof(*a)) == 0;
}

/* The same but for the window positions (WH0-WH3, and window 1's ends beyond the SNES's screen): the iris wipes move them line by
 * line (builder.c's window bands). */
static inline bool s64_line_same_but_win(const s64_line_t *a, const s64_line_t *b) {
    return memcmp(a, b, offsetof(s64_line_t, wh0)) == 0 &&
           memcmp(&a->wbglog, &b->wbglog, offsetof(s64_line_t, w1_left) - offsetof(s64_line_t, wbglog)) == 0;
}
_Static_assert(offsetof(s64_line_t, reserved) == offsetof(s64_line_t, w1_left) + 2 && sizeof(s64_line_t) == offsetof(s64_line_t, reserved) + 5,
               "window 1's ends beyond the screen come last, before the zeros");
_Static_assert(offsetof(s64_line_t, wbglog) == offsetof(s64_line_t, wh0) + 4, "the window positions are wh0-wh3");

/* The same but for the backgrounds' horizontal scrolls (BG1HOFS-BG4HOFS) and mode 7's scroll registers, for lines
 * not in mode 7: the warp's wave moves the scrolls line by line (builder.c's scroll bands), and a write to BG1HOFS or
 * BG1VOFS also writes M7HOFS or M7VOFS (the SNES shares them; zelda3's PPU too), which only mode 7 reads. */
static inline bool s64_line_same_but_hofs(const s64_line_t *a, const s64_line_t *b) {
    for (int i = 0; i < 4; i++)
        if (memcmp(&a->bg[i].vofs, &b->bg[i].vofs, sizeof(s64_bg_t) - offsetof(s64_bg_t, vofs)) != 0)
            return false;
    return memcmp(a->m7, b->m7, sizeof(a->m7)) == 0 &&
           memcmp(&a->inidisp, &b->inidisp, sizeof(*a) - offsetof(s64_line_t, inidisp)) == 0;
}
_Static_assert(offsetof(s64_bg_t, hofs) == 0 && offsetof(s64_line_t, m7) == 4 * sizeof(s64_bg_t),
               "the backgrounds come first, each starting with its horizontal scroll");

/* The same but for the mode 7 transform (M7A-M7D, M7X, M7Y, M7HOFS, M7VOFS), for a renderer that reads it line by
 * line. */
static inline bool s64_line_same_but_m7(const s64_line_t *a, const s64_line_t *b) {
    return memcmp(a, b, offsetof(s64_line_t, m7)) == 0 &&
           memcmp(&a->inidisp, &b->inidisp, sizeof(*a) - offsetof(s64_line_t, inidisp)) == 0;
}
_Static_assert(offsetof(s64_line_t, inidisp) == offsetof(s64_line_t, m7) + 16, "the transform is m7, m7hofs, m7vofs");

/* Field decoders, by the SNES rule. */
static inline int s64_brightness(const s64_line_t *l) { return l->inidisp & 15; }
static inline bool s64_forced_blank(const s64_line_t *l) { return (l->inidisp & 0x80) != 0; }
static inline int s64_mode(const s64_line_t *l) { return l->bgmode & 7; }
static inline int s64_mosaic_size(const s64_line_t *l) { return (l->mosaic >> 4) + 1; }
static inline uint16_t s64_map_base(const s64_bg_t *b) { return (uint16_t)((b->sc & 0xFC) << 8); }
static inline int16_t s64_m7_13bit(uint16_t v) { return (int16_t)(v << 3) >> 3; }

#endif
