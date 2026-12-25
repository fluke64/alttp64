/* The PPU step's line loop and every function it calls per line, side by side at the start of .text, after the entry
 * point (about 5.5 KB):
 * in the VR4300's 16 KB direct-mapped instruction cache none of them can then evict another. Linked by address
 * alone, ppu_write shared cache lines with the HDMA's line code (SimpleHdma_DoLine, zelda_ppu_write,
 * ZeldaDrawPpuFrame's loop), and each register write evicted its caller.
 * Passed to the linker as --section-ordering-file (platform/n64/Makefile); the functions are in their own sections
 * by -ffunction-sections. */
.text : {
    *(.boot)        /* first, as libdragon's n64.ld has it: the entry point stays at 0x80000400 */
    . = ALIGN(16);
    *(.text.ZeldaDrawPpuFrame)
    *(.text.SimpleHdma_DoLine)
    *(.text.zelda_ppu_write)
    *(.text.__wrap_ppu_write)
    *(.text.ppu_write)
    *(.text.__wrap_ppu_runLine)
    *(.text.ZeldaCaptureLine)
    *(.text.ZeldaCaptureLineM7)
    *(.text.ZeldaCaptureLineWindows)
    *(.text.SimpleHdma_GetPtr)
    /* The builder's layer lines and the library copies its mosaic loop calls for every line: linked by
     * address, emit_screen can come to share every cache line of memcpy and memset, and mosaic frames then build
     * 2.5 times slower on the console. */
    . = ALIGN(16);
    *(.text.emit_screen)
    *libc_a-memcpy.o(.text)
    *libc_a-memset.o(.text)
}
