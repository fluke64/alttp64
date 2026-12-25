###############################################################################
#
# rsp_fade: the master brightness after drawing, exactly (snes64/n64/fade.h).
#
# The RDP draws a fade frame at brightness 15 and colour math runs as on any frame; this overlay then turns each
# band's 16-bit lines into the picture shown, at the band's level, as zelda3's reference computes it from a pixel's
# final 5-bit colour (snes64/render/fade.h, s64_fade_line, is the C reference this must match on every pixel):
#
#   per channel c (5 bits):  v = (c << 3) | (c >> 2)      the widening
#                            o = v * L / 15               8 bits
#   out, RGBA5551            o >> 3 a channel, bit 0 set (at level 15 the same colour)
#   out, 32-bit              0xRRGGBBFF, o a channel
#   either once or twice side by side ("4:3 SNES": the RDP's doubling is then not needed)
# in integer steps snes64/tests/fade_test.c proves equal for every channel value and level:
#   16-bit: v from the channel in place in one multiply (r: (p & 0xF800) * 264 >> 16, g: (p & 0x07C0) * 8448 >> 16,
#           b: (p & 0x003E) * 33 >> 3), then o >> 3 = (v * ceil(65536 L / 120)) >> 16, L = 0..15;
#   32-bit: v = (c * 33) >> 2, then o = (v * 4370 L) >> 16 for L = 0..14, v at 15.
#
# Command 0x0, BAND, 20 bytes:
#   w0  flags << 16 | lines                     flags: 1 32-bit output, 2 each pixel twice, 4 lines of 320 pixels (alone);
#                                               diagnostics: 8 no DMA, 16 no pixel work (for timing only)
#   w1  source RDRAM address (8-byte aligned): RGBA5551, 256 (or 320) pixels a line
#   w2  destination RDRAM address (8-byte aligned)
#   w3  source stride << 16 | destination stride (bytes, multiples of 8)
#   w4  level, 0-15
#
# Command 0x1, STATS, 4 bytes: w0 = RDRAM address (16-byte aligned) receives the saved state below, then it is
# cleared: RSP cycles in BAND (DP_CLOCK, 62.5 MHz), bands, lines.
#
# Lines go in halves of 128 (or 160) pixels (256 bytes in, 256 to 1024 bytes out), two buffers each way: the next half comes
# in and the last one goes out while this one is worked. The 32-bit words are put in pixel order by two merges and
# eight 4-byte stores (the vector unit has no lane interleave): with VCC = 0x55, vmrg(hi, lo.q0) holds pixels 0, 2,
# 4, 6 as whole words and vmrg(hi.q1, lo) pixels 1, 3, 5, 7.
#
###############################################################################

#include <rsp_queue.inc>

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand FadeCmd_Band,  20        # 0x0
    RSPQ_DefineCommand FadeCmd_Stats, 4         # 0x1
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
STATS:
STAT_CYCLES:  .long 0
STAT_BANDS:   .long 0
STAT_LINES:   .long 0
STAT_PAD:     .long 0
RSPQ_EndSavedState

    .balign 16
#ifndef PLANT
#define PLANT 0
#endif
# The 32-bit loops: 31, 33 (the widening), 0xF8, the level's multiplier (set per band), 0xFF, 1
#if PLANT == 2
VCONST:     .half 31, 32, 0xF8, 0, 0xFF, 1, 0, 0       /* planted: the widening's c >> 2 dropped */
#else
VCONST:     .half 31, 33, 0xF8, 0, 0xFF, 1, 0, 0
#endif
# The 16-bit loops: the channels' masks, their widening multipliers, the level's 5-bit multiplier (set per band), 1
#if PLANT == 2
VCONST16:   .half 0xF800, 0x07C0, 0x003E, 264, 8192, 33, 0, 1  /* planted: g's widening without c >> 2 */
#else
VCONST16:   .half 0xF800, 0x07C0, 0x003E, 264, 8448, 33, 0, 1
#endif
# Per level: 4370 L (32-bit; 15 not used) and ceil(65536 L / 120) (16-bit).
MULT8:      .half 0, 4370, 8740, 13110, 17480, 21850, 26220, 30590
            .half 34960, 39330, 43700, 48070, 52440, 56810, 61180, 0
