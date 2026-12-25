###############################################################################
#
# rsp_cmath: SNES colour math on the RSP, exactly (snes64/n64/cmath.h).
#
# The RDP cannot add two layers exactly once a channel sum passes 46, and the SNES
# clamps at 31 for any sum up to 62. This overlay does the math in software, a band of lines at a time:
#
#   main  (in and out, RGBA5551): the main screen as the RDP drew it. Bit 0 says whether colour math applies to
#         the layer that owns the pixel (bit 0 = 1, or bit 0 = 0 with CMATH_INVERT).
#   sub   (in, RGBA5551): the sub screen, or the fixed colour where it is the backdrop. Bit 0 = 1 for a pixel of
#         a sub-screen layer (the half rule applies), 0 for the fixed colour (no halving).
#   window: up to five regions [e_i, e_i+1) of the line, e_0 = 0, e_5 its end, each with two bits:
#         CLIP (the main colour becomes black, math still applies) and PREVENT (no math).
#
# Per pixel, as snes/ppu.c's whole-line renderer does it:
#   m = CLIP ? 0 : main;  math = flag && !PREVENT
#   out = math ? op(m, sub) : m, per 5-bit channel, op one of
#         add       min(m + s, 31)                 sub       max(m - s, 0)
#         add half  sub layer ? (m + s) >> 1 : min(m + s, 31)
#         sub half  sub layer ? max(m - s, 0) >> 1 : max(m - s, 0)
# Bit 0 of the output is not defined (the video interface ignores it with its filters off).
#
# Command 0x0, BAND, 24 bytes:
#   w0  flags << 16 | lines                     flags: 1 subtract, 2 half, 4 invert the main flag bit;
#                                               diagnostics: 8 no DMA, 16 no pixel work (for timing only)
#   w1  main RDRAM address (8-byte aligned)     w2  sub RDRAM address (8-byte aligned)
#   w3  main stride << 16 | sub stride (bytes, multiples of 8)
#   w4  e1 | e2 << 9 | e3 << 18                 w5  e4 | region bits << 16 (2 bits a region, region 0 lowest)
#                                                   | 1 << 31: lines of 320 pixels (else 256)
#
# Command 0x1, STATS, 4 bytes: w0 = RDRAM address (16-byte aligned) receives the saved state below, then it is
# cleared: RSP cycles in BAND (DP_CLOCK, 62.5 MHz), bands, lines, window masks built.
#
# rsp_cmathf.S is this file with CMATH_FADE set, an overlay of its own: the same, and in the same pass the master brightness
# (rsp_fade.S's result to the bit) at a level of 0-14, w4's bits 27-30. No inverted flag there. Per channel the fade is
# (c * M) >> 16 with one M a level, found by trying them all (cmath_spike.c checks every pair of colours at every level).
#
###############################################################################

#include <rsp_queue.inc>

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand CMathCmd_Band,  24       # 0x0
    RSPQ_DefineCommand CMathCmd_Stats, 4        # 0x1
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
STATS:
STAT_CYCLES:  .long 0
STAT_BANDS:   .long 0
STAT_LINES:   .long 0
STAT_MASKS:   .long 0
RSPQ_EndSavedState

    .balign 16
VCONST:     .half 31, 0x07C0, 0x003E, 0x0001, 62, 0x0F80, 0x007C, 0xF800
VCONST2:    .half 2, 8, 0, 0, 0, 0, 0, 0    /* the third: the level's multiplier (CMATH_FADE) */
VLANE:      .half 0, 1, 2, 3, 4, 5, 6, 7
# The window of the mask held in MASK. Data, not saved state: when another overlay has used DMEM, this overlay's
# data segment is loaded again and the sentinel forces a rebuild.
MASK_SPEC:  .long 0xFFFFFFFF, 0xFFFFFFFF
# The loop for each flags value (subtract, half, invert), as IMEM offsets (the PC uses the low 12 bits).
LOOPS:      .half CMathLoop_add - _start, CMathLoop_sub - _start, CMathLoop_addh - _start, CMathLoop_subh - _start
#ifdef CMATH_FADE
MULT:       .half 0, 4400, 9000, 13300, 18000, 22200, 27050, 31500
            .half 36100, 40450, 45120, 49400, 54050, 58570, 62960, 0
