/*
 * The console's USB link to the PC, for libdragon ROMs (snes64/n64/link.c).
 *
 * The protocol:
 *   - to the PC, lines "@<text>*HH\n", HH the low byte of the sum of every byte before '*', upper-case hex;
 *   - from the PC, 16-byte packets: four letters of magic (LINK_MAGIC),
 *     a command letter, three zero bytes, an argument (big-endian), the argument inverted.
 *
 * The transport is libdragon's usb.h, which knows the flashcarts that have USB.
 * With no such cartridge (ares, a plain cartridge) every call is a cheap no-op, and the program runs the same.
 *
 * The link's own commands, answered inside link_service():
 *   p            "@P build=<stamp> <name>"
 *   N n          the size of the next G dump, "@N n"
 *   G addr       memory, "@G AAAAAAAA w0 .. w7" per 32-byte line, then "@G end" (80..: cached view, the data cache
 *                written back first; A0..: uncached)
 *   F            the picture registered with link_set_picture(): "@F begin W H", "@F nnn <hex RGBA5551>", "@F end"
 *   R 'MENU'     SummerCart64: back to its menu without RESET ("@R menu" first)
 * Every other letter is handed to the program by link_service().
 */
#ifndef SNES64_N64_LINK_H
#define SNES64_N64_LINK_H

#include <stdint.h>
#include <stdarg.h>
#include <surface.h>

#ifndef LINK_MAGIC
#define LINK_MAGIC "al64"           /* the program on the PC sends the same */
#endif

/* The cartridge found at link_init(): 0 none, else libdragon's CART_* (3 = SummerCart64). */
extern int gLinkCart;
/* The build stamp, a word in RAM so that the PC can check a map against the running ROM. */
extern volatile uint32_t gLinkBuild;

void link_init(uint32_t build_stamp, const char *name);

/* Queue one line. Lines go out at link_flush() (or when the buffer fills). Never call between timing marks. */
void link_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void link_vprintf(const char *fmt, va_list ap);
void link_flush(void);
/* The same without waiting for the PC to read it: for a loop that must not stall (the SummerCart64; else link_flush).
 * While nobody reads, lines are dropped. */
void link_send(void);

/*
 * Read the PC's packets, answer the link's own commands, send what is queued. Returns the letter of a command
 * for the program (0 if none) and its argument in *arg. Call it once a frame, outside any timed stretch.
 */
int link_service(uint32_t *arg);

/* The picture command F sends this surface (16-bit only). NULL: F answers "@F none". */
void link_set_picture(const surface_t *s);

/* SummerCart64: to the menu, as R 'MENU' does. Never returns. */
void link_to_menu(void) __attribute__((noreturn));

#endif
