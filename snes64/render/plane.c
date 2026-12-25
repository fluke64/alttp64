/* Retained background planes: see plane.h. */
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include "plane.h"
#include "port.h"
#include "tiles.h"

#ifndef N64
#define s64_store8_ram s64_store8   /* the PC has no cache to go around */
#endif

void s64_plane_pool_init(s64_plane_pool_t *pool) {
    memset(pool, 0, sizeof(*pool));
    pool->gen = 1;
    /* Everything the pool keeps, allocated here once (plane.h): the slab, each plane's cell records, and room for a
     * frame's deferred cells (the 13 replays decode at most 5,684 in a frame; more grow the list). */
    pool->slab = memalign(16, (size_t)S64_PLANE_UNITS * S64_PLANE_UNIT);   /* the RDP loads from 8-byte aligned rows */
    if (pool->slab) {
        /* Zeroed once, so that the first planes, made all at once when the game first shows its rooms, start with
         * their cells known 0 (zero_rows). */
        memset(pool->slab, 0, (size_t)S64_PLANE_UNITS * S64_PLANE_UNIT);
        s64_writeback(pool->slab, (size_t)S64_PLANE_UNITS * S64_PLANE_UNIT);
        pool->units_zero = (1u << S64_PLANE_UNITS) - 1;
    }
    memset(pool->unit_plane, -1, sizeof(pool->unit_plane));
    for (int i = 0; i < S64_PLANES; i++) {
        pool->planes[i].cell_tile = malloc(64 * 64 * sizeof(uint16_t));
        pool->planes[i].tile_cells = calloc(1024, sizeof(uint16_t));
        if (!pool->planes[i].cell_tile || !pool->planes[i].tile_cells)
            pool->slab = NULL;
        else
            memset(pool->planes[i].cell_tile, 0xFF, 64 * 64 * sizeof(uint16_t));    /* no cell has a tile yet */
    }
    pool->pending_cap = 1024;                   /* rows of cells: 16 KB */
    pool->pending = malloc(sizeof(*pool->pending) * (size_t)pool->pending_cap);
    if (!pool->slab || !pool->pending)
        s64_fail("plane: out of memory (the pool)");
}

void s64_plane_pool_free(s64_plane_pool_t *pool) {
    for (int i = 0; i < S64_PLANES; i++) {
        free(pool->planes[i].cell_tile);
        free(pool->planes[i].tile_cells);
    }
    free(pool->slab);
    free(pool->shadow_mem);
    free(pool->pending);
    free(pool->put_jobs);
    free(pool->put_images);
    memset(pool, 0, sizeof(*pool));
}

void s64_planes_frame_begin(s64_plane_pool_t *pool) {
    pool->frame_start = ++pool->tick;
    pool->nwants = 0;
    for (int i = 0; i < 16; i++)
        pool->memo[i].key = 0;                  /* the frame's video RAM is new */
}

void s64_planes_invalidate(s64_plane_pool_t *pool) { pool->gen++; }

/*
 * What a page (2048 words, on a multiple of its size) of video RAM holds for the planes: the planes whose tile map covers
 * it, and those whose tiles it holds. Tile map bases are multiples of 1K words, so a map may cover half a page; the tiles
 * a plane may use are 16 or 8 K words from a base that is a multiple of 4K. Worked out once for a page with a change, not
 * for each four words of it, eight planes each time: a room's scroll starts with 1,400-2,000 changed words on every
 * other frame.
 */
typedef struct {
    int nmaps, nchrs;
    s64_plane_t *map[S64_PLANES], *chr[S64_PLANES];
} page_use_t;

static void page_uses(s64_plane_pool_t *pool, unsigned page, page_use_t *u) {
    u->nmaps = u->nchrs = 0;
    for (int i = 0; i < S64_PLANES; i++) {
        s64_plane_t *p = &pool->planes[i];
        if (!p->valid)
            continue;
        unsigned words = (unsigned)(p->w / 256) * (unsigned)(p->h / 256) * 1024;
        unsigned a = (page * 2048 - p->key.map_base) & 0x7fff;      /* the page's start in the map; or its second half's */
        if (a < words || ((a + 1024) & 0x7fff) < words)
            u->map[u->nmaps++] = p;
        unsigned rel = (page * 2048 - p->key.chr_base) & 0x7fff;
        if (rel < (1024u << (p->key.bpp == 4 ? 4 : 3)) && p->page_cells[page])
            u->chr[u->nchrs++] = p;     /* (with no cell decoded from the page's tiles there is nothing to find) */
    }
}

/* Something in the four video RAM words from a (a multiple of 4) changed: their tile map cells in every plane that
 * maps them, and their tile in every plane that draws from it. Tile map bases are multiples of 1K words and tiles
 * are 8 or 16 words from a base that is a multiple of 4K, so the four words are one tile's or four whole entries. */