MULT5:      .half 0, 547, 1093, 1639, 2185, 2731, 3277, 3823
            .half 4370, 4916, 5462, 6008, 6554, 7100, 7646, 8192
# The loop for each layout (32-bit, twice) and level (below 15, or 15), as IMEM offsets (the PC uses the low 12 bits).
# The 16-bit loops take level 15 as any other.
LOOPS:      .half FadeLoop_16 - _start, FadeLoop_32 - _start, FadeLoop_16x2 - _start, FadeLoop_32x2 - _start
            .half FadeLoop_16 - _start, FadeLoop_32_15 - _start, FadeLoop_16x2 - _start, FadeLoop_32x2_15 - _start

    .bss
    .balign 16
IN0:        .dcb.b 320
IN1:        .dcb.b 320
OUT0:       .dcb.b 1024
OUT1:       .dcb.b 1024

    .text

#define vk      $v29
#define K31     vk.e0
#define K33     vk.e1
#define KF8     vk.e2
#define KM      vk.e3
#define KFF     vk.e4
#define KONE    vk.e5
#define vk16    $v28
#define KMR     vk16.e0
#define KMG     vk16.e1
#define KMB     vk16.e2
#define KWR     vk16.e3
#define KWG     vk16.e4
#define KWB     vk16.e5
#define KM5     vk16.e6
#define KONE16  vk16.e7
#define insz    s1                          /* bytes in a half line, once the constants are loaded */
#define blocks  t4                          /* a half line in blocks of 32 pixels, for the 16-bit loops */

    ###########################################################################
    # FadeCmd_Band
    ###########################################################################
    .func FadeCmd_Band
FadeCmd_Band:
    #define chunks  k0
    #define loopfn  k1
    #define tstart  t5
    #define half    t6
    #define sstride t7
    #define dstride t8
    #define prevout t9
    #define incur   v0
    #define inoth   v1
    #define diag    s5
    #define outsz   s6
    #define outcur  s7
    #define outoth  fp
    mfc0 tstart, COP0_DP_CLOCK
    lw t4, CMD_ADDR(16, 20)                 # level
    andi chunks, a0, 0xFFFF
    srl t0, a0, 16
    andi t1, t0, 3                          # 1 32-bit, 2 twice
    andi diag, t0, 0x18
    srl sstride, a3, 16
    andi dstride, a3, 0xFFFF
    li outsz, 256                           # bytes out a half line: 256 << (32-bit) << (twice)
    andi t2, t1, 1
    sllv outsz, outsz, t2
    srl t2, t1, 1
    sllv outsz, outsz, t2
    sltiu t2, t4, 15                        # level 15: its own loops (no multiply)
    xori t2, 1
    sll t2, 2
    or t1, t2
    sll t1, 1
    lhu loopfn, %lo(LOOPS)(t1)

    li s1, %lo(VCONST)
    lqv vk, 0, s1
    lqv vk16, 0x10, s1                      # VCONST16 follows VCONST
    sll t1, t4, 1
#if PLANT == 1
    addiu t1, 2                             /* planted: the next level's multipliers (one unit off is still exact) */
#endif
    lhu t0, %lo(MULT8)(t1)                  # the level's multipliers
    lhu t2, %lo(MULT5)(t1)
    mtc2 t0, KM
    mtc2 t2, KM5
    li insz, 256
    srl t0, a0, 16
    andi t0, 4                              # 320 pixels a line, 16-bit and once
    beqz t0, 1f
    li blocks, 4
    li insz, 320
    li blocks, 5
    li outsz, 320
1:  li t0, 0x55                             # lanes 0, 2, 4, 6: the merges' first source
    ctc2 t0, COP2_CTRL_VCC

    sll chunks, 1                           # half lines
#if PLANT == 5
    addiu chunks, -2                        /* planted: the band's last line skipped */
#endif
    blez chunks, BandDone
    li prevout, 0
    li incur, %lo(IN0)
    li inoth, %lo(IN1)
    li outcur, %lo(OUT0)
    li outoth, %lo(OUT1)
    li half, 0
    andi t0, diag, 8
    bnez t0, ChunkLoop
    move s0, a1                             # the first half line in
    move s4, incur
    jal DMAInAsync
    addiu t0, insz, -1                      # DMA_SIZE(insz, 1)