#else
            .half CMathLoop_add_i - _start, CMathLoop_sub_i - _start, CMathLoop_addh_i - _start, CMathLoop_subh_i - _start
#endif

    .bss
    .balign 16
WINVAL:     .dcb.b 16           # the five region values
WINEDGE:    .dcb.b 16           # e1..e4
MASK:       .dcb.b 640          # per pixel: 0xFFFE keeps the colour (0 clips it) | 1 allows math
#define SUB_AT  640
BUF0:       .dcb.b 1280         # line buffers: main at +0, sub at +SUB_AT
BUF1:       .dcb.b 1280

    .text

#define K31     vconst.e0
#define KG      vconst.e1
#define KB      vconst.e2
#define KONE    vconst.e3
#define K62     vconst.e4
#define KG2     vconst.e5
#define KB2     vconst.e6
#define KEIGHT  vconst2.e1
#define KM      vconst2.e2

#define vconst  $v29
#define vconst2 $v28
#define vtwo    $v27
#define vtmp    $v26

#define mA   $v01
#define sA   $v02
#define kA   $v03
#define rA   $v04
#define rA2  $v05
#define gA   $v06
#define gA2  $v07
#define bA   $v08
#define bA2  $v09
#define fA   $v10
#define facA $v11
#define mB   $v12
#define sB   $v13
#define kB   $v14
#define rB   $v15
#define rB2  $v16
#define gB   $v17
#define gB2  $v18
#define bB   $v19
#define bB2  $v20
#define fB   $v21
#define facB $v22

    ###########################################################################
    # CMathCmd_Band
    ###########################################################################
    .func CMathCmd_Band
CMathCmd_Band:
    #define lines   k0
    #define flags   k1
    #define mstride t7
    #define sstride t8
    #define cur     v0
    #define oth     v1
    #define prevout t9
    #define loopfn  t6
    #define tstart  t5
    #define dmasize s6                      /* a line, for the DMA */
    #define pairs   s7                      /* half a line, in pairs of 8 pixels */
    mfc0 tstart, COP0_DP_CLOCK
    lw t3, CMD_ADDR(16, 24)
    lw t4, CMD_ADDR(20, 24)
    andi lines, a0, 0xFFFF
    srl flags, a0, 16
    andi flags, 7
    srl mstride, a3, 16
    andi sstride, a3, 0xFFFF

    li s1, %lo(VCONST)
    lqv vconst, 0, s1
    lqv vconst2, 0x10, s1
#ifdef CMATH_FADE
    srl t0, t3, 27                          # the level
    sll t0, 1
    lhu t0, %lo(MULT)(t0)
    sll t3, 5                               # w4 as the window's alone
    srl t3, 5
    mtc2 t0, KM
#endif
    vor vtwo, vzero, vconst2.e0
    vaddc vtmp, vzero, vzero                # clear VCO: vadd/vsub/vlt/vge read its carries
    li dmasize, DMA_SIZE(512, 1)
    bgez t4, 1f                             # w5's top bit: 320 pixels a line
    li pairs, 8
    li dmasize, DMA_SIZE(640, 1)
    li pairs, 10
1:

    # ---- the window mask, unless MASK already holds this one ----
    lw t0, %lo(MASK_SPEC) + 0
    lw t1, %lo(MASK_SPEC) + 4
    bne t0, t3, BuildMask
    nop
    beq t1, t4, MaskReady
    nop
