/* Game data appended to the engine ROM: see payload.h. */
#include <libdragon.h>
#include <string.h>
#include "payload.h"

#define TOC_MAGIC 0x544F4330u           /* "TOC0" */
#define SLOT 0x10000u
#define SLOTS 16

static uint32_t sCrcTab[256];

uint32_t payload_crc32(uint32_t crc, const void *data, uint32_t len) {
    if (sCrcTab[1] == 0) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            sCrcTab[i] = c;
        }
    }
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc = sCrcTab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void rom_read(void *dst, uint32_t pi_addr, uint32_t len) {
    data_cache_hit_writeback_invalidate(dst, len);
    dma_read(dst, pi_addr, len);
}

/* Where the engine ROM's last file ends (ROM offset), from libdragon's TOC; 0 if there is none. */
static uint32_t engine_end(void) {
    uint32_t toc = 0;
    for (int i = 0; i < 1024; i++) {        /* as libdragon's rompak.c searches for it */
        if (io_read(0x10001000 + i * 16) == TOC_MAGIC) {
            toc = 0x10001000 + i * 16;
            break;
        }
    }
    if (toc == 0) {
        return 0;
    }
    uint8_t head[16] __attribute__((aligned(16)));
    rom_read(head, toc, 16);
    uint32_t entry_size = (head[12] << 8) | head[13];
    uint32_t entries = (head[14] << 8) | head[15];
    if (entry_size < 8 || entry_size > 1024 || entries > 1024) {
        return 0;
    }
    uint32_t end = toc - 0x10000000 + be32(head + 8);   /* the TOC itself */
    uint8_t e[16] __attribute__((aligned(16)));
    for (uint32_t i = 0; i < entries; i++) {
        rom_read(e, toc + 16 + i * entry_size, 16);
        uint32_t last = be32(e) + be32(e + 4);
        if (last > end) {
            end = last;
        }
    }
    return end;
}

int payload_find(const char *kind, payload_info_t *out) {
    memset(out, 0, sizeof(*out));
    uint32_t end = engine_end();
    if (end == 0) {
        return PAYLOAD_NO_TOC;
    }
    out->engine_end = end;
    uint32_t first = (end + SLOT - 1) & ~(SLOT - 1);
    uint8_t h[64] __attribute__((aligned(16)));
    bool other_kind = false;
    for (int i = 0; i < SLOTS; i++) {
        uint32_t at = 0x10000000 + first + i * SLOT;
        rom_read(h, at, 64);
        if (memcmp(h, "S64PAYLD", 8) != 0 || be32(h + 8) != 1 || be32(h + 12) != 64 ||
            payload_crc32(0, h, 52) != be32(h + 52)) {
            continue;
        }
        char k[25];
        memcpy(k, h + 24, 24);
        k[24] = 0;
        if (kind && strcmp(k, kind) != 0) {
            other_kind = true;
            continue;
        }
        memcpy(out->kind, k, sizeof(k));
        out->bytes = be32(h + 16);
        out->crc32 = be32(h + 20);
        out->kind_version = be32(h + 48);
        out->rom_addr = at + 64;
        return PAYLOAD_OK;
    }
    return other_kind ? PAYLOAD_WRONG_KIND : PAYLOAD_MISSING;
}

int payload_load(const payload_info_t *p, void *dst, bool verify) {
    assertf(((uint32_t)dst & 7) == 0, "payload_load: destination must be 8-byte aligned");
    uint32_t len = (p->bytes + 7) & ~7u;
    rom_read(dst, p->rom_addr, len);
    if (verify && payload_crc32(0, dst, p->bytes) != p->crc32) {
        return PAYLOAD_BAD_CRC;
    }
    return PAYLOAD_OK;
}

const char *payload_error(int code) {
    switch (code) {
    case PAYLOAD_OK: return "ok";
    case PAYLOAD_NO_TOC: return "the ROM has no table of contents";
    case PAYLOAD_MISSING: return "the game data is missing";
    case PAYLOAD_WRONG_KIND: return "the appended data is for something else";
    case PAYLOAD_BAD_CRC: return "the game data is damaged (CRC)";
    case PAYLOAD_NOT_DFS: return "the game data is not a DragonFS image";
    }
    return "?";
}

int payload_mount(const payload_info_t *p) {
    return dfs_init(p->rom_addr) == DFS_ESUCCESS ? PAYLOAD_OK : PAYLOAD_NOT_DFS;
}
