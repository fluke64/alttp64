/*
 * Hand-built RDP command lists for drawing SNES layers from retained CI8 images (rdplist.c).
 *
 * A frame's drawing is a few hundred loads and rectangles, and emitting them through rdpq's per-call helpers costs
 * milliseconds of CPU. Here the CPU writes the RDP's own commands into a buffer and hands it over with rdpq_exec(): no
 * RSP work per command, no helper overhead.
 *
 * Use, inside an rdpq_attach()/rdpq_detach() of a 16-bit target, with the render mode, the TLUT (upper TMEM) and
 * the scissor already set through rdpq:
 *
 *     rdplist_t l;
 *     rdplist_begin(&l, true);                       // true: the current mode is copy mode
 *     rdplist_plane_rect(&l, &plane, 0, 0, 256, 224, scroll_x, scroll_y);
 *     rdplist_blit(&l, &sprite_atlas, 0, 16 * n, 16, 16, x, y);
 *     rdplist_end(&l);                               // hands the commands to the RDP
 *     ...
 *     rdplist_frame_done();                          // once per frame, before rdpq_detach()
 *
 * Inside a list the module owns tile descriptors 0-5 and TMEM's lower 2 KB; TILE7 and the upper half (the TLUT)
 * stay rdpq's. rdplist_begin() starts with SYNC_TILE and SYNC_LOAD, rdplist_end() ends with SYNC_PIPE, SYNC_TILE and
 * SYNC_LOAD, so rdpq's own commands on either side are safe. Command buffers are recycled once the RDP has finished
 * the frame that used them (rdplist_frame_done). A list continues in the space its predecessor left, so a frame can
 * end and begin lists as often as it changes the render mode between them.
 */
#ifndef SNES64_N64_RDPLIST_H
#define SNES64_N64_RDPLIST_H

#include <stdint.h>
#include <stdbool.h>
#include <surface.h>

/*
 * A CI8 image in RDRAM: pixels 8-byte aligned, width (the row stride) a multiple of 8, at most 1024 by 1024.
 * As a plane (rdplist_plane_*), width and height must be powers of two: the plane wraps both ways.
 */
typedef struct {
    const uint8_t *pixels;
    uint16_t width, height;
} ci8_image_t;

/* The command buffers: RDPLIST_NBUF of RDPLIST_BUF_WORDS 8-byte words (128 KB in all). A buffer holds a whole frame
 * of this game's layers (1,000-2,000 words), so a frame is one hand-over to the RDP (rdplist_reserve). A frame's
 * buffers are free again once its last SYNC_FULL is done, and the next frame's list is written only after the
 * layers before it are drawn: four leave room for a frame that outgrows its buffer and the one after it. */
#define RDPLIST_NBUF 4
#define RDPLIST_BUF_WORDS 4096

typedef struct {
    uint64_t *at, *end;
    bool copy;
    /* what the RDP already holds, so it is not sent again */
    uint32_t tex_phys;
    uint16_t tex_width;
    bool strip_tiles;
    uint16_t line_pw;
    uint16_t blit_line;
    uint16_t sample_line;       /* rdplist_sample's tiles: their line, and log2 of the width they wrap at (0: none) */
    uint8_t sample_wrap;
    const uint8_t *row;         /* the scaled row TMEM holds (rdplist_scaled_row), NULL after any other load */
    uint16_t row_w;
    uint64_t *claimed;          /* the list's cache lines are claimed up to here */
} rdplist_t;

void rdplist_init(void);
void rdplist_begin(rdplist_t *l, bool copy);
void rdplist_end(rdplist_t *l);
void rdplist_frame_done(void);