static inline void group_changed(const page_use_t *u, unsigned a) {
    for (int i = 0; i < u->nmaps; i++) {
        s64_plane_t *p = u->map[i];
        const s64_plane_key_t *k = &p->key;
        unsigned screens = (unsigned)(p->w / 256) * (unsigned)(p->h / 256);
        unsigned off = (a - k->map_base) & 0x7fff;
        if (off >= screens * 1024)
            continue;
        /* four entries side by side on one row of cells (a row of a screen is 32 entries) */
        unsigned s = off >> 10, within = off & 1023;
        int cx = within & 31, cy = within >> 5;
        if (k->map_size & 1) {
            cx += (s & 1) * 32;
            cy += (s >> 1) * 32;
        } else {
            cy += s * 32;
        }
        p->valid_rows[cy] &= ~(15ull << cx);
    }
    for (int i = 0; i < u->nchrs; i++) {
        /* Only a tile some cell was decoded from: the others (the sprites' tiles, mostly, which change every frame
         * and lie in the 4 bpp planes' tile ranges) have no cell to decode again, and are not looked for. */
        s64_plane_t *p = u->chr[i];
        unsigned t = ((a - p->key.chr_base) & 0x7fff) >> (p->key.bpp == 4 ? 4 : 3);
        if (p->tile_cells[t])
            p->tile_dirty[t >> 5] |= 1u << (t & 31);
    }
}

void s64_planes_sync(s64_plane_pool_t *pool, const uint16_t *vram, uint32_t same_pages, const uint64_t *nmi_chunks) {
    pool->words_changed = 0;
    pool->pages_compared = 0;
    if (!pool->shadow) {
        /* The N64's data cache is 8 KB and direct-mapped: a copy a multiple of 8 KB away from video RAM would evict
         * each line the comparison loads from the other. Place it half a cache away. */
        pool->shadow_mem = malloc(0x10000 + 0x2000 + 16);
        uintptr_t base = ((uintptr_t)pool->shadow_mem + 15) & ~(uintptr_t)15;
        uintptr_t want = ((uintptr_t)vram + 0x1000) & 0x1fff;
        base += (want - (base & 0x1fff)) & 0x1fff;
        pool->shadow = (uint16_t *)base;
        memcpy(pool->shadow, vram, 0x8000 * sizeof(uint16_t));
        pool->stale_pages = 0;
        pool->gen++;
        return;
    }
    /* The pages a plane reads: its tile map's, and those holding a tile some cell of it was decoded from. A page no
     * plane reads (the sprites' tiles, written every frame) is not compared: no cell has anything to decode again.
     * Its copy goes stale (stale_pages), and the first cell decoded from it copies the page from video RAM, the same
     * words the cell reads: a comparison against the stale copy would miss a page written back to what it held. */
    uint32_t used = 0;
    for (int i = 0; i < S64_PLANES; i++) {
        const s64_plane_t *p = &pool->planes[i];
        if (!p->valid)
            continue;
        unsigned words = (unsigned)(p->w / 256) * (unsigned)(p->h / 256) * 1024;
        for (unsigned w = 0; w < words; w += 1024)
            used |= 1u << (((p->key.map_base + w) & 0x7fff) >> 11);
        for (int pg = 0; pg < 16; pg++)
            if (p->page_cells[pg])
                used |= 1u << pg;
    }
    uint32_t tc0 = s64_ticks();
    /* Compare four words at a time, page by page, skipping the pages known unchanged; most frames change little. */
    const uint64_t *v = (const uint64_t *)vram;
    uint64_t *s = (uint64_t *)pool->shadow;
    enum { kGroupsPerPage = 2048 / 4 };
    for (unsigned page = 0; page < 16; page++) {
        bool same = same_pages >> page & 1, found = false;
        page_use_t use;
        /* The page's chunks listed as written past the watch (32 of 64 words; plane.h). */
        uint32_t listed = nmi_chunks ? (uint32_t)(nmi_chunks[page >> 1] >> ((page & 1) * 32)) : 0;
        if (!pool->check_same_pages) {
            if (same && !listed)
                continue;
            if (!(used >> page & 1)) {
                pool->stale_pages |= 1u << page;
                continue;
            }
            if (same && !(pool->stale_pages >> page & 1)) {
                /* Written only in the listed chunks, and the copy is the page's elsewhere: those chunks alone. */
                for (; listed; listed &= listed - 1) {
                    unsigned c = (unsigned)s64_ctz32(listed);
                    for (unsigned q = page * kGroupsPerPage + c * 16; q < page * kGroupsPerPage + c * 16 + 16; q++) {
                        if (v[q] == s[q])
                            continue;
                        if (!found)
                            page_uses(pool, page, &use);
                        found = true;
                        group_changed(&use, q * 4);
                        pool->words_changed += 4;
                        s[q] = v[q];
                    }
                }
                continue;
            }
        }
        if (pool->pulse && (pool->pages_compared & 1))
            pool->pulse();
        pool->stale_pages &= ~(1u << page);     /* compared: the copy is video RAM again, below */
        pool->pages_compared++;
        for (unsigned q = page * kGroupsPerPage; q < (page + 1) * kGroupsPerPage; q++) {
            if (v[q] == s[q])
                continue;
            if (!found)
                page_uses(pool, page, &use);
            found = true;
            group_changed(&use, q * 4);
            pool->words_changed += 4;
            if (same && pool->check_same_pages && !(listed >> ((q - page * kGroupsPerPage) / 16) & 1))
                pool->same_pages_missed += 4;   /* a change outside the watch's pages and the listed chunks (a stale
                                                 * page compared in full outside the check is not one) */
            s[q] = v[q];
        }
    }
    uint32_t tc1 = s64_ticks();
    pool->ticks_cmp = tc1 - tc0;
    if (pool->pulse)
        pool->pulse();
    for (int i = 0; i < S64_PLANES; i++) {
        s64_plane_t *p = &pool->planes[i];
        bool any = false;
        for (int j = 0; j < 32; j++)
            any |= p->tile_dirty[j] != 0;
        if (!any)
            continue;
        if (p->valid && p->valid_gen == pool->gen) {
            /* The changed tiles' cells: as many as their counts say (tile_cells), so the scan stops once it has met
             * them all. Not a scan of the valid bits with __builtin_ctzll: the VR4300 has no count-zeros instruction,
             * and GCC calls __ctzdi2 for every valid cell. */
            unsigned need = 0;                  /* (no count-zeros or popcount calls: plain bit tests) */
            uint64_t blocks = 0;                /* the changed tiles' blocks of 16 */
            for (int j = 0; j < 32; j++)
                if (p->tile_dirty[j]) {
                    blocks |= (uint64_t)((p->tile_dirty[j] & 0xffff ? 1 : 0) | (p->tile_dirty[j] >> 16 ? 2 : 0)) << (j * 2);
                    for (int b = 0; b < 32; b++)
                        if (p->tile_dirty[j] >> b & 1)
                            need += p->tile_cells[j * 32 + b];
                }
            /* cells beyond the plane's size are never decoded: its rows hold them all */
            for (int cy = 0; cy < p->h / 8 && need; cy++) {
                if (!(p->row_blocks[cy] & blocks))
                    continue;
                const uint16_t *ct = &p->cell_tile[cy * 64];
                uint64_t seen = 0;              /* the row's blocks as they are: old ones go */
                bool whole = true;
                for (int cx = 0; cx < p->w / 8; cx++) {
                    uint16_t t = ct[cx];
                    if (t == 0xFFFF)
                        continue;
                    seen |= 1ull << (t >> 4);
                    if (p->tile_dirty[t >> 5] >> (t & 31) & 1) {
                        p->valid_rows[cy] &= ~(1ull << cx);
                        if (--need == 0) {
                            whole = cx == p->w / 8 - 1;
                            break;
                        }
                    }
                }
                if (whole)
                    p->row_blocks[cy] = seen;
            }
        }
        memset(p->tile_dirty, 0, sizeof(p->tile_dirty));
    }
    pool->ticks_scan = s64_ticks() - tc1;
}

