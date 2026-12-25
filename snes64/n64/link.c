/*
 * The console's USB link to the PC, for libdragon ROMs. See link.h for the protocol.
 *
 * On libdragon's usb.h, with only the commands the port needs.
 */
#include <libdragon.h>
#include <usb.h>
#include <string.h>
#include <stdio.h>
#include "link.h"

int gLinkCart;
volatile uint32_t gLinkBuild;

static const char *sName = "";
static char sOut[16384] __attribute__((aligned(16)));
static int sOutLen;
static char sLine[1600];
static const surface_t *sPicture;
static uint32_t sDumpBytes = 256;
static uint32_t sWriteFails;

static const char kHex[] = "0123456789ABCDEF";

static void queue_raw(const char *s, int n) {
    if (gLinkCart == CART_NONE) {
        return;
    }
    if (sOutLen + n > (int)sizeof(sOut)) {
        link_flush();
    }
    if (n > (int)sizeof(sOut)) {
        return;
    }
    memcpy(sOut + sOutLen, s, n);
    sOutLen += n;
}

/* sLine holds "@text" of length n: add "*HH\n" and queue it. */
static void finish_line(int n) {
    uint32_t sum = 0;
    for (int i = 0; i < n; i++) {
        sum += (uint8_t)sLine[i];
    }
    sLine[n++] = '*';
    sLine[n++] = kHex[(sum >> 4) & 15];
    sLine[n++] = kHex[sum & 15];
    sLine[n++] = '\n';
    queue_raw(sLine, n);
}

void link_vprintf(const char *fmt, va_list ap) {
    if (gLinkCart == CART_NONE) {
        return;
    }
    sLine[0] = '@';
    int n = vsnprintf(sLine + 1, sizeof(sLine) - 8, fmt, ap);
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof(sLine) - 9) {
        n = sizeof(sLine) - 9;
    }
    for (int i = 1; i <= n; i++) {          /* a line may not hold its own end, nor the PC's frame markers */
        if (sLine[i] == '\n' || sLine[i] == '\r' || sLine[i] == '*' || sLine[i] == 0) {
            sLine[i] = ' ';
        }
    }
    finish_line(n + 1);
}

void link_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    link_vprintf(fmt, ap);
    va_end(ap);
}

static void drain_input(void);

/*
 * Sending without waiting, on the SummerCart64. usb_write hands the cartridge the data and then waits until the PC has
 * read it, 100 ms at most: with nobody reading (the log stopped, no PC at all) that is one stall of 100 ms, more than
 * the sound holds, and the music cuts. link_service, which every loop calls each frame, must not wait either. The
 * cartridge needs no waiting for: it sends from its own memory. So the game's loop starts a transfer and goes on, and
 * the next one starts only once the cartridge has finished it. The data goes 4 MB past libdragon's own buffer (usb.c,
 * DEBUG_ADDRESS), which a packet from the PC may be written to meanwhile. The commands are usb.c's (usb_sc64_write).
 */
#define SC64_REGS 0x1FFF0000u
#define SC64_ASYNC_ADDR (0x10000000u + 0x04000000u - DEBUG_ADDRESS_SIZE / 2)
enum { SC64_CONFIG_SET = 'C', SC64_WRITE_STATUS = 'U', SC64_WRITE = 'M', SC64_ROM_WRITE_ENABLE = 1 };

/* One command of the cartridge's: false if it reports an error. (A few microseconds.) */
static bool sc64_cmd(int cmd, uint32_t a0, uint32_t a1, uint32_t *r0, uint32_t *r1) {
    io_write(SC64_REGS + 4, a0);
    io_write(SC64_REGS + 8, a1);
    io_write(SC64_REGS, (uint32_t)cmd);
    uint32_t sr;
    do
        sr = io_read(SC64_REGS);
    while (sr & 0x80000000u);
    if (r0)
        *r0 = io_read(SC64_REGS + 4);
    if (r1)
        *r1 = io_read(SC64_REGS + 8);
    return !(sr & 0x40000000u);
}

