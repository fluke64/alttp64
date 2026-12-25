/*
 * The game's battery-backed RAM, kept in cartridge SRAM.
 *
 * A SNES game's save RAM (8 KB for A Link to the Past) goes into the cartridge's 32 KB SRAM
 * (N64_ROM_SAVETYPE = sram256k in the ROM header). Two 16 KB slots, each a 32-byte header and the
 * data; a write goes to the older slot with the next generation number, so a write cut short (power off mid-write)
 * leaves the previous save intact. Loading takes the newest slot whose header and CRC are good.
 *
 * Slot header (big-endian): "S64SAVE1", u32 generation, u32 data bytes, u32 data CRC-32, u32 header CRC-32 (of the
 * 20 bytes before it), 8 bytes zero.
 *
 * The port's own settings (save_extra_*, at most 64 bytes) go behind each slot's data, 12 KB into it, in the same way: two
 * copies, the older one written. The slots' data must end before them.
 *
 * SRAM is never written except by save_write and save_extra_write: libdragon's sram_detect() is not used, because it writes a test
 * pattern over the first word of the save.
 */
#ifndef SNES64_N64_SAVE_H
#define SNES64_N64_SAVE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define SAVE_EXTRA_AT (12 * 1024)       /* in each slot */
#define SAVE_MAX_BYTES (SAVE_EXTRA_AT - 32)

/* Read both slots. Returns true if a good save was found. bytes: the game's save size (at most SAVE_MAX_BYTES). */
bool save_init(size_t bytes);

/* The newest good save, copied to dst (bytes long). False: no save (dst untouched). */
bool save_read(void *dst);

/* Write src (bytes long) to the older slot, then read it back. Returns 0, or -1 if the read-back differs. */
int save_write(const void *src);

/* The settings, after save_init. Read: false if there are none (dst untouched). Write: 0, or -1 if the read-back differs. */
#define SAVE_EXTRA_MAX 64
bool save_extra_read(void *dst, size_t bytes);
int save_extra_write(const void *src, size_t bytes);

/* The generation of the newest good save, 0 if none. */
uint32_t save_generation(void);

#endif
