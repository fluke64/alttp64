/* The planes' cells written by the RSP (cells.h): the CPU side of rsp_cells.S. */
#include <libdragon.h>
#include "cells.h"

DEFINE_RSP_UCODE(rsp_cells);

#define CMD_PUT 0x0

static uint32_t sOvl;
static rspq_syncpoint_t sLast;

void cells_init(void) {
    if (sOvl == 0)
        sOvl = rspq_overlay_register(&rsp_cells);
}

void cells_put(const uint32_t *jobs, int n, const uint64_t *images, uint8_t *slab) {
    assertf(sOvl != 0, "cells_init() first");
    assertf(n > 0 && n < 65536 && (((uintptr_t)jobs | (uintptr_t)images | (uintptr_t)slab) & 7) == 0, "cells: bad put");
    rspq_write(sOvl, CMD_PUT, (uint32_t)n, PhysicalAddr(jobs), PhysicalAddr(images), PhysicalAddr(slab));
    sLast = rspq_syncpoint_new();
    rspq_flush();                                   /* started now: the frame's drawing is queued a millisecond later */
}

void cells_wait(void) {
    rspq_syncpoint_wait(sLast);
}