/* A plane gives up its texels' units (it holds none after). */
static void plane_release(s64_plane_pool_t *pool, s64_plane_t *p) {
    for (int u = p->unit0; u < p->unit0 + p->units; u++)
        pool->unit_plane[u] = -1;
    p->texels = NULL;
    p->units = 0;
    p->valid = false;
}

/* Mode 7's plane gives up its units. */
static void m7_release(s64_plane_pool_t *pool) {
    if (!pool->m7_texels)
        return;
    for (int u = pool->m7_unit0; u < pool->m7_unit0 + S64_M7_UNITS; u++)
        pool->unit_plane[u] = -1;
    pool->m7_texels = NULL;
}

/* Whoever holds unit u gives up all its units. */
static void unit_release(s64_plane_pool_t *pool, int u) {
    int o = pool->unit_plane[u];
    if (o < 0)
        return;
    if (o == S64_PLANES)
        m7_release(pool);
    else
        plane_release(pool, &pool->planes[o]);
    pool->evictions++;
}

/*
 * A run of n units starting at a multiple of step, for a new plane (n 1, 2 or 4, step n) or mode 7's (n
 * S64_M7_UNITS, step 1): free units where there are (in the block of 4 with the fewest others free, so that smaller
 * planes pack together), else units of planes the frame being built does not use, those least recently used first.
 * -1 if every run holds a unit of a plane the frame uses. Taking a plane's units needs no wait for the previous
 * frame's drawing: texels are written only by decoding, which the console's builder defers until that drawing is
 * done (s64_planes_flush; mode 7's plane, builder.c).
 */
static int plane_find_run(const s64_plane_pool_t *pool, int n, int step) {
    int best = -1, best_evict = 0, best_fit = 0;
    uint32_t best_age = 0;
    for (int c = 0; c + n <= S64_PLANE_UNITS; c += step) {
        int ok = 1, evict = 0;
        uint32_t age = 0;                       /* the latest use among the planes it would take units from */
        for (int u = c; u < c + n && ok; u++) {
            int o = pool->unit_plane[u];
            if (o < 0)
                continue;
            uint32_t used = o == S64_PLANES ? pool->m7_last_used : pool->planes[o].last_used;
            if (used >= pool->frame_start)
                ok = 0;
            else if (!evict || used > age)
                evict = 1, age = used;
        }
        if (!ok)
            continue;
        int fit = 0;                            /* free units left in its block of 4 */
        for (int u = c & ~3; u < (c & ~3) + 4 && u < S64_PLANE_UNITS; u++)
            fit += pool->unit_plane[u] < 0 && (u < c || u >= c + n);
        bool better = best < 0 || evict < best_evict ||
                      (evict == best_evict && (evict ? age < best_age : fit < best_fit));
        if (better) {
            best = c;
            best_evict = evict;
            best_age = age;
            best_fit = fit;
        }
    }
    return best;
}

