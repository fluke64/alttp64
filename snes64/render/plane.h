/*
 * Retained background planes: one SNES background decoded
 * into an image of CGRAM indices, 0 where transparent, one plane per tile priority bit, so that sprites can be
 * drawn between the two halves of a layer.
 *
 * A plane is identified by what it decodes: tile map base and size, tile data base, bits per pixel, priority. Its
 * cells (8x8) are decoded on demand (s64_plane_ensure) and stay valid until something they were decoded from
 * changes. Two ways to know that:
 *   s64_planes_invalidate   every cell of every plane is stale (the PC model's default: decode afresh each frame)
 *   s64_planes_sync         compare video RAM with the pool's own copy of it, and make stale exactly the cells whose
 *                           tile map entry changed and the cells whose tile's graphics changed (the console's way;
 *                           the PC model checks it against decoding afresh). Pages of video RAM the caller knows
 *                           to be unchanged are skipped (the console's write watch, snes64/n64/vramwatch.c)
 * Palette changes never make a cell stale: cells hold CGRAM indices.
 */
#ifndef SNES64_RENDER_PLANE_H
#define SNES64_RENDER_PLANE_H

#include <stdbool.h>
#include <stdint.h>
#include "port.h"

#define S64_PLANES 8            /* planes kept at once: mode 1's three layers by two priorities, and two spare */

/*
 * The planes' texels live in one slab, allocated with the pool, in units of 64 KB (a 256 x 256 plane; 512 x 256 and
 * 256 x 512 take two, 512 x 512 four, each run aligned to its size). Allocated once, the planes cannot leave the heap
 * in pieces, as planes of 64 and 256 KB freed and allocated in turn among the other allocations would. A plane the
 * frame being built does not use gives its units up when a new one needs them; when even that is not enough the frame
 * gets fallback rows, as when every plane is in use.
 */
#define S64_PLANE_UNIT (64 * 1024)
#define S64_PLANE_UNITS 28      /* seven planes of 512 x 512 */

/*
 * Mode 7's plane (builder.c): its 128 x 128 tile map decoded, 1024 x 1024 CGRAM indices, held in the slab as a plane
 * is. Texel row r starts at m7_texels + r * S64_M7_STRIDE; 32 transparent bytes lie before row 0, between rows and
 * after row 1023, so a mode 7 line drawn by the RDP may read up to 32 texels beyond either end of its row. A run of
 * S64_M7_UNITS units (any start), taken only by a frame whose lines are all mode 7 or blank, and given up as a plane's
 * are (unit_plane holds S64_PLANES for its units).
 */
#define S64_M7_MARGIN 32
#define S64_M7_STRIDE (1024 + S64_M7_MARGIN)
#define S64_M7_UNITS ((S64_M7_MARGIN + 1024 * S64_M7_STRIDE + S64_PLANE_UNIT - 1) / S64_PLANE_UNIT)   /* 17 */

typedef struct {
    uint16_t map_base;          /* VRAM word address of the tile map */
    uint8_t map_size;           /* BGnSC bits 1-0: 64 wide, 64 tall */
    uint8_t bpp;                /* 2 or 4 */
    uint16_t chr_base;          /* VRAM word address of the tile data */
    uint8_t prio;               /* the plane holds the tiles whose priority bit is this */
    uint8_t reserved;
} s64_plane_key_t;

struct s64_plane {
    s64_plane_key_t key;
    int w, h;                   /* 256 or 512 */
    uint8_t *texels;            /* w * h, row-major: units unit0 .. unit0 + units - 1 of the slab (NULL: none) */
    int unit0, units;
    /* Per row of cells, bit cx: the cell is decoded (in generation valid_gen; in an older one every cell is stale).
     * A cell made stale has its bit cleared; s64_plane_ensure finds a rectangle's stale cells a row at a time. */
    uint64_t valid_rows[64];
    uint32_t valid_gen;
    /* Per row of cells, bit cx: the cell's texels are all 0 (it was last decoded empty, and nothing has written it
     * since). A cell that decodes to all 0 again is not written (s64_planes_flush, s64_plane_ensure): when a tile map
     * entry changes, both of its layer's planes decode the cell, and the one whose priority it is not had 0 there
     * already, mostly. When the plane takes new units: all set if the units were never used since the slab was zeroed
     * (units_zero), else clear (they hold anything). */
    uint64_t zero_rows[64];
    uint16_t *cell_tile;        /* per cell, the tile it was decoded from (0xFFFF: none, the cell is empty) */
    uint64_t row_blocks[64];    /* per row of cells, bit t >> 4: a cell of it may have been decoded from a tile of that block
                                 * of 16 (s64_planes_sync skips the rows without a changed tile's block) */
    uint16_t *tile_cells;       /* per tile, the cells whose cell_tile it is (any of the 64 x 64, in the plane or not) */
    uint16_t page_cells[16];    /* per 4 KB page of video RAM, the cells whose cell_tile lies in it */
    uint32_t tile_dirty[32];    /* s64_planes_sync: tiles (of this plane's tile data) whose graphics changed */
    uint32_t last_used;
    uint32_t writes;            /* times the texels were written, or are new units: what was read from them since the
                                 * count was the same still holds (the builder's mosaic samples) */
    bool valid;
};