ChunkLoop:
    andi t0, diag, 8
    bnez t0, 2f
    nop
    jal DMAWaitIdle                         # this half is in, the last one is out
    nop
    beqz prevout, 1f
    move s0, prevout                        # the last half's result out of the other buffer
    move s4, outoth
    jal DMAOutAsync
    addiu t0, outsz, -1                     # DMA_SIZE(outsz, 1)
1:  ble chunks, 1, 2f
    move s4, inoth                          # the next half in, behind it
    bnez half, 3f
    addu s0, a1, insz                       # the line's second half
    b 4f
    nop
3:  addu s0, a1, sstride                    # the next line's first half
4:  jal DMAInAsync
    addiu t0, insz, -1
2:  andi t0, diag, 16
    bnez t0, 5f
    move s2, incur
    move s3, outcur
    jalr loopfn                             # 128 (or 160) pixels: each loop sets its own count
    nop
5:  move prevout, a2                        # where this half goes
    beqz half, 6f
    nop
    addu prevout, outsz
    addu a1, sstride                        # the next line
    addu a2, dstride
6:  xori half, 1
    move t0, incur
    move incur, inoth
    move inoth, t0
    move t0, outcur
    move outcur, outoth
    move outoth, t0
    addiu chunks, -1
    bgtz chunks, ChunkLoop
    nop

    andi t0, diag, 8
    bnez t0, BandDone
    move s0, prevout                        # the last half out
    move s4, outoth
    jal DMAOut
    addiu t0, outsz, -1

BandDone:
    mfc0 t0, COP0_DP_CLOCK
    subu t0, tstart
    li t1, 0xFFFFFF
    and t0, t1
    lw t1, %lo(STAT_CYCLES)
    addu t1, t0
    sw t1, %lo(STAT_CYCLES)
    lw t1, %lo(STAT_BANDS)
    addi t1, 1
    sw t1, %lo(STAT_BANDS)
    lw t1, %lo(STAT_LINES)
    andi t0, a0, 0xFFFF
    addu t1, t0
    j RSPQ_Loop
    sw t1, %lo(STAT_LINES)
    #undef chunks
    #undef loopfn
    #undef tstart
    #undef half
    #undef sstride
    #undef dstride
    #undef prevout
    #undef incur
    #undef inoth
    #undef diag
    #undef outsz
    #undef outcur
    #undef outoth
    .endfunc

    ###########################################################################
    # FadeCmd_Stats
    ###########################################################################
    .func FadeCmd_Stats
FadeCmd_Stats:
    move s0, a0
    li s4, %lo(STATS)
    jal DMAOut
    li t0, DMA_SIZE(16, 1)
    sw zero, %lo(STAT_CYCLES)
    sw zero, %lo(STAT_BANDS)
    j RSPQ_Loop
    sw zero, %lo(STAT_LINES)
    .endfunc

    ###########################################################################
    # The pixel loops: t3 pairs of 8-pixel vectors (A, B) from s2, the result to s3. Two vectors at once, to cover
    # the vector unit's latency.
    ###########################################################################
#define pA $v01
#define pB $v02
#define rA $v03
#define rB $v04
#define gA $v05
#define gB $v06
#define bA $v07
#define bB $v08
#define xA $v09
#define xB $v10
#define yA $v11
#define yB $v12

# Channels of pA/pB, widened and (scale) at the level: rA..bB = o, 8 bits.
.macro FADE_CHANNELS scale
    vsrl8 rA, pA, 11                        # r
    vsrl8 rB, pB, 11
    vsrl gA, pA, 6
    vsrl gB, pB, 6
    vsrl bA, pA, 1
    vsrl bB, pB, 1
    vand gA, gA, K31                        # g
    vand gB, gB, K31
    vand bA, bA, K31                        # b
    vand bB, bB, K31
  #if PLANT == 3
    vor xA, vzero, rA                       /* planted: channels swapped */
    vor rA, vzero, bA
    vor bA, vzero, xA
  #endif
    vmudn rA, rA, K33                       # c * 33
    vmudn rB, rB, K33
    vmudn gA, gA, K33
    vmudn gB, gB, K33
    vmudn bA, bA, K33
    vmudn bB, bB, K33
    vsrl rA, rA, 2                          # v = (c * 33) >> 2
    vsrl rB, rB, 2
    vsrl gA, gA, 2
    vsrl gB, gB, 2
    vsrl bA, bA, 2
    vsrl bB, bB, 2
  .if \scale
    vmudl rA, rA, KM                        # o = (v * M) >> 16
    vmudl rB, rB, KM
    vmudl gA, gA, KM
    vmudl gB, gB, KM
    vmudl bA, bA, KM
    vmudl bB, bB, KM
  .endif