BuildMask:
    sw t3, %lo(MASK_SPEC) + 0
    sw t4, %lo(MASK_SPEC) + 4
    andi t0, t3, 0x1FF
    sh t0, %lo(WINEDGE) + 0
    srl t0, t3, 9
    andi t0, 0x1FF
    sh t0, %lo(WINEDGE) + 2
    srl t0, t3, 18
    andi t0, 0x1FF
    sh t0, %lo(WINEDGE) + 4
    andi t0, t4, 0x1FF
    sh t0, %lo(WINEDGE) + 6
    srl t1, t4, 16                          # region bits (five are read: the width's bit is above them)
    li s1, %lo(WINVAL)
    li t2, 5
1:  andi t0, t1, 3
    xori t0, 3                              # bit 0 = keep the colour, bit 1 = allow math
    andi s2, t0, 1
    sub s2, zero, s2                        # keep: all ones
    andi s2, 0xFFFE
    srl s3, t0, 1
    or s2, s3
    sh s2, 0(s1)
    addi s1, 2
    addi t2, -1
    bgtz t2, 1b
    srl t1, 2

    li s1, %lo(WINVAL)
    lqv $v23, 0x00, s1                      # region values
    lqv $v24, 0x10, s1                      # edges (WINEDGE follows WINVAL)
    li s1, %lo(VLANE)
    lqv $v25, 0, s1                         # x of each lane
    li s1, %lo(MASK)
    sll t2, pairs, 2                        # vectors in a line
2:  vor $v01, vzero, $v23.e0
    vlt vtmp, $v25, $v24.e0                 # VCC = x < e1: keep region 0
    vmrg $v01, $v01, $v23.e1
    vlt vtmp, $v25, $v24.e1
    vmrg $v01, $v01, $v23.e2
    vlt vtmp, $v25, $v24.e2
    vmrg $v01, $v01, $v23.e3
    vlt vtmp, $v25, $v24.e3
    vmrg $v01, $v01, $v23.e4
    vadd $v25, $v25, KEIGHT
    sqv $v01, 0, s1
    addi t2, -1
    bgtz t2, 2b
    addi s1, 16
    lw t0, %lo(STAT_MASKS)
    addi t0, 1
    sw t0, %lo(STAT_MASKS)

MaskReady:
    sll t0, flags, 1
    lhu loopfn, %lo(LOOPS)(t0)
    srl s5, a0, 16
    andi s5, 0x18                           # diagnostics: 8 = no DMA, 16 = no pixel work
    beqz lines, BandDone
    li prevout, 0

    # first line in
    li cur, %lo(BUF0)
    li oth, %lo(BUF1)
    andi t0, s5, 8
    bnez t0, LineLoop
    move s0, a1
    move s4, cur
    jal DMAInAsync
    move t0, dmasize
    move s0, a2
    addiu s4, cur, SUB_AT
    jal DMAInAsync
    move t0, dmasize

LineLoop:
    andi t0, s5, 8
    bnez t0, 2f
    nop
    jal DMAWaitIdle                         # this line is in, the last line is out
    nop
    beqz prevout, 1f
    move s0, prevout                        # the last line's result out of the other buffer
    move s4, oth
    jal DMAOutAsync
    move t0, dmasize
1:  ble lines, 1, 2f
    addu s0, a1, mstride                    # the next line's main in, behind it
    move s4, oth
    jal DMAInAsync
    move t0, dmasize
2:
    move s2, cur
    li s3, %lo(MASK)
    andi t0, s5, 16
    bnez t0, 4f
    nop
    jalr loopfn                             # first half of the line
    move t3, pairs
4:  andi t0, s5, 8
    bnez t0, 3f
    nop
    ble lines, 1, 3f
    addu s0, a2, sstride                    # the next line's sub in (waits for the out to finish)
    addiu s4, oth, SUB_AT
    jal DMAInAsync
    move t0, dmasize
3:  andi t0, s5, 16
    bnez t0, 5f
    nop
    jalr loopfn                             # second half
    move t3, pairs
