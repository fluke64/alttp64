/*
 * The frame builder: an s64_frame_t (ppu_state.h) to a list of drawing
 * operations (drawlist.h), portable C for the PC model and the console.
 *
 * Per band of identical lines: the main screen (backdrop, then the layers back to front in the mode's priority
 * order, each split by its window), the sub screen when colour math reads it, the colour-math step, the
 * brightness. Modes 1 and 7 are built; other modes come out as FALLBACK rows. Mode 7 lines the RDP cannot scale are
 * made in software a line at a time and drawn as images; mosaic layers are drawn by it whole (mosaic_rdp), mode 7's own
 * in software.
 *
 * Mosaic: a block of size x size pixels shows the layer's pixel at the block's top line and left column (the SNES
 * rule). zelda3's two reference paths place the grid differently:
 *   whole-line path ("new", the default): the grid's rows start at line 0 (the line before the first visible row);
 *     the first block of a window region shows the pixel at the region's left edge
 *   per-pixel path ("old", mosaic_old_path = 1): the grid's rows start at line 1; blocks always start on the grid
 */
#ifndef SNES64_RENDER_BUILDER_H
#define SNES64_RENDER_BUILDER_H

#include "drawlist.h"
#include "plane.h"
#include "ppu_state.h"
#include "sprites.h"
#include "window.h"

#define S64_MOS_ROWS (7 * 224)     /* mosaic lines a frame, in rows of 256 bytes (392 KB) */
#define S64_MOS_HALF (S64_MOS_ROWS / 2)     /* (the 13 replays' samples take at most 342 rows a frame) */
#define S64_MOS_IMGS 32
#define S64_MOS_SOME 256
#define S64_MOS_JOBS 512

