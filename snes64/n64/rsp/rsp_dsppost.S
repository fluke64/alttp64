###############################################################################
#
# rsp_dsppost: the echo and output half of the shared DSP's job on the RSP (snes64/n64/dsppost.h), exactly as
# s64dsp_post (snes64/audio/s64dsp.c) makes it, which is zelda3's dsp_cycle after its voices and dsp_handleEcho.
#
# Per sample, from the voices' sums ml, mr (main) and el, er (echo) and the segment's registers:
#   x      the echo buffer's sample at esa + 4 * echo_index (little-endian), halved: the filter's newest input
#   s      the 8-tap filter over the last 8 inputs: the first seven terms (x * c) >> 6 wrap to 16 bits, the
#          eighth is added with a clamp
#   l      clamp(clamp((ml * mvol) >> 7) + ((s * evol) >> 7)), 0 when muted
#   echo   clamp(el + ((s * efb) >> 7)) & ~1, written back where x came from when echo writes are on
# and the index steps, wrapping to 0 after edl samples.
#
# Lanes are eight consecutive samples. Every product (a * c) >> k is taken whole in the accumulator, with the
# coefficient split so that both halves fit their operands: c << (16 - k) = hi << 16 + lo, hi = c >> k signed,
# lo = (c mod 2^k) << (16 - k) unsigned; then vmudh a, hi and vmadm a, lo leave a * c << (16 - k) in the
# accumulator and its middle slice is floor(a * c / 2^k). The first seven filter terms are read raw (vsar) and
# summed modulo 2^16 (vaddc); the eighth term and that sum (vmadh sum, 1) meet in the accumulator, whose clamped
# read is the eighth step's clamp. The CPU splits the coefficients (dsppost.c).
#
# The job is cut where anything changes for a lane: at segment starts (new registers, possibly a new echo
# buffer), at the echo buffer's wrap, at the end of sound RAM, and every 64 samples (the chunk the echo bytes are
# staged in). A group of eight lanes cut by such a point is made once per piece, and each piece keeps its lanes.
# The echo buffer's bytes are read and written by the scalar unit. The CPU sends jobs with an echo delay of at
# least 8 samples (EDL >= 1) only: within eight lanes no sample then reads what another one writes.
#
# Command 0x0, POST, 24 bytes:
#   w0  sums: RDRAM address of the job's sums, four arrays of int16 1152 bytes apart (ml, mr, el, er: per sample,
#       576 each, s64dsp_frame_t), 8-byte aligned; each window of 64 samples comes in as four rows
#   w1  segments: RDRAM address of the segment records (80 bytes each, below), 8-byte aligned
#   w2  sound RAM: RDRAM address of its first byte, 8-byte aligned (64 KB)
#   w3  state: RDRAM address, 16-byte aligned: hl[8] hr[8] (the last eight filter inputs, oldest first), echo
#       index, echo remain; read at the start, written at the end
#   w4  out: RDRAM address of the output, per 8 samples l[8] r[8] (int16), 8-byte aligned
#   w5  samples << 16 | segments
#
# Command 0x1, STATS, 4 bytes: w0 = RDRAM address (16-byte aligned) receives the counters below, then they are
# cleared: RSP cycles in POST (DP_CLOCK, 62.5 MHz), jobs, 0, pieces (groups cut by segment or chunk count more).
#
# A segment record (dsppost.c builds them), 80 bytes:
#   0   fir_hi[8]   16  fir_lo[8]
#   32  vol_hi[8]: mvol_l, mvol_r, evol_l, evol_r, efb, efb, keep (0xFFFF, or 0 when muted), 0
#   48  vol_lo[8]: the same, the low halves (keep: 0)
#   64  start, n, esa, edl, flags (2: echo writes), 0, 0, 0
#
###############################################################################

#include <rsp_queue.inc>

