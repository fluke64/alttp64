/*
 * The PC rasteriser: executes a draw list (snes64/render/drawlist.h) the way the console's RDP and RSP do it, into a
 * picture (256 wide, or the wide view's) of 0x00RRGGBB pixels, as zelda3's reference writes them, so the two can be
 * compared.
 *
 * What each op does here is what the console was measured to do exactly: opaque copies of texels through the palette,
 * the colour-math rule, then the brightness. Rows that no BRIGHTNESS op covers come out black, as forced blank does.
 */
#ifndef SNES64_HOST_RASTER_H
#define SNES64_HOST_RASTER_H

#include <stdint.h>
#include "../render/drawlist.h"

/* The list's samples (s64_sample_t) made, as the console's RDP makes them at the head of the list. s64_raster does it too;
 * for a frame that is built and not drawn, whose images a later frame may draw from again. */
void s64_raster_samples(const s64_drawlist_t *dl);

/* out: width x lines pixels. cgram: the frame's palette (0x100 BGR555 words). */
void s64_raster(const s64_drawlist_t *dl, const uint16_t *cgram, int width, int lines, uint32_t *out);

#endif
