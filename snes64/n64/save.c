/* The game's save RAM in cartridge SRAM, two slots: see save.h. */
#include <libdragon.h>
#include <malloc.h>
#include <string.h>
#include "save.h"
#include "payload.h"

#define SLOT_BYTES (16 * 1024)
#define HEAD 32

static size_t sBytes;
static uint8_t *sSlot;                  /* one slot image (header + data), 16-byte aligned for PI DMA */
static uint8_t *sCheck;                 /* read-back */
static uint32_t sGen[2];                /* generation of each slot, 0 if not good */
static int sNewest = -1;

static void put32(uint8_t *p, uint32_t v) {
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static uint32_t get32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t slot_len(void) {
    return (HEAD + sBytes + 7) & ~7u;
}

/* Read slot k into buf; return its generation if header and data are good, else 0. */
static uint32_t read_slot(int k, uint8_t *buf) {
    sram_read(buf, k * SLOT_BYTES, slot_len());
    if (memcmp(buf, "S64SAVE1", 8) != 0 || payload_crc32(0, buf, 20) != get32(buf + 20) || get32(buf + 12) != sBytes ||
        payload_crc32(0, buf + HEAD, sBytes) != get32(buf + 16)) {
        return 0;
    }
    return get32(buf + 8);
}

bool save_init(size_t bytes) {
    assertf(bytes > 0 && bytes <= SAVE_MAX_BYTES, "save_init: %u bytes (at most %u)", (unsigned)bytes, SAVE_MAX_BYTES);
    sBytes = bytes;
    if (sSlot == NULL) {
        sSlot = memalign(16, SLOT_BYTES);
        sCheck = memalign(16, SLOT_BYTES);
    }
    sram_init();
    sGen[0] = read_slot(0, sCheck);
    sGen[1] = read_slot(1, sCheck);
    sNewest = sGen[0] == 0 && sGen[1] == 0 ? -1 : (sGen[1] > sGen[0] ? 1 : 0);
    return sNewest >= 0;
}

bool save_read(void *dst) {
    if (sNewest < 0) {
        return false;
    }
    if (read_slot(sNewest, sCheck) != sGen[sNewest]) {
        return false;                   /* changed under us: treat as no save */
    }
    memcpy(dst, sCheck + HEAD, sBytes);
    return true;
}

int save_write(const void *src) {
    int k = sNewest < 0 ? 0 : 1 - sNewest;
    uint32_t gen = (sNewest < 0 ? 0 : sGen[sNewest]) + 1;
    uint32_t len = slot_len();
    memset(sSlot, 0, len);
    memcpy(sSlot, "S64SAVE1", 8);
    put32(sSlot + 8, gen);
    put32(sSlot + 12, sBytes);
    put32(sSlot + 16, payload_crc32(0, src, sBytes));
    put32(sSlot + 20, payload_crc32(0, sSlot, 20));
    memcpy(sSlot + HEAD, src, sBytes);
    sram_write(sSlot, k * SLOT_BYTES, len);
    sram_read(sCheck, k * SLOT_BYTES, len);
    if (memcmp(sSlot, sCheck, len) != 0) {
        sGen[k] = 0;
        return -1;
    }
    sGen[k] = gen;
    sNewest = k;
    return 0;
}

/* The settings: "S64OPTS1", u32 generation, u32 bytes, u32 CRC-32 of the data, u32 CRC-32 of the 20 bytes before, the data. */
#define EXTRA_BYTES (24 + SAVE_EXTRA_MAX + 8)
static uint8_t sExtra[EXTRA_BYTES] __attribute__((aligned(16)));

static uint32_t extra_slot(int k, size_t bytes) {
    sram_read(sExtra, k * SLOT_BYTES + SAVE_EXTRA_AT, EXTRA_BYTES);
    if (memcmp(sExtra, "S64OPTS1", 8) != 0 || payload_crc32(0, sExtra, 20) != get32(sExtra + 20) || get32(sExtra + 12) != bytes ||
        payload_crc32(0, sExtra + 24, bytes) != get32(sExtra + 16)) {
        return 0;
    }
    return get32(sExtra + 8);
}

bool save_extra_read(void *dst, size_t bytes) {
    assertf(bytes <= SAVE_EXTRA_MAX, "save_extra_read: %u bytes", (unsigned)bytes);
    uint32_t a = extra_slot(0, bytes), b = extra_slot(1, bytes);
    if (a == 0 && b == 0) {
        return false;
    }
    if (a > b) {
        extra_slot(0, bytes);
    }
    memcpy(dst, sExtra + 24, bytes);
    return true;
}

int save_extra_write(const void *src, size_t bytes) {
    assertf(bytes <= SAVE_EXTRA_MAX, "save_extra_write: %u bytes", (unsigned)bytes);
    uint32_t a = extra_slot(0, bytes), b = extra_slot(1, bytes);
    int k = a <= b ? 0 : 1;
    memset(sExtra, 0, EXTRA_BYTES);
    memcpy(sExtra, "S64OPTS1", 8);
    put32(sExtra + 8, (a > b ? a : b) + 1);
    put32(sExtra + 12, bytes);
    put32(sExtra + 16, payload_crc32(0, src, bytes));
    put32(sExtra + 20, payload_crc32(0, sExtra, 20));
    memcpy(sExtra + 24, src, bytes);
    sram_write(sExtra, k * SLOT_BYTES + SAVE_EXTRA_AT, EXTRA_BYTES);
    return extra_slot(k, bytes) != 0 && memcmp(sExtra + 24, src, bytes) == 0 ? 0 : -1;
}

uint32_t save_generation(void) {
    return sNewest < 0 ? 0 : sGen[sNewest];
}