#define SUMS_PITCH 1152                     /* bytes from one sums array to the next (dsppost.c checks it) */

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand DspCmd_Post, 24          # 0x0
    RSPQ_DefineCommand DspCmd_Stats, 4          # 0x1
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
STATS:
STAT_CYCLES:  .long 0
STAT_JOBS:    .long 0
STAT_SAMPLES: .long 0
STAT_PIECES:  .long 0
RSPQ_EndSavedState

    .balign 16
VK:         .half 1, 0xFFFE, 0, 0, 0, 0, 0, 0
# MASKGE + 16 * a: lanes a..7 all ones; MASKLT + 16 * b: lanes 0..b-1 all ones (a, b = 0..8)
MASKGE:     .half -1, -1, -1, -1, -1, -1, -1, -1
            .half  0, -1, -1, -1, -1, -1, -1, -1
            .half  0,  0, -1, -1, -1, -1, -1, -1
            .half  0,  0,  0, -1, -1, -1, -1, -1
            .half  0,  0,  0,  0, -1, -1, -1, -1
            .half  0,  0,  0,  0,  0, -1, -1, -1
            .half  0,  0,  0,  0,  0,  0, -1, -1
            .half  0,  0,  0,  0,  0,  0,  0, -1
            .half  0,  0,  0,  0,  0,  0,  0,  0
MASKLT:     .half  0,  0,  0,  0,  0,  0,  0,  0
            .half -1,  0,  0,  0,  0,  0,  0,  0
            .half -1, -1,  0,  0,  0,  0,  0,  0
            .half -1, -1, -1,  0,  0,  0,  0,  0
            .half -1, -1, -1, -1,  0,  0,  0,  0
            .half -1, -1, -1, -1, -1,  0,  0,  0
            .half -1, -1, -1, -1, -1, -1,  0,  0
            .half -1, -1, -1, -1, -1, -1, -1,  0
            .half -1, -1, -1, -1, -1, -1, -1, -1

    .bss
    .balign 16
SEG:        .dcb.b 80       # the current segment's record
HL:         .dcb.b 32       # filter inputs, left: [0..7] the eight before this group, [8..15] this group's
HR:         .dcb.b 32
TMP:        .dcb.b 32       # this piece's echo values, left then right, for the scalar write-back
JOB:        .dcb.b 16       # the state's echo index and remain (its hl[8] hr[8] come into HL and go out from it)
VARS:       .dcb.b 32       # 12 the chunk's RDRAM address, 16 its bytes (0: none), 20 sound RAM, 24 state, 28 start
SUMS:       .dcb.b 512      # a window of sums: ml[64], mr[64], el[64], er[64]
OUT:        .dcb.b 256      # eight groups of output
STAGE:      .dcb.b 288      # the chunk's echo bytes, 64 samples and the alignment around them

    .text

#define vzero_  $v00
#define vml     $v01
#define vmr     $v02
#define vel     $v03
#define ver     $v04
#define vx      $v05
#define vt      $v06
#define vs      $v07
#define vsl     $v08
#define vsr     $v09
#define vl      $v10
#define vr      $v11
#define vil     $v12
#define vir     $v13
#define vold    $v14
#define vmask   $v15
#define vfh     $v16
#define vfl     $v17
#define vvh     $v18
#define vvl     $v19
#define vk      $v20

    # Scalar registers held across the job
    #define n_left    s5        /* samples of the job still to make */
    #define seg_addr  s6        /* RDRAM address of the next segment record */
    #define seg_end   s7        /* the sample where the current segment ends */
    #define pos       s8        /* the job's sample */
    #define eidx      k0        /* echo index */
    #define erem      k1        /* echo remain (0 means 65536) */
    #define chunk_n   v0        /* samples left in the chunk */
    #define stage_p   v1        /* DMEM address of the chunk's next sample in STAGE */
    /* gp is rspq's (rspq_dmem_buf_ptr), $v30 and $v31 its constants: left alone. ra2 is sp (rsp.inc). */
    #define sums_rd   t8        /* RDRAM: the next window of sums */
    #define out_wr    t9        /* RDRAM: where the current window of output goes */

    ###########################################################################
    # DspCmd_Post
    ###########################################################################
    .func DspCmd_Post