s64_plane_t *s64_plane_find(s64_plane_pool_t *pool, const s64_plane_key_t *key) {
    for (int i = 0; i < S64_PLANES; i++)
        if (pool->planes[i].valid && memcmp(&pool->planes[i].key, key, sizeof(*key)) == 0)
            return &pool->planes[i];
    return NULL;
}

s64_plane_t *s64_plane_get(s64_plane_pool_t *pool, const s64_plane_key_t *key) {
    pool->tick++;
    s64_plane_t *victim = &pool->planes[0];
    for (int i = 0; i < S64_PLANES; i++) {
        s64_plane_t *p = &pool->planes[i];
        if (p->valid && memcmp(&p->key, key, sizeof(*key)) == 0) {
            p->last_used = pool->tick;
            return p;
        }
        if (!p->valid || (victim->valid && p->last_used < victim->last_used))
            victim = p;
    }
    if (victim->valid && victim->last_used >= pool->frame_start)
        return NULL;
    s64_plane_t *p = victim;
    int w = (key->map_size & 1) ? 512 : 256, h = (key->map_size & 2) ? 512 : 256;
    int n = w * h / S64_PLANE_UNIT;             /* texels for this map's size only: 1, 2 or 4 units */
    plane_release(pool, p);                     /* (not used by the frame being built) */
    int c = plane_find_run(pool, n, n);
    if (c < 0)
        return NULL;                            /* the slab is taken by planes the frame uses */
    for (int u = c; u < c + n; u++)
        unit_release(pool, u);
    for (int u = c; u < c + n; u++)
        pool->unit_plane[u] = (int8_t)(p - pool->planes);
    p->unit0 = c;
    p->units = n;
    p->texels = pool->slab + (size_t)c * S64_PLANE_UNIT;
    p->key = *key;
    p->w = w;
    p->h = h;
    p->writes++;
    memset(p->valid_rows, 0, sizeof(p->valid_rows));
    uint32_t mine = ((1u << n) - 1) << c;
    memset(p->zero_rows, (pool->units_zero & mine) == mine ? 0xFF : 0, sizeof(p->zero_rows));  /* else: anything */
    pool->units_zero &= ~mine;
    p->valid_gen = pool->gen;
    memset(p->tile_dirty, 0, sizeof(p->tile_dirty));
    /* No cell has a tile of the new key yet (the counts by page depend on the key's tile data address). */
    memset(p->cell_tile, 0xFF, 64 * 64 * sizeof(uint16_t));
    memset(p->row_blocks, 0, sizeof(p->row_blocks));
    memset(p->tile_cells, 0, 1024 * sizeof(uint16_t));
    memset(p->page_cells, 0, sizeof(p->page_cells));
    p->valid = true;
    p->last_used = pool->tick;
    return p;
}

/* A cell is about to read video RAM page `page`: if its copy is stale, it becomes video RAM again first. */
static inline void page_fresh(s64_plane_pool_t *pool, const uint16_t *vram, unsigned page) {
    if (pool->stale_pages >> page & 1) {
        pool->stale_pages &= ~(1u << page);
        if (pool->shadow)
            memcpy(pool->shadow + page * 2048, vram + page * 2048, 2048 * sizeof(uint16_t));
    }
}

/* The tile map word of cell (cx, cy), by the SNES's layout of 32x32 screens. */
static inline uint32_t entry_at(const s64_plane_key_t *k, int cx, int cy) {
    uint32_t screen = 0;
    if (cx & 32) screen += 0x400;
    if (cy & 32) screen += k->map_size & 1 ? 0x800 : 0x400;
    return (k->map_base + screen + ((cy & 31) << 5) + (cx & 31)) & 0x7fff;
}

/* Cell (cx, cy) as it is about to be decoded: its tile map entry read and its records kept. -1: the tile is of the other
 * priority, so the cell is all 0. */
static inline int cell_entry(s64_plane_pool_t *pool, s64_plane_t *p, const uint16_t *vram, int cx, int cy) {
    const s64_plane_key_t *k = &p->key;
    uint32_t ea = entry_at(k, cx, cy);
    page_fresh(pool, vram, ea >> 11);
    uint16_t entry = vram[ea];
    uint16_t *ct = &p->cell_tile[cy * 64 + cx];
    unsigned tshift = k->bpp == 4 ? 4 : 3;      /* tiles of 16 or 8 words, never across a page */
    if (*ct != 0xFFFF) {
        p->tile_cells[*ct]--;
        p->page_cells[((k->chr_base + (*ct << tshift)) & 0x7fff) >> 11]--;
    }
    *ct = 0xFFFF;
    if (((entry >> 13) & 1) != k->prio)
        return -1;
    int tile = entry & 0x3ff;
    *ct = (uint16_t)tile;
    p->row_blocks[cy] |= 1ull << (tile >> 4);
    p->tile_cells[tile]++;
    unsigned tpage = ((k->chr_base + ((unsigned)tile << tshift)) & 0x7fff) >> 11;
    page_fresh(pool, vram, tpage);
    p->page_cells[tpage]++;
    return entry;
}