5:
    move prevout, a1
    addu a1, mstride
    addu a2, sstride
    move t0, cur
    move cur, oth
    move oth, t0
    addi lines, -1
    bgtz lines, LineLoop
    nop

    andi t0, s5, 8
    bnez t0, BandDone
    move s0, prevout                        # the last line out
    move s4, oth
    jal DMAOut
    move t0, dmasize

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
    #undef lines
    #undef flags
    #undef mstride
    #undef sstride
    #undef cur
    #undef oth
    #undef prevout
    #undef loopfn
    #undef tstart
    #undef dmasize
    #undef pairs
    .endfunc

    ###########################################################################
    # CMathCmd_Stats
    ###########################################################################
    .func CMathCmd_Stats
CMathCmd_Stats:
    move s0, a0
    li s4, %lo(STATS)
    jal DMAOut
    li t0, DMA_SIZE(16, 1)
    sw zero, %lo(STAT_CYCLES)
    sw zero, %lo(STAT_BANDS)
    sw zero, %lo(STAT_LINES)
    j RSPQ_Loop
    sw zero, %lo(STAT_MASKS)
    .endfunc

    ###########################################################################
    # The pixel loops: t3 pairs of 8-pixel vectors from s2 (main; sub at +SUB_AT) and s3 (mask), the result over the
    # main pixels. Two vectors (A, B) at once, to cover the vector unit's latency; the next pair's loads are issued
    # beside this pair's vector work (each a scalar-unit instruction that can dual-issue with a vector one), as soon
    # as the register they fill is no longer read. The last pass loads 32 bytes past the half line: never used.
    ###########################################################################
#define m2A $v23
#define m2B $v24
.macro CMATH_LOOP sub, half, inv
    lqv mA, 0x00, s2
    lqv mB, 0x10, s2
    lqv kA, 0x00, s3
    lqv kB, 0x10, s3
    lqv sA, SUB_AT + 0x00, s2
    lqv sB, SUB_AT + 0x10, s2
1:
    vand m2A, mA, kA                        # clip the colour; bit 0 = flag & allow
    lqv mA, 0x20, s2
    vand m2B, mB, kB
    lqv mB, 0x30, s2
  .if \half
    vand facA, sA, KONE                     # 1 where the sub pixel is a layer
    vand facB, sB, KONE
  .endif
    vsrl8 rA2, sA, 11
  .if !\inv
    lqv kA, 0x20, s3
  .endif
    vsrl8 rB2, sB, 11
  .if !\inv
    lqv kB, 0x30, s3
  .endif
    vand gA2, sA, KG
    vand gB2, sB, KG
    vand bA2, sA, KB
    lqv sA, SUB_AT + 0x20, s2
    vand bB2, sB, KB
    lqv sB, SUB_AT + 0x30, s2
    vsrl8 rA, m2A, 11
    vsrl8 rB, m2B, 11
    vand gA, m2A, KG
    vand gB, m2B, KG
    vand bA, m2A, KB
    vand bB, m2B, KB
  .if \inv
    vxor fA, m2A, kA                        # allow & !flag (in bit 0)
    lqv kA, 0x20, s3
    vxor fB, m2B, kB
    lqv kB, 0x30, s3
  .else
    vand fA, m2A, KONE
    vand fB, m2B, KONE
  .endif
  .if \half
    vsub facA, vtwo, facA                   # 1: halve, 2: not
    vsub facB, vtwo, facB
  .endif
  .if \sub
    vsub rA, rA, rA2
    vsub rB, rB, rB2
    vsub gA, gA, gA2
    vsub gB, gB, gB2
    vsub bA, bA, bA2
    vsub bB, bB, bB2
    .if \inv
    vand fA, fA, KONE
    vand fB, fB, KONE
    .endif
    vge rA, rA, vzero
    vge rB, rB, vzero
    vge gA, gA, vzero
    vge gB, gB, vzero
    vge bA, bA, vzero
    vge bB, bB, vzero
  .else
    vadd rA, rA, rA2
    vadd rB, rB, rB2
    vadd gA, gA, gA2
    vadd gB, gB, gB2
    vadd bA, bA, bA2
    vadd bB, bB, bB2
    .if \inv
    vand fA, fA, KONE
    vand fB, fB, KONE
    .endif
  .endif
  .if \half
    # doubled where not halved, then clamp at 2 x 31 and halve: min(s, 31) or s >> 1
    vmudn rA, rA, facA
    vmudn rB, rB, facB
    vmudn gA, gA, facA
    vmudn gB, gB, facB
    vmudn bA, bA, facA
    vmudn bB, bB, facB
    .if !\sub
    vlt rA, rA, K62
    vlt rB, rB, K62
    vlt gA, gA, KG2
    vlt gB, gB, KG2
    vlt bA, bA, KB2
    vlt bB, bB, KB2
    .endif
    vsrl rA, rA, 1
    vsrl rB, rB, 1
    vsrl gA, gA, 1
    vsrl gB, gB, 1
    vsrl bA, bA, 1                          # the dropped half lands in bit 0: not defined
    vsrl bB, bB, 1
    vsll8 rA, rA, 11
    vsll8 rB, rB, 11
    vand gA, gA, KG
    vand gB, gB, KG
  .else
    .if !\sub
    vlt rA, rA, K31
    vlt rB, rB, K31
    vlt gA, gA, KG
    vlt gB, gB, KG
    vlt bA, bA, KB
    vlt bB, bB, KB
    .endif
    vsll8 rA, rA, 11
    vsll8 rB, rB, 11
  .endif
    vor gA, gA, bA
    vor gB, gB, bB
    vne rA2, fA, vzero                      # VCC: math on (rA2 is free: a scratch destination)
    vor rA, rA, gA
    vor rB, rB, gB
    vmrg m2A, rA, m2A
    vne rB2, fB, vzero
    vmrg m2B, rB, m2B
    addiu s3, 0x20
    addiu t3, -1
    sqv m2A, 0x00, s2
    sqv m2B, 0x10, s2
    bgtz t3, 1b
    addiu s2, 0x20
    jr ra
    nop