DspCmd_Post:
    mfc0 t3, COP0_DP_CLOCK
    sw t3, %lo(VARS) + 28                    # the job's start, for the cycle count
    li t0, 0xFFFFFF
    and sums_rd, a0, t0                     # the command's id is in the top byte
    move seg_addr, a1
    sw a2, %lo(VARS) + 20                    # sound RAM
    sw a3, %lo(VARS) + 24                    # state
    lw out_wr, CMD_ADDR(16, 24)
    lw t3, CMD_ADDR(20, 24)
    srl n_left, t3, 16
    sw zero, %lo(VARS) + 16                 # no chunk staged yet

    li s1, %lo(VK)
    lqv vk, 0, s1

    # the state in: hl, hr, index, remain
    lw s0, %lo(VARS) + 24
    li s4, %lo(HL)
    jal DMAIn
    li t0, DMA_SIZE(32, 1)
    lw s0, %lo(VARS) + 24
    addiu s0, 32
    li s4, %lo(JOB)
    jal DMAIn
    li t0, DMA_SIZE(16, 1)
    li s1, %lo(HL)
    lqv vt, 16, s1                          # hr[8] came in behind hl[8]: move it to HR
    li s1, %lo(HR)
    sqv vt, 0, s1
    lhu eidx, %lo(JOB) + 0
    lhu erem, %lo(JOB) + 2

    li pos, 0
    li seg_end, 0
    li chunk_n, 0
    beqz n_left, PostDone
    nop

    # ---- one window of eight groups at a time ----
WindowLoop:
    move s0, sums_rd
    li s4, %lo(SUMS)
    li t1, SUMS_PITCH                       # DMAExec makes the skip from the pitch in t1
    jal DMAIn
    li t0, DMA_SIZE(128, 4)                 # 64 samples of each of the four arrays
    addiu sums_rd, 128
    li s2, 0                                # the group in the window (0..7), times 16

GroupLoop:
    li s3, 0                                # the group's next lane
LaneLoop:
    # ---- a new chunk where the last one ended ----
    bnez chunk_n, HaveChunk
    nop
    jal ChunkEnd                            # the last chunk's echo bytes out
    nop
    bne pos, seg_end, 1f
    nop
    jal NextSegment
    nop
1:  jal ChunkBegin
    nop
HaveChunk:
    # the piece: lanes s3 .. s3 + t4 - 1, t4 = min(8 - s3, chunk_n)
    li t4, 8
    sub t4, s3
    sltu t0, chunk_n, t4
    beqz t0, 1f
    nop
    move t4, chunk_n
1:
    # ---- the piece's filter inputs from the staged echo bytes: x = (int16)(b0 | b1 << 8) >> 1 ----
    move t5, stage_p
    sll t6, s3, 1                           # lane * 2
    move t7, t4