static bool sc64_sending(void) {
    uint32_t st = 0;
    return sc64_cmd(SC64_WRITE_STATUS, 0, 0, &st, NULL) && (st & 0x80000000u);
}

void link_send(void) {
    if (gLinkCart != CART_SC64) {
        link_flush();
        return;
    }
    if (sOutLen == 0)
        return;
    static uint32_t since;                  /* when the transfer now on its way was started */
    if (sc64_sending()) {
        if (TICKS_READ() - since > TICKS_FROM_MS(500)) {    /* nobody is reading: the lines are dropped */
            sWriteFails++;
            sOutLen = 0;
        }
        return;
    }
    since = TICKS_READ();
    uint32_t was = 0;
    data_cache_hit_writeback(sOut, (sOutLen + 15) & ~15);
    sc64_cmd(SC64_CONFIG_SET, SC64_ROM_WRITE_ENABLE, 1, NULL, &was);
    dma_write(sOut, SC64_ASYNC_ADDR, (sOutLen + 1) & ~1);
    sc64_cmd(SC64_CONFIG_SET, SC64_ROM_WRITE_ENABLE, was, NULL, NULL);
    if (!sc64_cmd(SC64_WRITE, SC64_ASYNC_ADDR, (uint32_t)DATATYPE_TEXT << 24 | (uint32_t)sOutLen, NULL, NULL))
        sWriteFails++;
    sOutLen = 0;
}

void link_flush(void) {
    if (gLinkCart == CART_NONE || sOutLen == 0) {
        sOutLen = 0;
        return;
    }
    if (gLinkCart == CART_SC64) {           /* a link_send still on its way: usb_write would refuse */
        uint32_t t0 = TICKS_READ();
        while (sc64_sending() && TICKS_READ() - t0 < TICKS_FROM_MS(100)) {}
    }
    /* usb_write refuses while unread data waits: take the PC's packets first (kept for link_service). */
    drain_input();
    if (usb_write(DATATYPE_TEXT, sOut, sOutLen) != 1) {
        sWriteFails++;                      /* nobody reading on the PC: the lines are dropped */
    }
    sOutLen = 0;
}

/* ---- commands from the PC ---- */

#define QUEUE_MAX 16
static struct { uint8_t letter; uint32_t arg; } sQueue[QUEUE_MAX];
static int sQueueHead, sQueueTail;

static void drain_input(void) {
    for (int guard = 0; guard < 8; guard++) {
        uint32_t header = usb_poll();
        if (header == 0) {
            return;
        }
        int size = USBHEADER_GETSIZE(header);
        uint8_t p[16] __attribute__((aligned(8)));
        if (size != 16) {
            usb_purge();                    /* not one of ours */
            continue;
        }
        usb_read(p, 16);
        uint32_t a = ((uint32_t)p[8] << 24) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 8) | p[11];
        uint32_t check = ((uint32_t)p[12] << 24) | ((uint32_t)p[13] << 16) | ((uint32_t)p[14] << 8) | p[15];
        if (memcmp(p, LINK_MAGIC, 4) != 0 || p[5] || p[6] || p[7] || check != ~a) {
            continue;
        }
        int next = (sQueueTail + 1) % QUEUE_MAX;
        if (next != sQueueHead) {
            sQueue[sQueueTail].letter = p[4];
            sQueue[sQueueTail].arg = a;
            sQueueTail = next;
        }
    }
}