/*
 * Call before the first rdpq command of a drawing pass (before rdpq_attach) whenever a SYNC_FULL (rdpq_detach*,
 * rdpq_fence, rspq_wait) may have been queued since the last call. rdpq holds back every RDP command queued behind a
 * SYNC_FULL; the next rdpq_exec (our lists) then releases them and starts its own buffer at once, and that pair hangs
 * the console's RDP: the held commands never run. This hands the RDP a one-NOP list while nothing is held, so the
 * pass's commands flow as usual. The RSP waits here for the RDP to finish the earlier work, as the pass's first list
 * would have; RSP work queued before the call (the sound) still runs beside the RDP, which is why the call goes before
 * the pass rather than right after the SYNC_FULL.
 */
void rdplist_release_hold(void);

/*
 * The screen's [x0, x1) x [y0, y1) from a plane, (u, v) being the plane texel at the screen's (x0, y0).
 * Drawn as strips of up to 8 plane rows, each one load of just the visible columns and one rectangle; in pieces where the
 * strip crosses the plane's right edge or is wider than 256.
 */
void rdplist_plane_rect(rdplist_t *l, const ci8_image_t *p, int x0, int y0, int x1, int y1, int u, int v);

/*
 * Lines y0..y1-1 of the screen from consecutive plane rows starting at v, each line from column u[y - y0] + du of
 * its row (per-line scroll; mod the plane's width). Whole plane rows are loaded, 2 KB at a time; each line is one
 * rectangle from the rows already loaded, one more each time it wraps past the plane's right edge.
 */
void rdplist_plane_lines(rdplist_t *l, const ci8_image_t *p, int x0, int x1, int y0, int y1, int v, const uint16_t *u,
                         int du);

/* The image's [s, s+w) x [t, t+h) (w x h within 2 KB) at screen (x, y), clipped at the screen's top and left. */
void rdplist_blit(rdplist_t *l, const ci8_image_t *img, int s, int t, int w, int h, int x, int y);

/*
 * A 16-bit image (RGBA5551, w x h, w a multiple of 4 and at most 512, rows w * 2 bytes apart, 8-byte aligned) drawn
 * at twice its width from the screen's (0, 0): each texel twice, side by side. For a list begun with copy = false,
 * in a 1-cycle mode that samples the nearest texel and passes it through ("4:3 SNES", backend.c). The loads use all
 * of TMEM, the TLUT's half included: load the TLUT again before the next CI8 draw.
 */
void rdplist_double16(rdplist_t *l, const void *pixels, int w, int h);
/* The same for rows y0 .. y1-1 only (each load is its own: any split gives the same pixels). */
void rdplist_double16_rows(rdplist_t *l, const void *pixels, int w, int y0, int y1);

/*
 * One screen row, [x0, x1) of row y, from a one-row CI8 image (img->width texels, at most 1024) sampled at a fixed
 * step: the pixel at x reads texel floor(s + (x - x0) * dsdx), s in 1/32 texel (s10.5) and dsdx in 1/1024 texel
 * (s5.10), as the RDP steps a texture rectangle; every texel read must lie in [0, img->width). For a list begun
 * with copy = false, in a 1-cycle mode that samples the nearest texel (mode 7 lines).
 */
void rdplist_scaled_row(rdplist_t *l, const ci8_image_t *img, int s, int dsdx, int x0, int x1, int y);
/* A mosaic op (S64_OP_MOSAIC, drawlist.h): the image's rows [0, h) loaded (stride * h at most 2 KB), the screen's
 * [x0, x1) x [y0, y1) drawn from S, T (s10.5) stepping DsDx, DtDy (s5.10) a pixel. In copy mode DsDx is the RDP's
 * 4.0 (a texel a pixel) and only T steps. */
void rdplist_mosaic(rdplist_t *l, const ci8_image_t *img, int h, int s105, int t105, int dsdx, int dtdy, int x0, int y0,
                    int x1, int y1);

/* A sample job (s64_sample_t, drawlist.h): the image's [x0, x1) x [y0, y1) from plane p at (u, v), `step` texels a pixel both
 * ways, wrapping. For a list begun with copy = false, the image the target (rdplist_color_image8), in a 1-cycle mode that writes
 * the nearest texel's own value (no palette). It loads into the lower half of TMEM only: the palette stays. */