2:  lbu t0, 0(t5)
    lbu t1, 1(t5)
    sll t1, 8
    or t0, t1
    sll t0, 16
    sra t0, 17
    sh t0, %lo(HL) + 16(t6)
    lbu t0, 2(t5)
    lbu t1, 3(t5)
    sll t1, 8
    or t0, t1
    sll t0, 16
    sra t0, 17
    sh t0, %lo(HR) + 16(t6)
    addiu t5, 4
    addiu t7, -1
    bgtz t7, 2b
    addiu t6, 2

    jal Kernel
    nop

    # ---- the piece's lanes into the output group: out = old ^ ((old ^ new) & mask) ----
    sll t0, s3, 4
    addiu t0, %lo(MASKGE)
    lqv vmask, 0, t0
    add t1, s3, t4
    sll t1, 4
    addiu t1, %lo(MASKLT)
    lqv vt, 0, t1
    vand vmask, vmask, vt
    sll t2, s2, 1                           # group * 32
    li t3, %lo(OUT)
    add t3, t2
    lqv vold, 0x00, t3
    vxor vt, vold, vl
    vand vt, vt, vmask
    vxor vold, vold, vt
    sqv vold, 0x00, t3
    lqv vold, 0x10, t3
    vxor vt, vold, vr
    vand vt, vt, vmask
    vxor vold, vold, vt
    sqv vold, 0x10, t3

    # ---- the piece's echo values back into the staged bytes, where echo writes are on ----
    lhu t0, %lo(SEG) + 72                   # flags
    andi t0, 2
    beqz t0, 3f
    li s1, %lo(TMP)
    sqv vil, 0x00, s1
    sqv vir, 0x10, s1
    move t5, stage_p
    sll t6, s3, 1
    move t7, t4
2:  lhu t0, %lo(TMP) + 0(t6)
    sb t0, 0(t5)
    srl t0, 8
    sb t0, 1(t5)
    lhu t0, %lo(TMP) + 16(t6)
    sb t0, 2(t5)
    srl t0, 8
    sb t0, 3(t5)
    addiu t5, 4
    addiu t7, -1
    bgtz t7, 2b
    addiu t6, 2
3:
    # ---- step on: the chunk, the echo index, the job ----
    sll t0, t4, 2
    add stage_p, t0
    sub chunk_n, t4
    add eidx, t4
    andi eidx, 0xFFFF
    sub erem, t4                            # the chunk never passes the wrap (ChunkBegin)
    andi erem, 0xFFFF
    bnez erem, 4f
    nop
    lhu erem, %lo(SEG) + 70                 # the wrap: remain = edl, index = 0
    li eidx, 0
    li chunk_n, 0                           # the next sample starts a new chunk at the buffer's start
4:  add pos, t4
    sub n_left, t4
    lw t0, %lo(STAT_PIECES)
    addiu t0, 1
    sw t0, %lo(STAT_PIECES)
    add s3, t4
    blez n_left, GroupDone
    li t0, 8
    bne s3, t0, LaneLoop
    nop

GroupDone:
    # the inputs before the next group: the last eight of this one (s3 lanes made: 8, or fewer at the job's end)
    sll t0, s3, 1
    li t1, %lo(HL)
    add t1, t0
    lqv vt, 0, t1
    lrv vt, 0x10, t1
    li t2, %lo(HL)
    sqv vt, 0, t2
    li t1, %lo(HR)
    add t1, t0
    lqv vt, 0, t1
    lrv vt, 0x10, t1
    li t2, %lo(HR)
    sqv vt, 0, t2
    addiu s2, 16
    blez n_left, WindowDone
    li t0, 128
    bne s2, t0, GroupLoop
    nop

WindowDone:
    # the window's output out (all eight groups: the CPU reads only the job's samples)
    move s0, out_wr
    li s4, %lo(OUT)
    jal DMAOut
    li t0, DMA_SIZE(256, 1)
    addiu out_wr, 256
    bgtz n_left, WindowLoop
    nop

PostDone:
    jal ChunkEnd
    nop
    # the state out
    li s1, %lo(HR)
    lqv vt, 0, s1
    li s1, %lo(HL)
    sqv vt, 16, s1                          # HL[0..7] then HR[0..7] side by side for one transfer
    sh eidx, %lo(JOB) + 0
    sh erem, %lo(JOB) + 2
    lw s0, %lo(VARS) + 24
    li s4, %lo(HL)
    jal DMAOut
    li t0, DMA_SIZE(32, 1)
    lw s0, %lo(VARS) + 24
    addiu s0, 32
    li s4, %lo(JOB)
    jal DMAOut
    li t0, DMA_SIZE(16, 1)

    mfc0 t3, COP0_DP_CLOCK
    lw t0, %lo(VARS) + 28
    sub t3, t0
    lw t0, %lo(STAT_CYCLES)
    add t0, t3
    sw t0, %lo(STAT_CYCLES)
    lw t0, %lo(STAT_JOBS)
    addiu t0, 1
    sw t0, %lo(STAT_JOBS)
    j RSPQ_Loop
    nop
    .endfunc

    .func DspCmd_Stats
