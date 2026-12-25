/*
 * Forced into every engine/ source on the console (platform/n64/Makefile, ENGINE_CFLAGS), so engine/ keeps upstream's
 * text: GCC applies an attribute given on an earlier declaration to the definition.
 *
 * g_ram (zelda_rtl.c), the game's 128 KB of SNES RAM, starts on an 8 KB boundary, so each of its offsets has a fixed
 * place in the VR4300's 8 KB direct-mapped data cache whatever the code's size. Placed where the link puts it, the
 * HDMA tables the game builds at $1B00 share cache lines with the PPU's registers (whose place the video RAM watch
 * fixes, snes64/n64/vramwatch.c) in some builds and not others: the PPU step 0.25-0.5 ms a frame slower when they meet.
 * With g_ram aligned, $1B00-$1CFF is cache index 0x1B00-0x1CFF, away from the registers' 0xA90-0xB90.
 */
extern unsigned char g_ram[131072] __attribute__((aligned(8192)));