static void send_picture(void) {
    const surface_t *s = sPicture;
    if (s == NULL || surface_get_format(s) != FMT_RGBA16 || s->width > 320) {
        link_printf("F none");
        link_flush();
        return;
    }
    /* The RDP wrote it behind the data cache's back: read it uncached, as the VI does. */
    const uint8_t *base = (const uint8_t *)UncachedAddr(s->buffer);
    link_printf("F begin %u %u", s->width, s->height);
    for (int y = 0; y < s->height; y++) {
        const uint16_t *row = (const uint16_t *)(base + y * s->stride);
        int n = sprintf(sLine, "@F %03d ", y);
        for (int x = 0; x < s->width; x++) {
            uint16_t v = row[x];
            sLine[n++] = kHex[(v >> 12) & 15];
            sLine[n++] = kHex[(v >> 8) & 15];
            sLine[n++] = kHex[(v >> 4) & 15];
            sLine[n++] = kHex[v & 15];
        }
        finish_line(n);
    }
    link_printf("F end");
    link_flush();
}

static void send_memory(uint32_t addr) {
    uint32_t seg = addr & 0xE0000000;
    if ((seg != 0x80000000 && seg != 0xA0000000) || (addr & 0x1FFFFFFF) >= 0x00800000) {
        link_printf("G refused %08lX (RDRAM only: 80000000-807FFFFF, A0000000-A07FFFFF)", (unsigned long)addr);
        link_flush();
        return;
    }
    uint32_t from = addr & ~31u;
    uint32_t to = (addr + sDumpBytes + 31) & ~31u;
    if (seg == 0x80000000) {
        data_cache_hit_writeback((void *)from, to - from);
    }
    for (uint32_t at = from; at < to && (at & 0x1FFFFFFF) < 0x00800000; at += 32) {
        const volatile uint32_t *w = (const volatile uint32_t *)((at & 0x1FFFFFFF) | 0xA0000000);
        link_printf("G %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", (unsigned long)at,
                    (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3],
                    (unsigned long)w[4], (unsigned long)w[5], (unsigned long)w[6], (unsigned long)w[7]);
    }
    link_printf("G end");
    link_flush();
}

int link_service(uint32_t *arg) {
    if (gLinkCart == CART_NONE) {
        return 0;
    }
    drain_input();
    while (sQueueHead != sQueueTail) {
        uint8_t letter = sQueue[sQueueHead].letter;
        uint32_t a = sQueue[sQueueHead].arg;
        sQueueHead = (sQueueHead + 1) % QUEUE_MAX;
        switch (letter) {
        case 'p':
            link_printf("P build=%lu %s fails=%lu", (unsigned long)gLinkBuild, sName, (unsigned long)sWriteFails);
            link_send();
            break;
        case 'N':
            sDumpBytes = (a == 0 || a > 0x100000) ? 256 : a;
            link_printf("N %lu", (unsigned long)sDumpBytes);
            link_send();
            break;
        case 'G':
            send_memory(a);
            break;
        case 'F':
            send_picture();
            break;
        case 'R':
            if (a == 0x4D454E55 && gLinkCart == CART_SC64) {     /* 'MENU' */
                link_printf("R menu");
                link_flush();
                link_to_menu();
            }
            link_printf("R refused %08lX (only 'MENU' on a SummerCart64)", (unsigned long)a);
            link_send();
            break;
        default:
            if (arg) {
                *arg = a;
            }
            link_send();
            return letter;
        }
    }
    link_send();
    return 0;
}

void link_set_picture(const surface_t *s) {
    sPicture = s;
}

void link_init(uint32_t build_stamp, const char *name) {
    gLinkBuild = build_stamp;
    sName = name ? name : "";
    gLinkCart = usb_initialize() ? usb_getcart() : CART_NONE;
    if (gLinkCart != CART_NONE) {
        /*
         * The first line can meet the cartridge still sending what the menu wrote before it started us ("@U up" lost
         * while later lines arrive). Retry it for up to half a second.
         */
        uint32_t fails = sWriteFails;
        for (int i = 0; i < 25; i++) {
            link_printf("U up build=%lu %s cart=%d try=%d", (unsigned long)build_stamp, sName, gLinkCart, i);
            link_flush();
            if (sWriteFails == fails) {
                break;
            }
            fails = sWriteFails;
            wait_ms(20);
        }
    }
}