DspCmd_Stats:
    move s0, a0
    li s4, %lo(STATS)
    jal DMAOut
    li t0, DMA_SIZE(16, 1)
    sw zero, %lo(STAT_CYCLES)
    sw zero, %lo(STAT_JOBS)
    sw zero, %lo(STAT_SAMPLES)
    j RSPQ_Loop
    sw zero, %lo(STAT_PIECES)
    .endfunc

    ###########################################################################
    # NextSegment: the next record into SEG and its registers into vfh vfl vvh vvl; seg_end = start + n
    ###########################################################################
    .func NextSegment
NextSegment:
    move ra2, ra
    move s0, seg_addr
    li s4, %lo(SEG)
    jal DMAIn
    li t0, DMA_SIZE(80, 1)
    addiu seg_addr, 80
    li s1, %lo(SEG)
    lqv vfh, 0x00, s1
    lqv vfl, 0x10, s1
    lqv vvh, 0x20, s1
    lqv vvl, 0x30, s1
    lhu t0, %lo(SEG) + 64                   # start
    lhu t1, %lo(SEG) + 66                   # n
    jr ra2
    add seg_end, t0, t1
    .endfunc

    ###########################################################################
    # ChunkBegin: the echo bytes from here to the chunk's end into STAGE. The chunk is the samples up to the
    # first of: the segment's end, the echo buffer's wrap, the end of sound RAM, the window's end.
    ###########################################################################
    .func ChunkBegin
ChunkBegin:
    move ra2, ra
    sub chunk_n, seg_end, pos               # to the segment's end
    li t0, 0x10000
    beqz erem, 1f                           # remain 0: 65536 to the wrap
    nop
    move t0, erem
1:  sltu t1, t0, chunk_n
    beqz t1, 1f
    nop
    move chunk_n, t0
1:  lhu t2, %lo(SEG) + 68                   # esa
    sll t3, eidx, 2
    add t2, t3
    andi t2, 0xFFFF                         # A: the chunk's first sound RAM address
    li t0, 0x10000
    sub t0, t2
    srl t0, 2                               # samples to the end of sound RAM
    sltu t1, t0, chunk_n
    beqz t1, 1f
    nop
    move chunk_n, t0
1:  srl t0, s2, 1                           # the window's samples left: 64 - (group * 8 + lane)
    add t0, s3
    li t1, 64
    sub t0, t1, t0
    sltu t1, t0, chunk_n
    beqz t1, 1f
    nop
    move chunk_n, t0
1:  # DMA [RAM + A, RAM + A + 4n) rounded out to 8 bytes; stage_p = STAGE + ((RAM + A) & 7)
    lw t0, %lo(VARS) + 20
    add t0, t2
    andi t1, t0, 7
    li stage_p, %lo(STAGE)
    add stage_p, t1
    sub s0, t0, t1
    sll t3, chunk_n, 2
    add t3, t1
    addiu t3, 7
    srl t3, 3
    sll t3, 3                               # bytes, a multiple of 8
    sw s0, %lo(VARS) + 12                    # for ChunkEnd
    sw t3, %lo(VARS) + 16
    li s4, %lo(STAGE)
    jal DMAIn
    addiu t0, t3, -1
    jr ra2
    nop
    .endfunc

    ###########################################################################
    # ChunkEnd: the staged echo bytes back, if the chunk's segment writes echo (TMP + 16: bytes, 0 for none)
    ###########################################################################
    .func ChunkEnd