.endm

# 32-bit words: xA = pixels 0 2 4 6 of A, yA = pixels 1 3 5 7 (VCC = 0x55); the same for B.
.macro FADE_PACK32
    vsll8 rA, rA, 8
    vsll8 rB, rB, 8
    vsll8 bA, bA, 8
    vsll8 bB, bB, 8
    vor rA, rA, gA                          # hi: r << 8 | g
    vor rB, rB, gB
    vor bA, bA, KFF                         # lo: b << 8 | 0xFF
    vor bB, bB, KFF
    vor yA, vzero, rA.q1
    vor yB, vzero, rB.q1
    vmrg xA, rA, bA.q0
    vmrg xB, rB, bB.q0
    vmrg yA, yA, bA
    vmrg yB, yB, bB
.endm

# 32-bit words of xA (pixels 0 2 4 6) and yA (1 3 5 7) to s3 + off: each once (32 bytes) or twice (64 bytes).
.macro FADE_STORE_WORDS x, y, off, twice
  .if \twice
  #if PLANT == 4
    slv \y\().e0, \off + 0x00, s3           /* planted: the doubling's halves swapped */
    slv \x\().e0, \off + 0x04, s3
  #else
    slv \x\().e0, \off + 0x00, s3
    slv \x\().e0, \off + 0x04, s3
  #endif
    slv \y\().e0, \off + 0x08, s3
    slv \y\().e0, \off + 0x0C, s3
    slv \x\().e2, \off + 0x10, s3
    slv \x\().e2, \off + 0x14, s3
    slv \y\().e2, \off + 0x18, s3
    slv \y\().e2, \off + 0x1C, s3
    slv \x\().e4, \off + 0x20, s3
    slv \x\().e4, \off + 0x24, s3
    slv \y\().e4, \off + 0x28, s3
    slv \y\().e4, \off + 0x2C, s3
    slv \x\().e6, \off + 0x30, s3
    slv \x\().e6, \off + 0x34, s3
    slv \y\().e6, \off + 0x38, s3
    slv \y\().e6, \off + 0x3C, s3
  .else
    slv \x\().e0, \off + 0x00, s3
    slv \y\().e0, \off + 0x04, s3
    slv \x\().e2, \off + 0x08, s3
    slv \y\().e2, \off + 0x0C, s3
    slv \x\().e4, \off + 0x10, s3
    slv \y\().e4, \off + 0x14, s3
    slv \x\().e6, \off + 0x18, s3
    slv \y\().e6, \off + 0x1C, s3
  .endif
.endm

# A 32-bit loop: twice (each pixel twice), scale (a level below 15); pairs of 8 pixels.
.macro FADE_LOOP32 twice, scale
    li t3, 8
1:
    lqv pA, 0x00, s2
    lqv pB, 0x10, s2
    FADE_CHANNELS \scale
    FADE_PACK32
    FADE_STORE_WORDS xA, yA, 0, \twice
    FADE_STORE_WORDS xB, yB, (32 << \twice), \twice
    addiu s3, (64 << \twice)
    addiu t3, -1
    bgtz t3, 1b
    addiu s2, 0x20
    jr ra
    nop
.endm

# The 16-bit loops: four vectors of 8 pixels at a time (P0-P3), each step for all four, so that a result is used
# three instructions after it is made at the soonest.
#define P0 $v01
#define P1 $v02
#define P2 $v03
#define P3 $v04
#define R0 $v05
#define R1 $v06
#define R2 $v07
#define R3 $v08
#define G0 $v09
#define G1 $v10
#define G2 $v11
#define G3 $v12
#define B0 $v13
#define B1 $v14
#define B2 $v15
#define B3 $v16
#define X0 $v17
#define X1 $v18
#define X2 $v19
#define X3 $v20
#define Y0 $v21
#define Y1 $v22
#define Y2 $v23
#define Y3 $v24
#define P4 P0, P1, P2, P3
#define R4 R0, R1, R2, R3
#define G4 G0, G1, G2, G3
#define B4 B0, B1, B2, B3