typedef struct s64_plane s64_plane_t;

#define S64_PLANE_WANTS 24

/*
 * Cells written by the machine instead of the CPU (s64_planes_put_by; the console's RSP, snes64/n64/cells.c): most cells
 * of a new map show a tile another cell of it shows, and the CPU's stores are most of a cell's cost (8 to 14 us on the
 *   console). s64_planes_flush then decodes each tile once into an image of 64 bytes, and lists a job a cell: bits 0-19
 *   the cell's first texel, its offset from the slab's start over 8 bit 20      the plane is 512 texels wide (else 256)
 *   bits 21-31  the image: 64 bytes at images + 64 * it, its rows in order
 */
#define S64_PUT_JOBS 2048
#define S64_PUT_IMAGES 768      /* image 0 is all 0 */
#define S64_PUT_MIN 32          /* fewer cells than this: the CPU's own stores */
typedef void (*s64_put_t)(const uint32_t *jobs, int n, const uint64_t *images, uint8_t *slab);

typedef struct {
    s64_plane_t planes[S64_PLANES];
    uint8_t *slab;              /* S64_PLANE_UNITS units of texels */
    int8_t unit_plane[S64_PLANE_UNITS];     /* the plane holding each unit, -1 for none */
    uint32_t units_zero;        /* bit u: unit u is all 0, as the pool zeroed the slab, and nothing has had it since; a
                                 * plane given only such units starts with every cell known 0 (zero_rows) */
    uint32_t gen;               /* the current generation; cells decoded in an older one are stale */
    uint32_t tick;
    uint32_t frame_start;       /* planes used since this tick are referenced by the frame's ops: never evicted */
    /* What the last frame built did not draw but a frame soon may (a door's circle hides it, or the screen is black):
     * decoded ahead, in the frame loop's idle time (s64_planes_idle). */
    struct s64_plane_want { s64_plane_t *p; int16_t u, v, w, h; } wants[S64_PLANE_WANTS];
    int nwants;
    uint32_t cells_idle;        /* statistics: cells decoded ahead */
    uint16_t *shadow;           /* s64_planes_sync's copy of video RAM (0x8000 words), NULL until its first call */
    void *shadow_mem;           /* its allocation (the copy sits inside it, half a data cache away from video RAM) */
    uint64_t cells_decoded;     /* statistics */
    uint64_t cells_kept;        /* statistics: cells decoded to all 0 where the texels were 0 already, not written */
    uint64_t cells_memo;        /* statistics: cells whose tile the memo below held */
    /* The tiles decoded this frame (s64_planes_frame_begin empties it): a cell showing a tile already decoded, with
     * the same palette, flips and tile data, copies its rows. The frames that decode most cells show few tiles.
     * Direct-mapped. */
    struct s64_tile_memo { uint32_t key; uint32_t zero; uint64_t rows[8]; } memo[16];
    uint32_t words_changed;     /* s64_planes_sync: video RAM words in changed four-word groups, the last call */
    uint32_t pages_compared;    /* s64_planes_sync: 4 KB pages of video RAM compared, the last call (0-16) */
    uint32_t ticks_cmp, ticks_scan;     /* s64_planes_sync, the last call (console ticks; 0 on the PC): comparing the
                                         * pages (group_changed included), and finding the changed tiles' cells */
    void (*pulse)(void);        /* the builder's pulse (builder.h), called every few ms of a long sync or decoding */
    uint32_t stale_pages;       /* pages whose copy may differ from video RAM: written, and not compared because no
                                 * plane read them; a cell decoded from one copies it first (decode_cell) */
    /* Check mode, for testing a caller's "unchanged" pages: every page is compared, and changes found in a page said
     * to be unchanged are counted here (words in changed four-word groups, since the pool began). */
    bool check_same_pages;
    uint64_t same_pages_missed;
    /* Deferred decoding (the console's builder while the previous frame is still being drawn, builder.h): stale
     * cells are listed instead of decoded, and s64_planes_flush decodes them once the RDP no longer reads the
     * planes. Cells listed count in cells_decoded as if decoded. */
    bool defer;
    struct s64_cell_row { uint64_t cells; s64_plane_t *p; int cy; } *pending;   /* bit cx: cell (cx, cy) of p */
    int npending, pending_cap;  /* rows */
    int npending_cells;
    const uint16_t *pending_vram;
    s64_put_t put;              /* the machine's writer (above), NULL for none: returns at once, the cells written in the
                                 * order of the frame's drawing (before the list drawn from them) */
    void (*put_wait)(void);     /* until the last put is written */
    uint32_t *put_jobs;         /* S64_PUT_JOBS, and S64_PUT_IMAGES images: read until the put is written */
    uint64_t *put_images;
    bool put_out;               /* a put may still be under way (s64_planes_settle) */
    uint64_t cells_put;         /* statistics: cells written so, and the images made for them */
    uint64_t images_put;
    uint32_t evictions;         /* statistics: planes that gave their units up to another */
    /* Mode 7's plane (above): its texels' row 0 (NULL: it holds no units), its first unit, its last use, and the
     * times it has been given units (its texels are all to be written again when that changes). */
    uint8_t *m7_texels;
    int m7_unit0;
    uint32_t m7_last_used;
    uint32_t m7_allocs;
} s64_plane_pool_t;

