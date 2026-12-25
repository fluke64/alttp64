/* The sound output: see sndout.h. The hardware (AI) holds two blocks, one playing and one waiting, and interrupts when it goes
 * on to the next: then the finished one is freed and another handed over. */
#include <libdragon.h>
#include <string.h>
#include "sndout.h"

#define AI_ADDR (*(volatile uint32_t *)0xA4500000)
#define AI_LEN (*(volatile uint32_t *)0xA4500004)
#define AI_CONTROL (*(volatile uint32_t *)0xA4500008)
#define AI_STATUS (*(volatile uint32_t *)0xA450000C)
#define AI_DACRATE (*(volatile uint32_t *)0xA4500010)
#define AI_BITRATE (*(volatile uint32_t *)0xA4500014)
#define AI_FULL (1u << 31)
#define AI_BUSY (1u << 30)

/* A block's stride: its samples, and room to move its start by (so_init). */
enum { STRIDE = SO_BLOCK * 4 + 32 };
_Static_assert(STRIDE % 16 == 0, "whole cache lines");
static uint8_t sRing[SO_BLOCKS][STRIDE] __attribute__((aligned(16)));
static uint8_t *sBlock[SO_BLOCKS];
static int sLen[SO_BLOCKS];                     /* samples */
/* Counted up, never wrapped: blocks played, handed to the hardware, queued. */
static volatile uint32_t sDone, sGiven, sQueued;
static volatile int sTotal;                     /* the samples of the blocks sDone to sQueued */
static int sRate;

uint32_t so_blinks;

bool so_idle(void) {
    if (AI_STATUS & AI_BUSY)
        return false;
    uint32_t t0 = TICKS_READ();
    while (TICKS_READ() - t0 < TICKS_FROM_US(4)) {
        if (AI_STATUS & AI_BUSY) {
            so_blinks++;
            return false;
        }
    }
    return true;
}

/* Interrupts off: the finished blocks freed, the next ones handed over. */
static void feed(void) {
    uint32_t held = AI_STATUS & AI_FULL ? 2 : sGiven == sDone || so_idle() ? 0 : 1;
    while (sGiven - sDone > held) {
        sTotal -= sLen[sDone % SO_BLOCKS];
        sDone++;
    }
    while (sGiven != sQueued && sGiven - sDone < 2) {
        int i = sGiven % SO_BLOCKS;
        AI_ADDR = PhysicalAddr(sBlock[i]);
        MEMORY_BARRIER();
        AI_LEN = (uint32_t)sLen[i] * 4;
        MEMORY_BARRIER();
        AI_CONTROL = 1;
        sGiven++;
    }
}

static void on_ai(void) {
    feed();
}

void so_init(int hz) {
    int tv = get_tv_type();
    int clock = tv == TV_PAL ? 49656530 : tv == TV_MPAL ? 48628316 : 48681818;     /* the video clock, as libdragon has it */
    int div = (2 * clock / hz + 1) / 2;
    assertf(div >= 132 && div <= 1 << 14, "sndout: %d Hz", hz);
    sRate = 2 * clock / (2 * clock / hz + 1);
    int bits = div / 66;
    for (int i = 0; i < SO_BLOCKS; i++) {
        /* The hardware's DMA goes wrong at a block after one that ends on a multiple of 8 KB: such a block starts 32 bytes on. */
        sBlock[i] = sRing[i];
        for (int n = SO_BLOCK - 4; n <= SO_BLOCK; n += 2)
            if (((uint32_t)(sRing[i] + n * 4) & 0x1FFF) == 0)
                sBlock[i] = sRing[i] + 32;
    }
    AI_DACRATE = (uint32_t)div - 1;
    AI_BITRATE = (uint32_t)(bits > 16 ? 16 : bits) - 1;
    register_AI_handler(on_ai);
    set_AI_interrupt(1);
}

int so_rate(void) {
    return sRate;
}

int16_t *so_begin(void) {
    uint64_t t0 = get_ticks();
    while (sQueued - sDone >= SO_BLOCKS) {
        disable_interrupts();
        feed();
        enable_interrupts();
        assertf(get_ticks() - t0 < TICKS_FROM_MS(500), "sndout: the hardware stopped (status %08lx)", (unsigned long)AI_STATUS);
    }
    return (int16_t *)sBlock[sQueued % SO_BLOCKS];
}

void so_end(int n) {
    int i = sQueued % SO_BLOCKS;
    assertf(n > 0 && n <= SO_BLOCK && (n & 1) == 0, "sndout: %d samples", n);
    assertf(((uint32_t)(sBlock[i] + n * 4) & 0x1FFF) != 0, "sndout: %d samples end on 8 KB", n);
    data_cache_hit_writeback_invalidate(sBlock[i], (unsigned long)n * 4);
    disable_interrupts();
    sLen[i] = n;
    sTotal += n;
    sQueued++;
    feed();
    enable_interrupts();
}

void so_silence(int n) {
    for (; n > 0; n -= 534) {
        memset(so_begin(), 0, 534 * 4);
        so_end(534);
    }
}

int so_level(void) {
    disable_interrupts();
    feed();
    int level = sTotal;
    if (sGiven != sDone) {
        int len = sLen[sDone % SO_BLOCKS], left = (int)(AI_LEN & 0x3FFFF) / 4;
        level -= left < len ? len - left : 0;
    }
    enable_interrupts();
    return level;
}