/* What a decoded tile's rows depend on besides video RAM: the entry without its priority bit, and the tile data's place
 * (4K-word aligned) and depth. Never 0. */
static inline uint32_t tile_key(const s64_plane_key_t *k, unsigned entry) {
    return (entry & 0xdfffu) | (uint32_t)(k->chr_base >> 12) << 16 | (uint32_t)k->bpp << 20 | 1u << 24;
}

/* The tile of a tile map entry into rows[0..7] (texel rows in screen order, as s64_store8 takes them); true if all 64
 * texels are 0. */
static bool decode_tile(const s64_plane_key_t *k, const uint16_t *vram, unsigned entry, uint64_t *rows) {
    int tile = entry & 0x3ff, pal = (entry >> 10) & 7;
    bool hflip = entry & 0x4000, vflip = entry & 0x8000;
    uint64_t base8 = s64_repeat8(k->bpp == 4 ? pal * 16 : pal * 4), any = 0;
    for (int r = 0; r < 8; r++) {
        int tr = vflip ? 7 - r : r;
        if (k->bpp == 4) {
            uint32_t a = k->chr_base + tile * 16 + tr;
            uint16_t w0 = vram[a & 0x7fff], w1 = vram[(a + 8) & 0x7fff];
            rows[r] = s64_row8(w0, w0 >> 8, w1, w1 >> 8, base8, hflip);
        } else {
            uint16_t w0 = vram[(k->chr_base + tile * 8 + tr) & 0x7fff];
            rows[r] = s64_row8(w0, w0 >> 8, 0, 0, base8, hflip);
        }
        any |= rows[r];
    }
    return any == 0;
}

/* One 8x8 cell decoded into rows[0..7], its records kept. True if all 64 texels are 0: a tile of the other priority, or
 * a tile whose pixels are all transparent. */
static bool decode_cell(s64_plane_pool_t *pool, s64_plane_t *p, const uint16_t *vram, int cx, int cy, uint64_t *rows) {
    int entry = cell_entry(pool, p, vram, cx, cy);
    if (entry < 0) {
        for (int r = 0; r < 8; r++)
            rows[r] = 0;
        return true;
    }
    /* The tile's rows, if this frame decoded it already (the memo, plane.h). */
    uint32_t key = tile_key(&p->key, (unsigned)entry);
    struct s64_tile_memo *m = &pool->memo[(entry ^ entry >> 4 ^ entry >> 8 ^ entry >> 12) & 15];
    if (m->key == key) {
        for (int r = 0; r < 8; r++)
            rows[r] = m->rows[r];
        pool->cells_memo++;
        return m->zero;
    }
    m->key = key;
    m->zero = decode_tile(&p->key, vram, (unsigned)entry, rows);
    for (int r = 0; r < 8; r++)
        m->rows[r] = rows[r];
    return m->zero;
}

/*
 * Of a row's stale cells, those that need no decoding: the tile is of the other priority, so they are to be all 0, and
 * their texels are (zero_rows). Their records are kept as decode_cell keeps them; no texel is written, so it may be done
 * while the RDP still reads the plane. Half the cells of a new map (both of a layer's planes decode every cell of it).
 * Returns the cells left.
 */
static uint64_t skip_other_priority(s64_plane_pool_t *pool, s64_plane_t *p, const uint16_t *vram, int cy, uint64_t stale) {
    const s64_plane_key_t *k = &p->key;
    unsigned tshift = k->bpp == 4 ? 4 : 3, prio = k->prio;
    uint16_t *cts = &p->cell_tile[cy * 64];
    uint64_t left = stale;
    for (uint64_t c = stale & p->zero_rows[cy]; c;) {
        int cx = s64_ctz64(c), end = (cx | 31) + 1;             /* a run of them inside one screen: one row of words */
        uint32_t ea = entry_at(k, cx, cy);
        page_fresh(pool, vram, ea >> 11);
        const uint16_t *e = vram + ea;
        uint64_t bit = 1ull << cx;
        for (; cx < end && (c & bit); cx++, bit <<= 1, e++) {
            c &= ~bit;
            if ((*e >> 13 & 1) == prio)
                continue;
            unsigned ct = cts[cx];
            if (ct != 0xFFFF) {
                p->tile_cells[ct]--;
                p->page_cells[((k->chr_base + (ct << tshift)) & 0x7fff) >> 11]--;
                cts[cx] = 0xFFFF;
            }
            left &= ~bit;
            pool->cells_decoded++;                  /* (counted as every cell is) */
            pool->cells_kept++;
        }
    }
    return left;
}

/* A cell just decoded (zero: all its texels 0): true if its texels in the plane are 0 already, so it need not be
 * written (plane.h, zero_rows); its bit then says what it will hold. */