.macro OP4 op, d0, d1, d2, d3, s0, s1, s2, s3, t
    \op \d0, \s0, \t
    \op \d1, \s1, \t
    \op \d2, \s2, \t
    \op \d3, \s3, \t
.endm
.macro OP4V op, d0, d1, d2, d3, s0, s1, s2, s3, t0, t1, t2, t3
    \op \d0, \s0, \t0
    \op \d1, \s1, \t1
    \op \d2, \s2, \t2
    \op \d3, \s3, \t3
.endm

.macro FADE_LOOP16 twice
    move t3, blocks                         # x 32 pixels
1:
    lqv P0, 0x00, s2
    lqv P1, 0x10, s2
    lqv P2, 0x20, s2
    lqv P3, 0x30, s2
    OP4 vand, R4, P4, KMR                   # r << 11
    OP4 vand, G4, P4, KMG                   # g << 6
    OP4 vand, B4, P4, KMB                   # b << 1
    OP4 vmudl, R4, R4, KWR                  # v
    OP4 vmudl, G4, G4, KWG
    OP4 vmudn, B4, B4, KWB
    OP4 vsrl, B4, B4, 3
    OP4 vmudl, R4, R4, KM5                  # o >> 3
    OP4 vmudl, G4, G4, KM5
    OP4 vmudl, B4, B4, KM5
  #if PLANT == 3
    vor X0, vzero, R0                       /* planted: channels swapped */
    vor R0, vzero, B0
    vor B0, vzero, X0
  #endif
    OP4 vsll8, R4, R4, 11
    OP4 vsll, G4, G4, 6
    OP4 vsll, B4, B4, 1
    OP4V vor, R4, R4, G4
    OP4 vor, B4, B4, KONE16
    OP4V vor, R4, R4, B4
  .if \twice
  #if PLANT == 4
    vor X0, vzero, R0.q1                    /* planted: the doubling's halves swapped */
    vor Y0, vzero, R0.q0
  #else
    vor X0, vzero, R0.q0                    # pixels 0 0 2 2 4 4 6 6: words 0 2 4 6 of the output
    vor Y0, vzero, R0.q1                    # pixels 1 1 3 3 5 5 7 7
  #endif
    vor X1, vzero, R1.q0
    vor Y1, vzero, R1.q1
    vor X2, vzero, R2.q0
    vor Y2, vzero, R2.q1
    vor X3, vzero, R3.q0
    vor Y3, vzero, R3.q1
    FADE_STORE_WORDS X0, Y0, 0x00, 0
    FADE_STORE_WORDS X1, Y1, 0x20, 0
    FADE_STORE_WORDS X2, Y2, 0x40, 0
    FADE_STORE_WORDS X3, Y3, 0x60, 0
    addiu s3, 0x80
  .else
    sqv R0, 0x00, s3
    sqv R1, 0x10, s3
    sqv R2, 0x20, s3
    sqv R3, 0x30, s3
    addiu s3, 0x40
  .endif
    addiu t3, -1
    bgtz t3, 1b
    addiu s2, 0x40
    jr ra
    nop
.endm

    .func FadeLoop_16
FadeLoop_16:
    FADE_LOOP16 0
    .endfunc
    .func FadeLoop_16x2
FadeLoop_16x2:
    FADE_LOOP16 1
    .endfunc
    .func FadeLoop_32
FadeLoop_32:
    FADE_LOOP32 0, 1
    .endfunc
    .func FadeLoop_32x2
FadeLoop_32x2:
    FADE_LOOP32 1, 1
    .endfunc
    .func FadeLoop_32_15
FadeLoop_32_15:
    FADE_LOOP32 0, 0
    .endfunc
    .func FadeLoop_32x2_15
FadeLoop_32x2_15:
    FADE_LOOP32 1, 0
    .endfunc
