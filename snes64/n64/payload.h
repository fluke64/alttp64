/*
 * Game data appended to the engine ROM.
 *
 * The engine ROM is built without any game data. tools/append_payload.py appends an opaque blob after it, at a
 * 64 KB boundary, behind a 64-byte header (all fields big-endian):
 *
 *     0   "S64PAYLD"           magic
 *     8   u32 format           1
 *     12  u32 header_bytes     64
 *     16  u32 data_bytes       the blob's length
 *     20  u32 data_crc32       CRC-32 (zlib's) of the blob
 *     24  char kind[24]        what the blob is, NUL-padded ("zelda3-assets", "sm-rom", ...)
 *     48  u32 kind_version     the blob format's own version
 *     52  u32 header_crc32     CRC-32 of bytes 0-51
 *     56  8 bytes reserved     zero
 *     64  the blob, then zeros to a multiple of 8
 *
 * The reader finds where the engine ROM ends from libdragon's ROM table of contents (n64tool --toc, written by
 * n64.mk), and looks for the header at the first 64 KB boundary after it and the next 15. Looking only there keeps
 * it from finding a payload left in a flashcart's memory by an earlier, larger upload, except within that 1 MB.
 */
#ifndef SNES64_N64_PAYLOAD_H
#define SNES64_N64_PAYLOAD_H

#include <stdint.h>
#include <stdbool.h>

enum {
    PAYLOAD_OK = 0,
    PAYLOAD_NO_TOC,         /* the ROM has no libdragon table of contents */
    PAYLOAD_MISSING,        /* no payload header where one could be */
    PAYLOAD_WRONG_KIND,     /* a payload, but of another kind */
    PAYLOAD_BAD_CRC,        /* the blob read back does not match its CRC */
    PAYLOAD_NOT_DFS,        /* payload_mount: the blob is not a DragonFS image */
};

typedef struct {
    char kind[25];
    uint32_t kind_version;
    uint32_t bytes;         /* the blob's length */
    uint32_t crc32;
    uint32_t rom_addr;      /* PI address of the blob (0x10000000 + offset) */
    uint32_t engine_end;    /* where the engine ROM's last file ends, as the TOC says (ROM offset) */
} payload_info_t;

/* Look for a payload of the given kind (NULL: any). Fills *out and returns PAYLOAD_OK, or an error. */
int payload_find(const char *kind, payload_info_t *out);

/*
 * Copy the blob into dst (8-byte aligned, room for the length rounded up to 8) by PI DMA, and check its CRC if
 * verify. Returns PAYLOAD_OK or PAYLOAD_BAD_CRC.
 */
int payload_load(const payload_info_t *p, void *dst, bool verify);

/*
 * Mount the blob as libdragon's "rom:/" filesystem, read in place from the cartridge: the blob is a DragonFS image
 * (mkdfs). Files are then read with fopen("rom:/..."); nothing is loaded until a file is read. The blob's CRC is
 * not checked here (payload_load does that for a blob read whole). Returns PAYLOAD_OK or PAYLOAD_NOT_DFS.
 */
int payload_mount(const payload_info_t *p);

const char *payload_error(int code);

/* CRC-32 as zlib computes it; crc = 0 to start. */
uint32_t payload_crc32(uint32_t crc, const void *data, uint32_t len);

#endif
