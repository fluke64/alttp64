/*
 * Decoded cells written into the retained planes by the RSP (rsp/rsp_cells.S): the machine's side of s64_planes_put_by
 * (snes64/render/plane.h). The jobs run in the RSP queue's order: after the frame before's drawing and before the lists
 * queued next, which read them.
 */
#ifndef SNES64_N64_CELLS_H
#define SNES64_N64_CELLS_H

#include <stdint.h>

void cells_init(void);
/* n jobs (S64_PUT_JOBS in plane.h), their images and the slab; everything written back by the caller. */
void cells_put(const uint32_t *jobs, int n, const uint64_t *images, uint8_t *slab);
/* Until the last cells_put is in RAM. */
void cells_wait(void);

#endif
