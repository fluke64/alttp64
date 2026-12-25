/*
 * A write watch on a block of memory, by page, through the CPU's TLB: which 4 KB pages of it were written since the
 * last look, with no change to the code that writes them. The renderer uses it so that only the pages of video RAM
 * the game wrote are compared with its copy (snes64/render/plane.c), instead of all 64 KB every frame.
 *
 * vw_alloc places a block of `size` bytes in a TLB-mapped window and returns its (virtual) address; the bytes
 * [watch_offset, watch_offset + watch_bytes) are watched, watch_offset + the address being page aligned. The first
 * store into a watched page traps (TLB modification), marks the page and makes it writable, and the store then runs
 * again. vw_take returns the pages written since its last call (bit i: page i of the watched range) and protects them
 * again (with no block allocated, it returns every bit set). Every access to the block must go through the returned
 * address. One block per program.
 */
#ifndef SNES64_N64_VRAMWATCH_H
#define SNES64_N64_VRAMWATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VW_PAGE 4096

void *vw_alloc(size_t size, size_t watch_offset, size_t watch_bytes);
uint32_t vw_take(void);
uint32_t vw_traps(void);        /* how many stores have trapped so far */
/* The same memory, unwatched: a store through it marks no page. Its KSEG0 address, which indexes the 8 KB data cache
 * as the window's does (both 8 KB aligned), so the two views share their cache lines. Anything outside the window
 * (or with no block) is returned as it is. */
void *vw_plain(void *watched);
/* Test: vw_alloc makes the same allocation but maps and watches nothing (timing the watch against its layout). */
extern bool vw_no_tlb;

#endif
