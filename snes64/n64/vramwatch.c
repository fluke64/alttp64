/*
 * The write watch of vramwatch.h. The block lives in physical memory from malloc; the program sees it only through
 * a window in KUSEG (mapped through the TLB, which libdragon leaves unused), 4 KB pages, cacheable. A watched page's
 * TLB entry has its D ("dirty", meaning writable) bit clear until the page is written; the store raises a TLB
 * modification exception, which libdragon passes to the handler registered here. Returning from it resumes the store.
 *
 * Window and block are both 8 KB aligned, so a virtual and its physical address agree in the bits that index the
 * data cache (8 KB, direct-mapped): no aliasing, and nothing else uses the physical addresses.
 */
#include <libdragon.h>
#include <malloc.h>
#include <string.h>
#include "vramwatch.h"

#define WINDOW 0x40000000u      /* KUSEG: mapped */
#define MAX_PAGES 64            /* 32 TLB entries, two pages each */
#define LO_C_CACHED (3u << 3)
#define LO_D (1u << 2)
#define LO_V (1u << 1)
#define LO_G (1u << 0)

static int sPages;              /* pages in the window */
static int sWatchFirst, sWatchN;
static uint32_t sLo[MAX_PAGES]; /* EntryLo for each page, D bit as now */
static volatile uint32_t sDirty;
static volatile uint32_t sTraps;
static exception_handler_t sOld;
static uint8_t *sMem;          /* the window's memory at its KSEG0 address (vw_plain) */
bool vw_no_tlb;

/* Write the TLB entry holding pages 2e and 2e+1. Interrupts off, or inside the exception handler. */
static void write_entry(int e) {
    C0_WRITE_INDEX(e);
    C0_WRITE_PAGEMASK(0);
    C0_WRITE_ENTRYHI(WINDOW + e * 2 * VW_PAGE);
    C0_WRITE_ENTRYLO0(sLo[2 * e]);
    C0_WRITE_ENTRYLO1(2 * e + 1 < sPages ? sLo[2 * e + 1] : 0);
    C0_TLBWI();
}

static void on_exception(exception_t *e) {
    if (e->code == EXCEPTION_CODE_TLB_MODIFICATION) {
        uint32_t page = ((uint32_t)C0_BADVADDR() - WINDOW) / VW_PAGE;
        int w = (int)page - sWatchFirst;
        if (page < (uint32_t)sPages && w >= 0 && w < sWatchN) {
            sLo[page] |= LO_D;
            write_entry(page / 2);
            sDirty |= 1u << w;
            sTraps++;
            return;     /* the store runs again, now allowed */
        }
    }
    sOld(e);
}

void *vw_alloc(size_t size, size_t watch_offset, size_t watch_bytes) {
    assertf(sPages == 0, "vw_alloc: one block per program");
    /* The block starts `lead` bytes into the window so that the watched range starts on an 8 KB boundary. */
    size_t lead = (0x2000 - (watch_offset & 0x1FFF)) & 0x1FFF;
    size_t total = (lead + size + 0x1FFF) & ~(size_t)0x1FFF;
    assertf(total / VW_PAGE <= MAX_PAGES, "vw_alloc: %u bytes is more than the TLB maps", (unsigned)total);
    assertf(watch_bytes % VW_PAGE == 0 && watch_bytes / VW_PAGE <= 32, "vw_alloc: watch whole pages, at most 32");
    /* Not memalign: its free fragment in front of the block would take later small allocations, and move the sound
     * emulator's data to where it fights itself in the 8 KB data cache. One malloc 24 KB larger than the object, a
     * multiple of the cache's size, shifts every later allocation by that much: each lands on the same data cache index
     * as with an ordinary malloc of the object. The 8 KB aligned window fits inside: total < lead + size + 8 KB, and
     * the alignment wastes under 8 KB. */
    uint8_t *raw = malloc(size + 0x6000);
    assertf(raw, "vw_alloc: out of memory");
    uint8_t *mem = (uint8_t *)(((uintptr_t)raw + 0x1FFF) & ~(uintptr_t)0x1FFF);
    assertf(mem + total <= raw + size + 0x6000, "vw_alloc: the window does not fit");
    if (vw_no_tlb) {
        memset(mem + lead, 0, size);
        return mem + lead;      /* the same allocation, unwatched (vw_take: every page) */
    }
    data_cache_hit_writeback_invalidate(mem, total);   /* from here on only the window's addresses touch it */
    uint32_t phys = PhysicalAddr(mem);

    sPages = (int)(total / VW_PAGE);
    sWatchFirst = (int)((lead + watch_offset) / VW_PAGE);
    sWatchN = (int)(watch_bytes / VW_PAGE);
    for (int p = 0; p < sPages; p++) {
        bool watched = p >= sWatchFirst && p < sWatchFirst + sWatchN;
        sLo[p] = ((phys + p * VW_PAGE) >> 12) << 6 | LO_C_CACHED | LO_V | LO_G | (watched ? 0 : LO_D);
    }
    disable_interrupts();
    /* Every entry first gets an address in KSEG0, which the TLB never translates: no two entries may match one
     * address. Then the window's entries, wired so that no TLBWR could replace them. */
    for (int e = 0; e < 32; e++) {
        C0_WRITE_INDEX(e);
        C0_WRITE_PAGEMASK(0);
        C0_WRITE_ENTRYHI(0x80000000u + e * 2 * VW_PAGE);
        C0_WRITE_ENTRYLO0(0);
        C0_WRITE_ENTRYLO1(0);
        C0_TLBWI();
    }
    for (int e = 0; e < (sPages + 1) / 2; e++) {
        write_entry(e);
    }
    C0_WRITE_WIRED((sPages + 1) / 2);
    sOld = register_exception_handler(on_exception);
    enable_interrupts();

    void *block = (void *)(uintptr_t)(WINDOW + lead);
    sMem = mem;
    memset(block, 0, size);
    vw_take();                  /* the clearing above wrote every page */
    return block;
}

uint32_t vw_take(void) {
    if (sPages == 0) {
        return ~0u;             /* no watch: any page may have been written */
    }
    disable_interrupts();
    uint32_t m = sDirty;
    sDirty = 0;
    for (int w = 0; w < sWatchN; w++) {
        if (m >> w & 1) {
            int p = sWatchFirst + w;
            sLo[p] &= ~LO_D;
            write_entry(p / 2);
        }
    }
    enable_interrupts();
    return m;
}

uint32_t vw_traps(void) { return sTraps; }

void *vw_plain(void *watched) {
    uint32_t a = (uint32_t)(uintptr_t)watched;
    if (!sMem || a < WINDOW || a >= WINDOW + (uint32_t)sPages * VW_PAGE)
        return watched;
    return sMem + (a - WINDOW);
}