static inline bool cell_kept(s64_plane_pool_t *pool, s64_plane_t *p, int cx, int cy, bool zero) {
    uint64_t bit = 1ull << cx;
    bool kept = zero && (p->zero_rows[cy] & bit);
    if (zero)
        p->zero_rows[cy] |= bit;
    else
        p->zero_rows[cy] &= ~bit;
    pool->cells_kept += kept;
    p->writes += !kept;
    return kept;
}

/* A decoded cell into the plane, straight into RAM for the RDP (s64_store8_ram: no cache line taken, none written
 * back; the mosaic, the one CPU reader of the planes, invalidates what it reads). */
static void store_cell(s64_plane_t *p, int cx, int cy, const uint64_t *rows) {
    uint8_t *dst = p->texels + (cy * 8) * p->w + cx * 8;
    for (int r = 0; r < 8; r++)
        s64_store8_ram(dst + r * p->w, rows[r]);
}

/* Bits [a, a + n) of a row's mask, n <= 64. */
static inline uint64_t cell_bits(int a, int n) { return (n >= 64 ? ~0ull : (1ull << n) - 1) << a; }

/* The stale cells of a rectangle decoded at once, max of them at most; how many were. */
static int ensure_some(s64_plane_pool_t *pool, s64_plane_t *p, const uint16_t *vram, int u, int v, int w, int h, int max) {
    int cw = p->w / 8, ch = p->h / 8, n = 0;
    int cx0 = (u & (p->w - 1)) >> 3, cy0 = (v & (p->h - 1)) >> 3;
    int ncx = ((u & 7) + w + 7) >> 3, ncy = ((v & 7) + h + 7) >> 3;
    if (ncx > cw) ncx = cw;
    if (ncy > ch) ncy = ch;
    uint64_t want = cx0 + ncx <= cw ? cell_bits(cx0, ncx) : cell_bits(cx0, cw - cx0) | cell_bits(0, cx0 + ncx - cw);
    for (int j = 0; j < ncy; j++) {
        int cy = (cy0 + j) & (ch - 1);
        for (uint64_t stale = want & ~p->valid_rows[cy]; stale; stale &= stale - 1) {
            if (n == max)
                return n;
            int cx = s64_ctz64(stale);
            uint64_t rows[8];
            if (!cell_kept(pool, p, cx, cy, decode_cell(pool, p, vram, cx, cy, rows)))
                store_cell(p, cx, cy, rows);
            p->valid_rows[cy] |= 1ull << cx;
            n++;
        }
    }
    return n;
}

void s64_plane_want(s64_plane_pool_t *pool, s64_plane_t *p, int u, int v, int w, int h) {
    if (pool->nwants < S64_PLANE_WANTS && w > 0 && h > 0)
        pool->wants[pool->nwants++] = (struct s64_plane_want){ p, (int16_t)u, (int16_t)v, (int16_t)w, (int16_t)h };
}

int s64_planes_idle(s64_plane_pool_t *pool, const uint16_t *vram, int max) {
    int n = 0;
    while (pool->nwants && n < max) {
        const struct s64_plane_want *k = &pool->wants[pool->nwants - 1];
        if (k->p->valid && k->p->valid_gen == pool->gen)
            n += ensure_some(pool, k->p, vram, k->u, k->v, k->w, k->h, max - n);
        if (n < max)
            pool->nwants--;                     /* all of it decoded */
    }
    pool->cells_idle += (uint32_t)n;
    return n;
}

void s64_plane_ensure(s64_plane_pool_t *pool, s64_plane_t *p, const uint16_t *vram, int u, int v, int w, int h) {
    if (p->valid_gen != pool->gen) {            /* every cell stale since s64_planes_invalidate */
        memset(p->valid_rows, 0, sizeof(p->valid_rows));
        p->valid_gen = pool->gen;
    }
    int cw = p->w / 8, ch = p->h / 8;           /* powers of two: wrap with masks (a division is slow on the N64) */
    int cx0 = (u & (p->w - 1)) >> 3, cy0 = (v & (p->h - 1)) >> 3;
    int ncx = ((u & 7) + w + 7) >> 3, ncy = ((v & 7) + h + 7) >> 3;
    if (ncx > cw) ncx = cw;
    if (ncy > ch) ncy = ch;
    /* The columns wanted, wrapping at the plane's width: one row's mask, the same for every row. */
    uint64_t want = cx0 + ncx <= cw ? cell_bits(cx0, ncx) : cell_bits(cx0, cw - cx0) | cell_bits(0, cx0 + ncx - cw);
    for (int j = 0; j < ncy; j++) {
        int cy = (cy0 + j) & (ch - 1);
        uint64_t stale = want & ~p->valid_rows[cy];
        if (!stale)
            continue;                           /* (most rows, most frames) */
        p->valid_rows[cy] |= stale;
        stale = skip_other_priority(pool, p, vram, cy, stale);
        if (!stale)
            continue;
        int count = s64_popcount64(stale);
        pool->cells_decoded += (uint64_t)count;
        if (pool->defer) {
            if (pool->npending == pool->pending_cap) {
                int cap = pool->pending_cap ? pool->pending_cap * 2 : 256;
                struct s64_cell_row *n = realloc(pool->pending, sizeof(*n) * (size_t)cap);
                if (!n)
                    s64_fail("plane: out of memory (deferred cells)");
                pool->pending = n;
                pool->pending_cap = cap;
            }
            pool->pending[pool->npending++] = (struct s64_cell_row){ stale, p, cy };
            pool->npending_cells += count;
            pool->pending_vram = vram;
            continue;
        }
        for (; stale; stale &= stale - 1) {
            int cx = s64_ctz64(stale);
            uint64_t rows[8];
            if (!cell_kept(pool, p, cx, cy, decode_cell(pool, p, vram, cx, cy, rows)))
                store_cell(p, cx, cy, rows);
        }
    }
}