void rdplist_sample(rdplist_t *l, const ci8_image_t *p, int u, int v, int step, int x0, int y0, int x1, int y1);

/*
 * The image the list's next commands draw into (a 16-bit surface): SYNC_PIPE and SET_COLOR_IMAGE in the list itself,
 * where rdpq_set_color_image between two lists is work for the RSP and another buffer handed to the RDP. rdpq does
 * not learn of it: its scissor and render mode stay as they were (right for a surface of the same size and depth),
 * and its own next drawing must set its target again (rdpq_attach, rdpq_set_color_image).
 */
void rdplist_color_image(rdplist_t *l, const surface_t *s);
/* An image of 8-bit pixels, `width` of them a row (a multiple of 8), 64-byte aligned. */
void rdplist_color_image8(rdplist_t *l, uint8_t *pixels, int width);

/*
 * A frame's layers as one list, one buffer handed to the RDP: the render modes, fills, targets and the TLUT's load
 * written into the list (below) instead of sent through rdpq between lists, each of which would be work for the RSP and
 * another buffer for the RDP to take.
 *
 * rdplist_reserve: before rdplist_begin, start the next list in a new buffer unless the current one has `words`
 * free (a list that outgrows its buffer continues in the next: two hand-overs).
 * rdplist_raw: n RDP command words as they are, after a SYNC_PIPE (render modes: backend.c captures rdpq's own).
 * rdplist_set_copy: whether the mode just written is copy mode (the rectangles' form).
 * rdplist_fill: in fill mode, [x0, x1) x [y0, y1) in a 16-bit colour (RGBA5551, as the framebuffer holds it).
 */
void rdplist_reserve(int words);
/* Hand the lists to the RDP through the RSP's high-priority queue (rspq_highpri_begin) from now on, or through the
 * normal queue again: high priority runs ahead of whatever the normal queue holds (backend.c, tail=overlap: the
 * frame before's RSP passes), at the next command boundary. rdplist_release_hold goes the same way. */
void rdplist_set_highpri(bool on);
void rdplist_raw(rdplist_t *l, const uint64_t *w, int n);
void rdplist_set_copy(rdplist_t *l, bool copy);
void rdplist_fill(rdplist_t *l, uint16_t rgba5551, int x0, int y0, int x1, int y1);
/* The two command words rdplist_fill writes after its SYNC_PIPE (backend.c checks them against rdpq's). */
uint64_t rdplist_fill_color_word(uint16_t rgba5551);
uint64_t rdplist_fill_rect_word(int x0, int y0, int x1, int y1);

/* The depth the next rectangles take, for a render mode with Z from the primitive (rdpq_mode_zoverride). */
void rdplist_prim_depth(rdplist_t *l, uint16_t z);

#ifdef RDPLIST_TRACE
/* Hang hunting, built with -DRDPLIST_TRACE (rdplist.c, trace()): hand-overs to report the commands before. */
#define RDPLIST_TRACE_N 2
extern int rdplist_trace_target[RDPLIST_TRACE_N][3];   /* buffer, offset in words, length in words */
#endif

/* The physical address of the command buffers, to place a hung RDP's DP_CURRENT. */
uint32_t rdplist_base(void);

/* Loads, rectangles and 8-byte command words sent since the last call; the counts restart. */
void rdplist_stats(uint32_t *loads, uint32_t *rects, uint32_t *words);
/* Buffers handed to the RDP (rdpq_exec) since the last call; the count restarts. */
uint32_t rdplist_handovers(void);
/* The times a frame used every buffer and had its lists so far released mid-frame (open_buffer), since the start. */
uint32_t rdplist_outgrown(void);
uint64_t rdplist_take_wait(void);              /* ticks spent waiting for a free buffer since the last call */

#endif