.endm

#ifdef CMATH_FADE
# The same with the level at the end. A pixel without math has the sub pixel taken as 0, its halving bit too (then every
# operation leaves the main colour as it is): no merge, and the fade once for all.
.macro CMATH_FADE_LOOP sub, half
    lqv mA, 0x00, s2
    lqv mB, 0x10, s2
    lqv kA, 0x00, s3
    lqv kB, 0x10, s3
    lqv sA, SUB_AT + 0x00, s2
    lqv sB, SUB_AT + 0x10, s2
1:
    vand m2A, mA, kA                        # clip the colour; bit 0 = flag & allow
    lqv mA, 0x20, s2
    vand m2B, mB, kB
    lqv mB, 0x30, s2
    vand fA, m2A, KONE
    lqv kA, 0x20, s3
    vand fB, m2B, KONE
    lqv kB, 0x30, s3
    vsrl8 rA, m2A, 11
    vsrl8 rB, m2B, 11
    vsub fA, vzero, fA                      # all ones where math is on
    vsub fB, vzero, fB
    vand gA, m2A, KG
    vand gB, m2B, KG
    vand fA, sA, fA                         # the sub pixel, or 0
    lqv sA, SUB_AT + 0x20, s2
    vand fB, sB, fB
    lqv sB, SUB_AT + 0x30, s2
    vand bA, m2A, KB
    vand bB, m2B, KB
    vsrl8 rA2, fA, 11
    vsrl8 rB2, fB, 11
    vand gA2, fA, KG
    vand gB2, fB, KG
    vand bA2, fA, KB
    vand bB2, fB, KB
  .if \half
    vand facA, fA, KONE                     # 1 where the sub pixel is a layer
    vand facB, fB, KONE
  .endif
  .if \sub
    vsub rA, rA, rA2
    vsub rB, rB, rB2
    vsub gA, gA, gA2
    vsub gB, gB, gB2
    vsub bA, bA, bA2
    vsub bB, bB, bB2
  .else
    vadd rA, rA, rA2
    vadd rB, rB, rB2
    vadd gA, gA, gA2
    vadd gB, gB, gB2
    vadd bA, bA, bA2
    vadd bB, bB, bB2
  .endif
  .if \half
    vsub facA, vtwo, facA                   # 1: halve, 2: not
    vsub facB, vtwo, facB
  .endif
  .if \sub
    vge rA, rA, vzero
    vge rB, rB, vzero
    vge gA, gA, vzero
    vge gB, gB, vzero
    vge bA, bA, vzero
    vge bB, bB, vzero
  .endif
  .if \half
    vmudn rA, rA, facA                      # as above: doubled where not halved, clamped at 2 x 31, halved
    vmudn rB, rB, facB
    vmudn gA, gA, facA
    vmudn gB, gB, facB
    vmudn bA, bA, facA
    vmudn bB, bB, facB
    .if !\sub
    vlt rA, rA, K62
    vlt rB, rB, K62
    vlt gA, gA, KG2
    vlt gB, gB, KG2
    vlt bA, bA, KB2
    vlt bB, bB, KB2
    .endif
    vsrl rA, rA, 1
    vsrl rB, rB, 1
    vsrl gA, gA, 1
    vsrl gB, gB, 1
    vsrl bA, bA, 1
    vsrl bB, bB, 1
    vand gA, gA, KG                         # the dropped halves must not reach the multiply
    vand gB, gB, KG
    vand bA, bA, KB
    vand bB, bB, KB
  .elseif !\sub
    vlt rA, rA, K31
    vlt rB, rB, K31
    vlt gA, gA, KG
    vlt gB, gB, KG
    vlt bA, bA, KB
    vlt bB, bB, KB
  .endif
    vmudl rA, rA, KM                        # the level: (c * M) >> 16, green and blue in place
    vmudl rB, rB, KM
    vmudl gA, gA, KM
    vmudl gB, gB, KM
    vmudl bA, bA, KM                        # (its bit 0: not defined)
    vmudl bB, bB, KM
    vsll8 rA, rA, 11
    vsll8 rB, rB, 11
    vand gA, gA, KG
    vand gB, gB, KG
    vor rA, rA, bA
    vor rB, rB, bB
    addiu s3, 0x20
    addiu t3, -1
    vor rA, rA, gA
    vor rB, rB, gB
    sqv rA, 0x00, s2
    sqv rB, 0x10, s2
    bgtz t3, 1b
    addiu s2, 0x20
    jr ra
    nop