uint8_t *s64_planes_m7(s64_plane_pool_t *pool) {
    pool->tick++;
    if (!pool->m7_texels) {
        int c = plane_find_run(pool, S64_M7_UNITS, 1);
        if (c < 0)
            return NULL;
        for (int u = c; u < c + S64_M7_UNITS; u++)
            unit_release(pool, u);
        for (int u = c; u < c + S64_M7_UNITS; u++)
            pool->unit_plane[u] = S64_PLANES;
        pool->units_zero &= ~(((1u << S64_M7_UNITS) - 1) << c);
        pool->m7_unit0 = c;
        pool->m7_texels = pool->slab + (size_t)c * S64_PLANE_UNIT + S64_M7_MARGIN;
        pool->m7_allocs++;
    }
    pool->m7_last_used = pool->tick;
    return pool->m7_texels;
}

void s64_planes_put_by(s64_plane_pool_t *pool, s64_put_t put, void (*put_wait)(void)) {
    pool->put_jobs = memalign(16, S64_PUT_JOBS * sizeof(uint32_t));
    pool->put_images = memalign(16, S64_PUT_IMAGES * 64);
    if (!pool->put_jobs || !pool->put_images)
        s64_fail("plane: out of memory (cells to put)");
    memset(pool->put_images, 0, 64);
    s64_writeback(pool->put_images, 64);
    pool->put = put;
    pool->put_wait = put_wait;
}

void s64_planes_settle(s64_plane_pool_t *pool) {
    if (pool->put_out)
        pool->put_wait();
    pool->put_out = false;
}

/* n fewer (add -n) or more cells of tile t in p's records. */
static inline void count_tile(s64_plane_t *p, unsigned t, int add) {
    unsigned tshift = p->key.bpp == 4 ? 4 : 3;
    p->tile_cells[t] = (uint16_t)(p->tile_cells[t] + add);
    p->page_cells[((p->key.chr_base + (t << tshift)) & 0x7fff) >> 11] =
        (uint16_t)(p->page_cells[((p->key.chr_base + (t << tshift)) & 0x7fff) >> 11] + add);
}

/*
 * The deferred cells as jobs for put (plane.h): the rows taken, all of them unless the jobs or the images run out.
 * A row of cells at a time, with the same records as decode_cell's: a new map is runs of one tile over runs of another,
 * so what a cell shares with its neighbour is done once a run. A cell at a time takes 8 to 14 us, nearly all of it
 * cache misses in the records.
 */