ChunkEnd:
    move ra2, ra
    lw t3, %lo(VARS) + 16
    beqz t3, 1f
    lhu t0, %lo(SEG) + 72
    andi t0, 2
    beqz t0, 1f
    lw s0, %lo(VARS) + 12
    li s4, %lo(STAGE)
    jal DMAOut                              # waits: the next chunk may share an 8-byte block with this one
    addiu t0, t3, -1
1:  sw zero, %lo(VARS) + 16
    jr ra2
    nop
    .endfunc

    ###########################################################################
    # Kernel: one group, all eight lanes, with the current segment's registers.
    #   in   s2 group * 16 (window), HL HR
    #   out  vl vr (output), vil vir (echo values)
    ###########################################################################
    .func Kernel
Kernel:
    li t1, %lo(SUMS)
    add t1, s2                              # the group's lanes in each of the window's four rows
    lqv vml, 0x000, t1
    lqv vmr, 0x080, t1
    lqv vel, 0x100, t1
    lqv ver, 0x180, t1

    # ---- the filter, left: lane j, tap k reads HL[1 + j + k] ----
    li s1, %lo(HL)
    addiu t0, s1, 2
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e0
    vmadm vt, vx, vfl.e0
    vsar vs, COP2_ACC_MD
    addiu t0, s1, 4
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e1
    vmadm vt, vx, vfl.e1
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 6
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e2
    vmadm vt, vx, vfl.e2
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 8
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e3
    vmadm vt, vx, vfl.e3
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 10
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e4
    vmadm vt, vx, vfl.e4
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 12
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e5
    vmadm vt, vx, vfl.e5
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 14
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e6
    vmadm vt, vx, vfl.e6
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    lqv vx, 0x10, s1                        # tap 7: this lane's own input
    vmudh vt, vx, vfh.e7
    vmadm vt, vx, vfl.e7
    vmadh vsl, vs, vk.e0                    # + the seven terms' sum; the clamp

    # ---- the filter, right ----
    li s1, %lo(HR)
    addiu t0, s1, 2
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e0
    vmadm vt, vx, vfl.e0
    vsar vs, COP2_ACC_MD
    addiu t0, s1, 4
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e1
    vmadm vt, vx, vfl.e1
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 6
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e2
    vmadm vt, vx, vfl.e2
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 8
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e3
    vmadm vt, vx, vfl.e3
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 10
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e4
    vmadm vt, vx, vfl.e4
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 12
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e5
    vmadm vt, vx, vfl.e5
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    addiu t0, s1, 14
    lqv vx, 0, t0
    lrv vx, 0x10, t0
    vmudh vt, vx, vfh.e6
    vmadm vt, vx, vfl.e6
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    lqv vx, 0x10, s1
    vmudh vt, vx, vfh.e7
    vmadm vt, vx, vfl.e7
    vmadh vsr, vs, vk.e0

    # ---- output: clamp(clamp(m * mvol >> 7) + (s * evol >> 7)), and the mute ----
    vmudh vt, vml, vvh.e0
    vmadm vl, vml, vvl.e0
    vmudh vt, vl, vk.e0
    vmadh vt, vsl, vvh.e2
    vmadm vl, vsl, vvl.e2
    vand vl, vl, vvh.e6
    vmudh vt, vmr, vvh.e1
    vmadm vr, vmr, vvl.e1
    vmudh vt, vr, vk.e0
    vmadh vt, vsr, vvh.e3
    vmadm vr, vsr, vvl.e3
    vand vr, vr, vvh.e6

    # ---- echo: clamp(e + (s * efb >> 7)) & ~1 ----
    vmudh vt, vel, vk.e0
    vmadh vt, vsl, vvh.e4
    vmadm vil, vsl, vvl.e4
    vand vil, vil, vk.e1
    vmudh vt, ver, vk.e0
    vmadh vt, vsr, vvh.e5
    vmadm vir, vsr, vvl.e5
    jr ra
    vand vir, vir, vk.e1
    .endfunc