typedef struct {
    s64_plane_pool_t planes;
    s64_sprites_t sprites;
    s64_op_t *ops;
    int cap;
    s64_band_t band[S64_MAX_LINES + 1];         /* the list's bands */
    s64_view_t view;                    /* the frame's (ppu_state.h) */
    int row;                            /* bytes a row of m7 and of the mosaic lines made on the CPU: the view's width */
    uint8_t m7_bank[2][S64_MAX_LINES * S64_MAX_W] __attribute__((aligned(16)));  /* mode 7 lines, CGRAM indices: two sets */
    uint8_t *m7;                        /* the frame's set (the other may still be drawn from): rows of `row` bytes */
    /*
     * Mosaic samples (builder.c, mosaic_rdp), in two halves of S64_MOS_HALF rows of 256 bytes. The RDP makes them, at the
     * head of the frame's own list (s64_sample_t): the CPU reads no texel, writes none and waits for nothing (gathering
     * them would take it up to 11 ms, the first frame of a 2-pixel size). A size stays for two frames or more and the
     * picture under it mostly stands still: an image whose layer, scroll, rows and texels (s64_plane_t.writes) are the
     * same as one still there is drawn from again (mos_img), from one half while the other is written. Lines made on
     * the CPU instead (mos_take) wait for the last frame's drawing and take the whole of it, a frame's at most 1,344
     * rows; a band that finds it full gets fallback rows.
     */
    uint8_t mos[S64_MOS_ROWS][256] __attribute__((aligned(64)));    /* (the RDP draws into it) */
    int mos_half;                       /* the half this frame writes to; -1: none yet; 2: the whole, from row 0 */
    int mos_used;                       /* rows of it taken this frame */
    int mos_from;                       /* the half this frame draws the last frame's images again from, or -1 */
    uint8_t mos_reads, mos_reads_last;  /* bit h: half h is read by this frame's list, by the last frame's */
    struct s64_mos_img {
        const s64_plane_t *p;
        uint32_t writes;
        int16_t y0, y1, hofs, vofs, xa, xb;
        uint8_t size, old_path;
        const uint8_t *texels;
        const uint32_t *some;           /* per chunk (2 KB of rows), bits g0 to g1: its samples 8 g0 to 8 g1 + 7 were made, the
                                         * others are 0 */
    } mos_img[2][S64_MOS_IMGS];
    int mos_nimg[2];
    uint32_t mos_some[2][S64_MOS_SOME];
    int mos_nsome[2];
    s64_sample_t mos_job[S64_MOS_JOBS];     /* the frame's samples to make (the list's samples) */
    int mos_njob;
    /* Mode 7's half of video RAM (words 0-16383) apart: the tile map (low bytes) and the tiles' pixels (high bytes),
     * so a mode 7 line touches half the cache lines. Pages (2048 words, 0-7) the game wrote are copied again
     * before the next mode 7 line (m7_stale: bit per page; all, until the first copy). */
    uint8_t m7map[128 * 128] __attribute__((aligned(16)));
    uint8_t m7chr[256 * 64] __attribute__((aligned(16)));
    uint8_t m7row[1024] __attribute__((aligned(16)));  /* an unrotated line's map row: texel column -> CGRAM index */
    /* Scaled mode 7 lines' texels (S64_OP_SCALED: each line's tiles, padded): in the line's own row of m7 when they
     * fit (`row` bytes), else here, two sets as m7_bank; a line that does not fit is made on the CPU instead. */
    uint8_t m7span[2][96 * 1024] __attribute__((aligned(16)));
    uint8_t *m7span_cur;                /* the frame's set */
    int m7span_used;                    /* bytes of it taken */
    /* The last scaled line's texels this frame: its texel row (ypos >> 8), first texel and width (0: none). A line
     * of the same row whose texels lie inside reads them there (in the map in perspective, a third of the lines). */
    const uint8_t *m7last_span;
    uint32_t m7last_row;
    int m7last_first, m7last_w;
    uint8_t m7_stale;
    /*
     * Mode 7's plane (plane.h): the tile map decoded from m7map and m7chr, kept between frames, so that a scaled line
     * reads its texels there and gathers nothing. A frame whose lines are all mode 7 or blank takes it (m7_only);
     * others gather as before. A tile is decoded when a line first reads it (in pairs, a 16-byte cache line per
     * texel row), and again after m7_refresh finds its map entry or its pixels changed; the decoding waits, as the
     * planes' cells do, until the previous frame is drawn (m7p_pending, written by m7p_flush).
     */
    uint8_t *m7p;                       /* this frame's (NULL: none) */
    bool m7_only;                       /* this frame: every line is mode 7 or blank */
    uint32_t m7p_allocs;                /* the pool's m7_allocs when m7p_valid was last cleared */
    bool m7p_margins;                   /* the plane's transparent margins are still to be written (new units) */
    uint64_t m7p_valid[128][2];         /* per tile row, bit per tile: decoded, or listed in m7p_pending */
    bool m7p_some;                      /* some bit of m7p_valid may be set */
    uint64_t m7p_pending[128][2];       /* tiles to decode once the previous frame is drawn */
    uint64_t m7p_pending_rows[2];       /* tile rows with any */
#ifndef N64
    uint8_t m7_seen[S64_MAX_LINES][S64_MAX_W];  /* the PC model: every main-screen mode 7 line as the CPU makes it */
#endif
    /* The frame's shown sprites by priority class, in index order (emit_sprites runs once per band and class). */
    uint8_t cls_list[4][128];
    uint8_t cls_n[4];
    /* A window band's rows in runs of the same window, for one window setting (builder.c, window_runs): run i is rows
     * wrun[i].y to wrun[i + 1].y. */
    struct { int16_t y; s64_win_t w; } wrun[S64_MAX_LINES + 1];
    int wrun_n, wrun_config;            /* (wrun_config bit 8: over BG3's own columns only) */
    int mosaic_old_path;                /* option: the per-pixel reference path's mosaic grid (see above) */
    int incremental;                    /* option: keep planes between frames (s64_planes_sync); else decode afresh */
    /*
     * option: build while the previous frame is still being drawn (the console). The build then writes nothing
     * the previous frame's drawing reads: planes' cells are decoded only in s64_build_finish, sprite images and
     * mode 7 lines go to the set the previous frame did not use, and a plane that takes over another's texels
     * (plane.h) gets them written only by its decoding. Where it must (mosaic lines made on the CPU), it calls wait_drawn(wait_ctx)
     * first, which returns once the previous frame is drawn.
     */
    int overlap;
    void (*wait_drawn)(void *ctx);
    void *wait_ctx;
    /* option (NULL: none): called between the build's long steps, which on a load are tens of ms each: the console tops
     * up the sound there (platform/n64/game.c). It must not touch the builder, the frame or the drawing. */
    void (*pulse)(void);
    bool drawn;                         /* this frame: wait_drawn has been called (or there was no need) */
    uint32_t frames;
    /* statistics of the last frame */
    int bands;
    int window_bands;                           /* lines that differ only in the window positions as one band (builder.c) */
    int scroll_bands;                           /* lines that differ only in the horizontal scrolls as one band (builder.c) */
    /* A scroll band's per-row horizontal scrolls, by background and screen row (the ops' plane.lines point here);
     * read by whoever draws the frame's list before the next build. */
    uint16_t hofs[4][S64_MAX_LINES];
    struct { int w, dmin, dmax; } hspan[4];         /* of a scroll band's rows, their scrolls' range from the first's, in a
                                                     * plane w wide (w 0: not worked out yet) */
    bool scroll_now;                            /* the band being built is a scroll band */
    uint64_t scroll_bands_made, scroll_ops;     /* statistics: scroll bands, and their ops with a scroll a row */
    uint32_t us_sync, us_sprites, us_bands;     /* time in each step (console only; 0 on the PC) */
    uint32_t us_m7;                             /* of the bands: making mode 7 lines in software */
    uint32_t us_m7p;                            /* decoding mode 7's plane (s64_build_finish, or at once) */
    uint32_t cells;                             /* cells decoded */
    uint32_t plane_units;                       /* 64 KB units of the planes the frame uses (a 512 x 512 plane 4) */
    uint32_t mos_rows;                          /* rows of mosaic lines and samples made */
    int mosaic_rdp;                             /* option: mosaic by S64_OP_MOSAIC where it may (default 1) */
    uint64_t mos_ops, mos_samples, mos_cpu_rows;    /* statistics: mosaic ops, their samples, rows still made on the CPU */
    uint64_t mos_ops_across;                    /* of the mosaic ops, those stretched across too (1-cycle) */
    uint64_t mos_again;                         /* images drawn again from samples already there */
    uint64_t mos_cpu_why[3];                    /* those rows by reason: the option off, -, refused by mosaic_rdp
                                                 * (blocks or space) */
    uint32_t span_bytes;                        /* bytes of the mode 7 span set taken */
    /* mode 7 lines since the builder was made (for the design of their next step) */
    struct {
        uint64_t lines, rows;           /* lines made; of them unrotated (c = 0), from a gathered map row */
        uint64_t tiles;                 /* tiles gathered for those */
        uint64_t row_same;              /* unrotated lines reading the same texel row as the line made before */
        uint64_t clip;                  /* unrotated lines with the map's outside clipped (M7SEL bit 7) */
        uint64_t magnified;             /* unrotated lines with |a| < 256: neighbouring pixels share texels */
        uint64_t scaled;                /* lines drawn by the RDP from their tiles (S64_OP_SCALED) */
        uint64_t span_bytes;            /* their texels, padding included */
        uint64_t span_reused;           /* of those lines, the ones reading the line before's texels */
        uint64_t pad_hist[5];           /* scaled lines by the texels read outside 0-1023 (whole tiles): 0, 8, 16,
                                         * 17-32, more */
        uint64_t plane_lines;           /* of the scaled lines, those reading mode 7's plane (no gather) */
        uint64_t plane_tiles;           /* tiles of mode 7's plane decoded */
        uint64_t plane_frames, plane_none;  /* frames that took mode 7's plane; frames that found no units for it */
        uint64_t cpu_why[7];            /* lines made on the CPU in a band that could have scaled them, by reason:
                                         * rotated, outside not clipped, flipped, step too large, fill outside,
                                         * texels wider than 1024, the span set full */
        uint64_t ticks_gather, ticks_pixels;    /* console: the gather, and the pixel loop, of unrotated lines */
        uint32_t last_row;              /* the last unrotated line's texel row (ypos >> 8), + 1; 0: none */
    } m7stat;
} s64_builder_t;

s64_builder_t *s64_builder_new(int max_ops);
void s64_builder_free(s64_builder_t *b);

/* Build the frame. The list points into the builder (planes, sprite images): valid until the next call. */
void s64_build_frame(s64_builder_t *b, const s64_frame_t *f, s64_drawlist_t *out);
/* After s64_build_frame, once the previous frame is drawn (overlap; else at once): decode the planes' cells the
 * build left for later. The list is drawable only after this. */
void s64_build_finish(s64_builder_t *b);

#endif