.endm

    .func CMathLoop_add
CMathLoop_add:
    CMATH_FADE_LOOP 0, 0
    .endfunc
    .func CMathLoop_sub
CMathLoop_sub:
    CMATH_FADE_LOOP 1, 0
    .endfunc
    .func CMathLoop_addh
CMathLoop_addh:
    CMATH_FADE_LOOP 0, 1
    .endfunc
    .func CMathLoop_subh
CMathLoop_subh:
    CMATH_FADE_LOOP 1, 1
    .endfunc
#else
    .func CMathLoop_add
CMathLoop_add:
    CMATH_LOOP 0, 0, 0
    .endfunc
    .func CMathLoop_sub
CMathLoop_sub:
    CMATH_LOOP 1, 0, 0
    .endfunc
    .func CMathLoop_addh
CMathLoop_addh:
    CMATH_LOOP 0, 1, 0
    .endfunc
    .func CMathLoop_subh
CMathLoop_subh:
    CMATH_LOOP 1, 1, 0
    .endfunc
    .func CMathLoop_add_i
CMathLoop_add_i:
    CMATH_LOOP 0, 0, 1
    .endfunc
    .func CMathLoop_sub_i
CMathLoop_sub_i:
    CMATH_LOOP 1, 0, 1
    .endfunc
    .func CMathLoop_addh_i
CMathLoop_addh_i:
    CMATH_LOOP 0, 1, 1
    .endfunc
    .func CMathLoop_subh_i
CMathLoop_subh_i:
    CMATH_LOOP 1, 1, 1
    .endfunc
#endif