void s64_plane_pool_init(s64_plane_pool_t *pool);
void s64_plane_pool_free(s64_plane_pool_t *pool);
/* A new frame: planes used from now on are referenced by its ops and kept until the next call. */
void s64_planes_frame_begin(s64_plane_pool_t *pool);

/* Every cell of every plane becomes stale. */
void s64_planes_invalidate(s64_plane_pool_t *pool);

/* Make stale the cells whose sources in video RAM changed since the last call (the first call: every cell). */
/* same_pages: bit i set = page i (words 2048 i to 2048 i + 2047) is known unchanged since the last call; 0: none. */
/* nmi_chunks (NULL: none): of the same pages, the 64-word chunks written all the same (ppu_state.h): only those are
 * compared there. */
void s64_planes_sync(s64_plane_pool_t *pool, const uint16_t *vram, uint32_t same_pages, const uint64_t *nmi_chunks);

/* Between frames, decode ahead: a rectangle of a plane (as s64_plane_ensure's) noted while building, and up to max of the
 * noted cells still stale decoded; returns how many (fewer than max: none are left). Only after s64_build_finish, before
 * anything writes video RAM, and once the frame's layers are drawn: a stale cell's texels may be on their way to it. */
void s64_plane_want(s64_plane_pool_t *pool, s64_plane_t *p, int u, int v, int w, int h);
int s64_planes_idle(s64_plane_pool_t *pool, const uint16_t *vram, int max);

/* The plane for this key if the pool has it, not marked used; else NULL. */
s64_plane_t *s64_plane_find(s64_plane_pool_t *pool, const s64_plane_key_t *key);

/* The plane for this key, created or reused (least recently used first); NULL if every plane is in use this frame. */
s64_plane_t *s64_plane_get(s64_plane_pool_t *pool, const s64_plane_key_t *key);

/* Decode every stale cell of the wrapped rectangle [u, u + w) x [v, v + h) (plane coordinates, any values). */
void s64_plane_ensure(s64_plane_pool_t *pool, s64_plane_t *p, const uint16_t *vram, int u, int v, int w, int h);
/* Decode the cells deferred (see defer above). With put, their texels may still be on their way: */
void s64_planes_flush(s64_plane_pool_t *pool);
void s64_planes_put_by(s64_plane_pool_t *pool, s64_put_t put, void (*put_wait)(void));
/* Every cell flushed is in the planes: before the CPU reads texels. */
void s64_planes_settle(s64_plane_pool_t *pool);

/* Mode 7's plane for the frame being built: its row 0 (above), units taken (from free units first, else from planes
 * the frame does not use, least recently used first) if it holds none; NULL if no run of S64_M7_UNITS is free of the
 * frame's planes. New units hold anything: m7_allocs tells the caller to write them all again. */
uint8_t *s64_planes_m7(s64_plane_pool_t *pool);

/*
 * The part [*xa, *xb) of the screen's [x0, x1) that p's row r (any; it wraps) can show, x0 reading texel u (any): the
 * cells before and after it are known to be all 0 (zero_rows), which draws nothing. False: the whole of it is. The same
 * for the 8 rows of r's row of cells. Drawn planes are mostly empty (each holds one priority of one layer), and the RDP
 * takes 1.2 ms to copy a screen of nothing. After s64_build_finish. The PC model draws by the same rule (raster.c),
 * which checks it.
 */
static inline bool s64_plane_span(const s64_plane_t *p, int u, int r, int x0, int x1, int *xa, int *xb) {
    uint64_t z = p->zero_rows[(r & (p->h - 1)) >> 3];
    if (p->w == 256)
        z = (z & 0xFFFFFFFFu) | z << 32;
    int c0 = (u & (p->w - 1)) >> 3, f = u & 7, nc = (f + x1 - x0 + 7) >> 3;     /* nc: 33 at most */
    if (c0)
        z = z >> c0 | z << (64 - c0);
    uint64_t m = ~z & ((1ull << nc) - 1);
    if (!m)
        return false;
    int a = s64_ctz64(m), b = nc - 1;
    while (!(m >> b & 1))
        b--;
    int xl = x0 + a * 8 - f, xr = x0 + (b + 1) * 8 - f;
    *xa = xl > x0 ? xl : x0;
    *xb = xr < x1 ? xr : x1;
    return true;
}

#endif