static int flush_put(s64_plane_pool_t *pool) {
    s64_planes_settle(pool);                    /* (the last frame's, drawn by now: no wait) */
    struct { uint32_t key, img; } tab[64];      /* the images made: by tile_key, direct-mapped */
    memset(tab, 0, sizeof(tab));
    uint32_t *jobs = pool->put_jobs;
    const uint16_t *vram = pool->pending_vram;
    int i = 0, nj = 0, ni = 1, cells = 0, next_pulse = 256;
    uint64_t kept = 0, memo = 0;
    for (; i < pool->npending && nj + 64 <= S64_PUT_JOBS && ni + 64 <= S64_PUT_IMAGES; i++) {
        if (pool->pulse && cells >= next_pulse) {
            pool->pulse();
            next_pulse = cells + 256;
        }
        const struct s64_cell_row *row = &pool->pending[i];
        s64_plane_t *p = row->p;
        const s64_plane_key_t *k = &p->key;
        int cy = row->cy;
        unsigned prio = k->prio, tshift = k->bpp == 4 ? 4 : 3;
        uint16_t *cts = &p->cell_tile[cy * 64];
        uint32_t job0 = (uint32_t)(p->texels - pool->slab + cy * 8 * p->w) >> 3 | (p->w == 512 ? 1u << 20 : 0);
        uint64_t left = row->cells, zeros = p->zero_rows[cy], blocks = p->row_blocks[cy];
        unsigned old = 0xFFFF, now = 0xFFFF;    /* the runs being counted: tiles the cells had, tiles they get */
        int nold = 0, nnow = 0;
        unsigned last = 0x10000, tile = 0xFFFF; /* the last cell's entry, its tile (0xFFFF: the other priority) and image */
        uint32_t img = 0;
        while (left) {
            int cx = s64_ctz64(left);
            uint32_t ea = entry_at(k, cx, cy);
            page_fresh(pool, vram, ea >> 11);
            const uint16_t *e = vram + ea;
            int end = (cx | 31) + 1;            /* one screen's row of words */
            for (uint64_t bit = 1ull << cx; cx < end && (left & bit); cx++, bit <<= 1) {
                left &= ~bit;
                cells++;
                unsigned entry = *e++;
                if (entry != last) {
                    last = entry;
                    if ((entry >> 13 & 1) != prio) {
                        tile = 0xFFFF;
                        img = 0;
                    } else {
                        tile = entry & 0x3ff;
                        blocks |= 1ull << (tile >> 4);
                        uint32_t key = tile_key(k, entry);
                        __typeof__(tab[0]) *t = &tab[(entry ^ entry >> 5 ^ entry >> 10) & 63];
                        if (t->key != key) {
                            page_fresh(pool, vram, ((k->chr_base + (tile << tshift)) & 0x7fff) >> 11);
                            uint64_t rows[8];
                            t->key = key;
                            t->img = 0;
                            if (!decode_tile(k, vram, entry, rows)) {
                                uint64_t *to = pool->put_images + ni * 8;
                                s64_claim(to, 64);
                                for (int r = 0; r < 8; r++)
                                    s64_store8((uint8_t *)(to + r), rows[r]);
                                s64_writeback(to, 64);
                                t->img = (uint32_t)ni++;
                            }
                        } else {
                            memo++;
                        }
                        img = t->img;
                    }
                } else if (tile != 0xFFFF) {
                    memo++;
                }
                unsigned had = cts[cx];
                if (had != tile) {              /* (else its counts stay) */
                    cts[cx] = (uint16_t)tile;
                    if (had != old) {
                        if (nold)
                            count_tile(p, old, -nold);
                        old = had;
                        nold = 0;
                    }
                    nold += had != 0xFFFF;
                    if (tile != now) {
                        if (nnow)
                            count_tile(p, now, nnow);
                        now = tile;
                        nnow = 0;
                    }
                    nnow += tile != 0xFFFF;
                }
                if (!img) {
                    if (zeros & bit) {
                        kept++;
                        continue;
                    }
                    zeros |= bit;
                } else {
                    zeros &= ~bit;
                }
                if (!(nj & 3))
                    s64_claim(jobs + nj, 16);
                jobs[nj++] = (job0 + (uint32_t)cx) | img << 21;
            }
        }
        if (nold)
            count_tile(p, old, -nold);
        if (nnow)
            count_tile(p, now, nnow);
        p->zero_rows[cy] = zeros;
        p->row_blocks[cy] = blocks;
        p->writes++;
    }
    pool->cells_kept += kept;
    pool->cells_memo += memo;
    if (nj) {
        s64_writeback(jobs, (unsigned long)nj * sizeof(*jobs));
        pool->put(jobs, nj, pool->put_images, pool->slab);
        pool->put_out = true;
        pool->cells_put += (uint64_t)nj;
        pool->images_put += (uint64_t)ni - 1;
    }
    return i;
}

void s64_planes_flush(s64_plane_pool_t *pool) {
    int first = pool->put && pool->npending_cells >= S64_PUT_MIN ? flush_put(pool) : 0, cells = 0, next_pulse = 256;
    for (int i = first; i < pool->npending; i++) {
        const struct s64_cell_row *j = &pool->pending[i];
        s64_plane_t *p = j->p;
        int cy = j->cy;
        for (uint64_t c = j->cells; c; c &= c - 1) {
            if (pool->pulse && cells >= next_pulse) {
                pool->pulse();
                next_pulse = cells + 256;
            }
            int cx = s64_ctz64(c);
            uint64_t a[8], b[8];
            if (!(cx & 1) && (c >> cx & 2)) {
                /* Two neighbours, the first at an even column: decoded together, stored row by row (each row's 16 bytes
                 * one line in RAM), straight into RAM (store_cell). A cell kept (all 0 where 0 was) is not written. */
                bool ka = cell_kept(pool, p, cx, cy, decode_cell(pool, p, pool->pending_vram, cx, cy, a));
                bool kb = cell_kept(pool, p, cx + 1, cy, decode_cell(pool, p, pool->pending_vram, cx + 1, cy, b));
                if (!ka && !kb) {
                    uint8_t *row0 = p->texels + (cy * 8) * p->w + cx * 8;
                    for (int r = 0; r < 8; r++) {
                        s64_store8_ram(row0 + r * p->w, a[r]);
                        s64_store8_ram(row0 + r * p->w + 8, b[r]);
                    }
                } else if (!ka) {
                    store_cell(p, cx, cy, a);
                } else if (!kb) {
                    store_cell(p, cx + 1, cy, b);
                }
                c &= c - 1;
                cells += 2;
                continue;
            }
            if (!cell_kept(pool, p, cx, cy, decode_cell(pool, p, pool->pending_vram, cx, cy, a)))
                store_cell(p, cx, cy, a);
            cells++;
        }
    }
    pool->npending = 0;
    pool->npending_cells = 0;
}
