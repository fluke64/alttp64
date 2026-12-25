###############################################################################
#
# rsp_dspvoices: the voices' arithmetic of the shared DSP's job on the RSP (snes64/n64/dspvoices.h), exactly as
# s64dsp_exec_voices (snes64/audio/s64dsp.c) makes it from a plan of s64dsp_plan_voices: the sample blocks decoded,
# then per sample the interpolation of four samples, the envelope, the volumes, and the sums of the voices in order,
# each addition clamped. The CPU's plan has made every decision (block starts, key-ons, the envelope, the
# volumes); this makes only the numbers.
#
# Windows of 32 samples, in order; in each, voices 0-7 in order, each into the window's four sums (main left and
# right, echo left and right):
#   - its decoded buffer: the voice's state (19 samples, doubled) as state 0, then per entry a block decoded as the
#     next state 16 samples on (the old block's last 3 come first by the layout), or a key-on: two states on, 24
#     samples zeroed. The block decoder is the scalar unit's, one loop per filter. The last state and the decoder's
#     history are the voice's state for the next window.
#   - its spans expanded into the window's records (ob, ow, e32 per lane; 0 where no span reaches: Expand below;
#     a span's counter passing 0xffff takes it to the next state, the next block's),
#     then per group of eight samples with sound (the window's mask): per lane, four samples at DEC + ob and four
#     weights from the pair table at ow; each term (s * w) >> 10 is the middle of (2s) * (32w) (vmudm); the first three
#     summed modulo 2^16 (vaddc), the fourth added in the accumulator and the total clamped (vmadh by 1); halved
#     (vmudm by 0x8000); times the envelope >> 11 (vmudm by e32). Then per piece of the window that covers lanes of
#     the group, each sum takes clamp(sum + ((out * vol) >> 6)) in the accumulator (vol split as vol << 10 =
#     hi << 16 + lo), merged into the piece's lanes (vmrg on a VCC mask).
#
# Command 0x0, VOICES, 12 bytes:
#   w0  the plan: RDRAM address of an s64dsp_plan_t, 16-byte aligned (its layout: the offsets below)
#   w1  the sums: RDRAM address of the frame's four arrays of int16, SUMS_PITCH bytes apart, 8-byte aligned
#   w2  the job's samples (1-536)
#
###############################################################################

#include <rsp_queue.inc>

#define SUMS_PITCH 1152                     /* the sums' row pitch (dspvoices.c checks the layout) */
#define SPN_STRIDE 4288                     /* s64dsp_plan_t: span[8][536], 8 bytes each */
#define ENT_OFF    34304                    /*   entry[8][160], 16 bytes each */
#define PCS_OFF    54784                    /*   piece[8][64], 16 bytes each */
#define HDR_OFF    62976                    /*   hdr[17][8], 4 bytes each */
#define VST_OFF    63520                    /*   state[8], 48 bytes each */
#define LOUT_OFF   63904                    /*   lastout[8][8], then lastg[8] */

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand DspCmd_Voices, 12        # 0x0
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
VSAVED:     .long 0, 0, 0, 0
RSPQ_EndSavedState

    .balign 16
# The interpolation weights in pairs, times 32: PT[i] = { kGauss[i], kGauss[256 + i] }. Point o's weights, oldest
# sample first: PT[255 - o][0], PT[255 - o][1], PT[o][1], PT[o][0].
PT:
            .half 0, 11968, 0, 12096, 0, 12192, 0, 12320
            .half 0, 12448, 0, 12576, 0, 12704, 0, 12832
            .half 0, 12960, 0, 13120, 0, 13248, 0, 13376
            .half 0, 13504, 0, 13632, 0, 13760, 0, 13888
            .half 32, 14048, 32, 14176, 32, 14304, 32, 14432
            .half 32, 14592, 32, 14720, 32, 14848, 32, 15008
            .half 32, 15136, 32, 15264, 32, 15424, 64, 15552
            .half 64, 15712, 64, 15840, 64, 15968, 64, 16128
            .half 64, 16256, 64, 16416, 96, 16544, 96, 16704
            .half 96, 16864, 96, 16992, 96, 17152, 128, 17280
            .half 128, 17440, 128, 17600, 128, 17728, 128, 17888
            .half 160, 18016, 160, 18176, 160, 18336, 160, 18464
            .half 192, 18624, 192, 18784, 192, 18944, 192, 19072
            .half 224, 19232, 224, 19392, 224, 19552, 256, 19680
            .half 256, 19840, 256, 20000, 288, 20160, 288, 20320
            .half 288, 20480, 320, 20608, 320, 20768, 320, 20928
            .half 352, 21088, 352, 21248, 352, 21408, 384, 21568
            .half 384, 21696, 416, 21856, 416, 22016, 448, 22176
            .half 448, 22336, 480, 22496, 480, 22656, 480, 22816
            .half 512, 22976, 512, 23136, 544, 23296, 544, 23424
            .half 576, 23584, 608, 23744, 608, 23904, 640, 24064
            .half 640, 24224, 672, 24384, 672, 24544, 704, 24704
            .half 736, 24864, 736, 25024, 768, 25184, 768, 25344
            .half 800, 25504, 832, 25664, 864, 25792, 864, 25952
            .half 896, 26112, 928, 26272, 928, 26432, 960, 26592
            .half 992, 26752, 1024, 26912, 1024, 27072, 1056, 27232
            .half 1088, 27360, 1120, 27520, 1152, 27680, 1152, 27840
            .half 1184, 28000, 1216, 28160, 1248, 28288, 1280, 28448
            .half 1312, 28608, 1344, 28768, 1376, 28928, 1408, 29056
            .half 1440, 29216, 1472, 29376, 1504, 29536, 1536, 29664
            .half 1568, 29824, 1600, 29984, 1632, 30112, 1664, 30272
            .half 1696, 30432, 1728, 30560, 1760, 30720, 1792, 30880
            .half 1856, 31008, 1888, 31168, 1920, 31296, 1952, 31456
            .half 1984, 31616, 2048, 31744, 2080, 31904, 2112, 32032
            .half 2144, 32160, 2208, 32320, 2240, 32448, 2272, 32608
            .half 2336, 32736, 2368, 32864, 2432, 33024, 2464, 33152
            .half 2496, 33280, 2560, 33440, 2592, 33568, 2656, 33696
            .half 2688, 33824, 2752, 33952, 2784, 34112, 2848, 34240
            .half 2880, 34368, 2944, 34496, 3008, 34624, 3040, 34752
            .half 3104, 34880, 3168, 35008, 3200, 35136, 3264, 35264
            .half 3328, 35392, 3392, 35488, 3424, 35616, 3488, 35744
            .half 3552, 35872, 3616, 36000, 3680, 36096, 3744, 36224
            .half 3776, 36352, 3840, 36448, 3904, 36576, 3968, 36672
            .half 4032, 36800, 4096, 36896, 4160, 37024, 4224, 37120
            .half 4288, 37248, 4384, 37344, 4448, 37440, 4512, 37568
            .half 4576, 37664, 4640, 37760, 4704, 37856, 4800, 37952
            .half 4864, 38080, 4928, 38176, 4992, 38272, 5088, 38368
            .half 5152, 38464, 5216, 38560, 5312, 38624, 5376, 38720
            .half 5472, 38816, 5536, 38912, 5600, 39008, 5696, 39072
            .half 5760, 39168, 5856, 39264, 5952, 39328, 6016, 39424
            .half 6112, 39488, 6176, 39584, 6272, 39648, 6368, 39712
            .half 6432, 39808, 6528, 39872, 6624, 39936, 6720, 40032
            .half 6784, 40096, 6880, 40160, 6976, 40224, 7072, 40288
            .half 7168, 40352, 7264, 40416, 7360, 40480, 7456, 40544
            .half 7552, 40608, 7648, 40640, 7744, 40704, 7840, 40768
            .half 7936, 40800, 8032, 40864, 8128, 40928, 8224, 40960
            .half 8320, 41024, 8416, 41056, 8544, 41088, 8640, 41152
            .half 8736, 41184, 8832, 41216, 8960, 41280, 9056, 41312
            .half 9152, 41344, 9280, 41376, 9376, 41408, 9504, 41440
            .half 9600, 41472, 9728, 41504, 9824, 41504, 9952, 41536
            .half 10048, 41568, 10176, 41600, 10272, 41600, 10400, 41632
            .half 10496, 41664, 10624, 41664, 10752, 41696, 10848, 41696
            .half 10976, 41696, 11104, 41728, 11232, 41728, 11328, 41728
            .half 11456, 41728, 11584, 41728, 11712, 41760, 11840, 41760

VKC:        .half 1, 0x8000, 0, 0, 0, 0, 0, 0

    .bss
    .balign 16
VST:        .dcb.b 384      # the voices' states: buf[19] doubled, old, older, pad[3]
LOUT:       .dcb.b 128      # the job's last group's output, per voice
LG:         .dcb.b 16       # ... and that group's number (0xFFFF: none)
HDR:        .dcb.b 32       # the window's voice headers: entries, mask, pieces, spans
CUR:        .dcb.b 48       # per voice: the entry cursor, then (at +16) the piece cursor, (at +32) the span cursor
ENT:        .dcb.b 256      # the voice's entries in the window (16 at most)
PCS:        .dcb.b 128      # the voice's pieces in the window (8 at most)
REC:        .dcb.b 192      # the voice's records of the window, from its spans: ob[32], ow[32], e32[32]
DEC:        .dcb.b 752      # the decoded buffer's states, 16 samples apart (state 22 and its 24 zeroed at most)
SUMS:       .dcb.b 256      # the window's sums: ml[32], mr[32], el[32], er[32]
SPN:        .dcb.b 256      # the voice's spans in the window (32 at most)
VARS:       .dcb.b 16       # 0 the job's last group

    .text

#define vz      $v01
#define vk      $v02
#define vb0     $v03
#define vb1     $v04
#define vb2     $v05
#define vb3     $v06
#define vw0     $v07
#define vw1     $v08
#define vw2     $v09
#define vw3     $v10
#define ve      $v11
#define vs      $v12
#define vt      $v13
#define vo      $v14
#define vp      $v15
#define vml     $v16
#define vmr     $v17
#define vel     $v18
#define ver     $v19
#define vn      $v20

    # Scalar registers held across the job (gp is rspq's; ra2 is sp, rsp.inc)
    #define nsamp     s5        /* the job's samples */
    #define voice     s6
    #define win       s7
    #define plan      s8        /* RDRAM: the plan */
    #define sums      k0        /* RDRAM: the frame's sums */
    #define nwin      k1
    #define kb        t8        /* the voice's current state, as a byte offset in DEC */
    #define nent      t9        /* entries left */
    #define mask      v0        /* the voice's groups with sound, shifted as they are done */
    #define npcs      v1        /* its pieces in the window */
    #define vst       s3        /* DMEM: the voice's state */
    #define dold      a2        /* the decoder's history */
    #define dolder    a3

    ###########################################################################
    # DspCmd_Voices
    ###########################################################################
    .func DspCmd_Voices
DspCmd_Voices:
    li t0, 0xFFFFFF
    and plan, a0, t0                        # the command's id is in the top byte
    move sums, a1
    move nsamp, a2
    addiu nwin, nsamp, 31
    srl nwin, 5
    vxor vz, vz, vz
    li t0, %lo(VKC)
    lqv vk, 0, t0
    addiu t0, nsamp, -1
    srl t0, 3
    sw t0, %lo(VARS) + 0                    # the job's last group

    li t0, VST_OFF
    addu s0, plan, t0
    li s4, %lo(VST)
    jal DMAIn
    li t0, DMA_SIZE(384, 1)

    li t0, %lo(CUR)
    sqv vz, 0x00, t0
    sqv vz, 0x10, t0
    sqv vz, 0x20, t0
    li t0, %lo(LOUT)
    sqv vz, 0x00, t0
    sqv vz, 0x10, t0
    sqv vz, 0x20, t0
    sqv vz, 0x30, t0
    sqv vz, 0x40, t0
    sqv vz, 0x50, t0
    sqv vz, 0x60, t0
    sqv vz, 0x70, t0
    vnxor vt, vz, vz                        # all ones: no last group yet
    sqv vt, 0x80, t0                        # LG follows LOUT

    li win, 0
WinLoop:
    li t0, HDR_OFF
    addu s0, plan, t0
    sll t1, win, 5
    addu s0, t1
    li s4, %lo(HDR)
    jal DMAIn
    li t0, DMA_SIZE(32, 1)
    li t0, %lo(SUMS)
    sqv vz, 0x00, t0
    sqv vz, 0x10, t0
    sqv vz, 0x20, t0
    sqv vz, 0x30, t0
    sqv vz, 0x40, t0
    sqv vz, 0x50, t0
    sqv vz, 0x60, t0
    sqv vz, 0x70, t0
    sqv vz, 0x80, t0
    sqv vz, 0x90, t0
    sqv vz, 0xA0, t0
    sqv vz, 0xB0, t0
    sqv vz, 0xC0, t0
    sqv vz, 0xD0, t0
    sqv vz, 0xE0, t0
    sqv vz, 0xF0, t0

    li voice, 0
VoiceLoop:
    sll t0, voice, 2
    lbu nent, %lo(HDR) + 0(t0)
    lbu mask, %lo(HDR) + 1(t0)
    lbu npcs, %lo(HDR) + 2(t0)
    or t1, nent, mask
    beqz t1, NextVoice
    nop
    # the voice's state as state 0 (its 19 samples, then old, older and pad, which nothing reads)
    sll t0, voice, 5
    sll t1, voice, 4
    addu vst, t0, t1
    addiu vst, %lo(VST)
    li t0, %lo(DEC)
    lqv vt, 0x00, vst
    sqv vt, 0x00, t0
    lqv vt, 0x10, vst
    sqv vt, 0x10, t0
    lqv vt, 0x20, vst
    sqv vt, 0x20, t0
    lh dold, 38(vst)
    lh dolder, 40(vst)
    beqz nent, Sound
    li kb, 0

    # ---- the window's entries, from the voice's list at its cursor ----
    sll t0, voice, 11
    sll t1, voice, 9
    addu t0, t1                             # voice * 2560
    li t1, ENT_OFF
    addu t0, t1
    addu s0, plan, t0
    sll t0, voice, 1
    lhu t1, %lo(CUR)(t0)
    addu t3, t1, nent
    sh t3, %lo(CUR)(t0)
    sll t1, 4
    addu s0, t1
    sll t0, nent, 4
    addiu t0, -1
    jal DMAIn
    li s4, %lo(ENT)
    li s1, %lo(ENT)
EntLoop:
    lbu t0, 0(s1)
    bnez t0, EntKon
    addiu kb, 32                            # a block: the next state
    jal Decode
    nop
    b EntNext
    nop
EntKon:
    addiu kb, 32                            # a key-on: two states on, 24 samples zeroed
    addiu t0, kb, %lo(DEC)
    sqv vz, 0x00, t0
    sqv vz, 0x10, t0
    sqv vz, 0x20, t0
EntNext:
    addiu nent, -1
    bgtz nent, EntLoop
    addiu s1, 16
    # the last state is the voice's for the next window
    addiu t0, kb, %lo(DEC)
    lqv vt, 0x00, t0
    sqv vt, 0x00, vst
    lqv vt, 0x10, t0
    sqv vt, 0x10, vst
    lqv vt, 0x20, t0
    sqv vt, 0x20, vst
    sh dold, 38(vst)
    sh dolder, 40(vst)

Sound:
    beqz mask, NextVoice
    nop
    # ---- the window's records from its spans; every lane no span reaches stays 0, 0, 0 ----
    li t0, %lo(REC)
    sqv vz, 0x00, t0
    sqv vz, 0x10, t0
    sqv vz, 0x20, t0
    sqv vz, 0x30, t0
    sqv vz, 0x40, t0
    sqv vz, 0x50, t0
    sqv vz, 0x60, t0
    sqv vz, 0x70, t0
    sqv vz, 0x80, t0
    sqv vz, 0x90, t0
    sqv vz, 0xA0, t0
    sqv vz, 0xB0, t0
    sll t3, voice, 2
    lbu s1, %lo(HDR) + 3(t3)                # spans (at least one: the mask is theirs)
    sll t0, voice, 12
    sll t1, voice, 7
    addu t0, t1
    sll t1, voice, 6
    addu t0, t1                             # voice * 4288
    addu s0, plan, t0
    sll t0, voice, 1
    lhu t1, %lo(CUR) + 32(t0)
    addu t3, t1, s1
    sh t3, %lo(CUR) + 32(t0)
    sll t1, 3
    addu s0, t1
    sll t0, s1, 3
    addiu t0, -1
    jal DMAIn
    li s4, %lo(SPN)
    li t4, %lo(SPN)
SpanLoop:
    lhu t0, 0(t4)                           # the first lane | (lanes - 1) << 5 | state << 10 | release << 15
    lhu t1, 2(t4)                           # the counter at the first lane
    lhu t2, 4(t4)                           # the pitch
    lhu a0, 6(t4)                           # the envelope at the first lane
    andi t5, t0, 31
    sll t5, 1
    addiu t5, %lo(REC)                      # the first lane's ob
    srl t6, t0, 5
    andi t6, 31                             # lanes - 1
    srl t7, t0, 10
    andi t7, 31
    sll t7, 5                               # 32 * state
    srl a1, t0, 15                          # release
LaneLoop:
    srl t0, t1, 11
    andi t0, 0x1e
    addu t0, t7
    sh t0, 0(t5)                            # ob: 32 * state + 2 * (counter >> 12)
    srl t3, t1, 2
    andi t3, 0x3fc
    sh t3, 64(t5)                           # ow: 4 * ((counter >> 4) & 0xff)
    sll t0, a0, 5
    sh t0, 128(t5)                          # e32
    addu t1, t2                             # the counter steps
    srl t0, t1, 16                          # past 0xffff: the next block, the next state (32 bytes on)
    sll t0, 5
    addu t7, t0
    andi t1, 0xffff
    beqz a1, 1f
    addiu t5, 2
    addiu a0, -8                            # a release step, down to 0
    sra t0, a0, 31
    nor t0, t0, zero
    and a0, t0
1:  bnez t6, LaneLoop
    addiu t6, -1
    addiu s1, -1
    bgtz s1, SpanLoop
    addiu t4, 8
    # ---- its pieces ----
    li t0, PCS_OFF
    addu s0, plan, t0
    sll t0, voice, 10
    addu s0, t0                             # voice * 1024
    sll t0, voice, 1
    lhu t1, %lo(CUR) + 16(t0)
    addu t3, t1, npcs
    sh t3, %lo(CUR) + 16(t0)
    sll t1, 4
    addu s0, t1
    sll t0, npcs, 4
    addiu t0, -1
    jal DMAIn
    li s4, %lo(PCS)

    li s2, 0                                # group * 16
GroupLoop:
    andi t0, mask, 1
    beqz t0, NextGroup
    srl mask, 1
    jal Group
    nop
    sll t0, win, 2
    srl t1, s2, 4
    addu t0, t1                             # the group's number in the job
    lw t1, %lo(VARS) + 0
    bne t0, t1, 1f
    sll t1, voice, 4
    addiu t1, %lo(LOUT)
    sqv vo, 0, t1                           # the job's last group: its output
    sll t1, voice, 1
    sh t0, %lo(LG)(t1)
1:  jal Pieces
    nop
NextGroup:
    addiu s2, 16
    li t0, 64
    bne s2, t0, GroupLoop
    nop

NextVoice:
    addiu voice, 1
    li t0, 8
    bne voice, t0, VoiceLoop
    nop

    # ---- the window's sums out ----
    sll t0, win, 6
    addu s0, sums, t0
    li s4, %lo(SUMS)
    li t1, SUMS_PITCH
    jal DMAOut
    li t0, DMA_SIZE(64, 4)
    addiu win, 1
    bne win, nwin, WinLoop
    nop

    # ---- the voices' states and the last outputs out ----
    li t0, VST_OFF
    addu s0, plan, t0
    li s4, %lo(VST)
    jal DMAOut
    li t0, DMA_SIZE(384, 1)
    li t0, LOUT_OFF
    addu s0, plan, t0
    li s4, %lo(LOUT)
    jal DMAOut
    li t0, DMA_SIZE(144, 1)
    j RSPQ_Loop
    nop
    .endfunc

    ###########################################################################
    # Group: the output of the group's eight samples
    #   in   s2 group * 16; REC, DEC
    #   out  vo
    ###########################################################################
    .func Group
Group:
    li t4, %lo(REC)
    addu t4, s2                             # the group's ob; its ow at +64, its e32 at +128
    li t5, %lo(DEC)
    li t6, %lo(PT)
    li t7, %lo(PT) + 1020
    .irp j, 0, 1, 2, 3, 4, 5, 6, 7
    lhu t0, (2 * \j)(t4)
    lhu t1, (64 + 2 * \j)(t4)
    addu t0, t5
    addu t2, t6, t1                         # PT[o]
    subu t3, t7, t1                         # PT[255 - o]
    lsv vb0.e\j, 0, t0
    lsv vb1.e\j, 2, t0
    lsv vb2.e\j, 4, t0
    lsv vb3.e\j, 6, t0
    lsv vw3.e\j, 0, t2
    lsv vw2.e\j, 2, t2
    lsv vw0.e\j, 0, t3
    lsv vw1.e\j, 2, t3
    .endr
    lqv ve, 128, t4
    vmudm vt, vb0, vw0
    vsar vs, COP2_ACC_MD
    vmudm vt, vb1, vw1
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    vmudm vt, vb2, vw2
    vsar vt, COP2_ACC_MD
    vaddc vs, vs, vt
    vmudm vt, vb3, vw3
    vmadh vs, vs, vk.e0                     # the first three's sum added; the clamp
    vmudm vs, vs, vk.e1                     # >> 1
    jr ra
    vmudm vo, vs, ve                        # * envelope >> 11
    .endfunc

    ###########################################################################
    # Pieces: the group's output into the window's sums, per piece over its lanes
    #   in   s2 group * 16, vo, npcs pieces in PCS
    ###########################################################################
    .func Pieces
Pieces:
    li t5, %lo(SUMS)
    addu t5, s2
    lqv vml, 0x00, t5
    lqv vmr, 0x40, t5
    lqv vel, 0x80, t5
    lqv ver, 0xC0, t5
    srl t6, s2, 1                           # the group's first lane
    addiu t7, t6, 8                         # its end
    li t4, %lo(PCS)
    move t3, npcs
PieceLoop:
    lbu t0, 0(t4)                           # the piece's first lane
    addiu t3, -1
    beqz t3, 1f
    li t1, 32                               # the last piece ends with the window
    lbu t1, 16(t4)                          # the others where the next one starts
1:  sltu t2, t0, t6
    beqz t2, 2f
    nop
    move t0, t6
2:  sltu t2, t7, t1
    beqz t2, 2f
    nop
    move t1, t7
2:  sltu t2, t0, t1
    beqz t2, PieceNext                      # none of the group's lanes
    nop
    sub t0, t6
    sub t1, t6
    li a0, 1
    sllv a1, a0, t1
    addiu a1, -1
    sllv a0, a0, t0
    addiu a0, -1
    xor a0, a1                              # the lanes, as VCC's bits
    ctc2 a0, COP2_CTRL_VCC
    ldv vp.e0, 8, t4                        # vl_hi, vl_lo, vr_hi, vr_lo
    lbu t2, 1(t4)                           # echo
    vmudh vn, vml, vk.e0
    vmadh vn, vo, vp.e0
    vmadm vn, vo, vp.e1
    vmrg vml, vn, vml
    vmudh vn, vmr, vk.e0
    vmadh vn, vo, vp.e2
    vmadm vn, vo, vp.e3
    beqz t2, PieceNext
    vmrg vmr, vn, vmr
    vmudh vn, vel, vk.e0
    vmadh vn, vo, vp.e0
    vmadm vn, vo, vp.e1
    vmrg vel, vn, vel
    vmudh vn, ver, vk.e0
    vmadh vn, vo, vp.e2
    vmadm vn, vo, vp.e3
    vmrg ver, vn, ver
PieceNext:
    bnez t3, PieceLoop
    addiu t4, 16
    sqv vml, 0x00, t5
    sqv vmr, 0x40, t5
    sqv vel, 0x80, t5
    jr ra
    sqv ver, 0xC0, t5
    .endfunc

    ###########################################################################
    # Decode: one sample block, 16 samples doubled to DEC + kb + 6 (after the old block's last 3)
    #   in   s1 the entry (header at 1, data at 8), kb, dold, dolder (updated)
    #   uses t0-t7, s0, s4, a0, a1
    ###########################################################################
    .macro DECODE_LOOP filter
1:  sra t0, t6, 28                          # the next nibble, signed
    sll t6, t6, 4
    srav t0, t0, s4
    sllv t0, t0, a1
    sra t0, t0, 1
    .if \filter == 1
    subu t1, zero, dold                     # old + (-old >> 4)
    sra t1, t1, 4
    addu t0, t1
    addu t0, dold
    .endif
    .if \filter == 2
    subu t1, zero, dold                     # 2 old + ((3 -old) >> 5) - older + (older >> 4)
    sll t2, t1, 1
    addu t1, t2
    sra t1, t1, 5
    addu t0, t1
    sll t2, dold, 1
    addu t0, t2
    subu t0, dolder
    sra t2, dolder, 4
    addu t0, t2
    .endif
    .if \filter == 3
    subu t1, zero, dold                     # 2 old + ((13 -old) >> 6) - older + ((3 older) >> 4)
    sll t2, t1, 3
    sll t3, t1, 2
    addu t2, t3
    addu t1, t2
    sra t1, t1, 6
    addu t0, t1
    sll t2, dold, 1
    addu t0, t2
    subu t0, dolder
    sll t2, dolder, 1
    addu t2, dolder
    sra t2, t2, 4
    addu t0, t2
    .endif
    addu t1, t0, s0                         # in 16 bits when t0 + 0x8000 is
    srl t1, t1, 16
    beqz t1, 2f
    nop
    slt t1, t0, zero                        # the clamp: -32768 or 32767, kept as 0 or 32767 (the same 15 bits)
    xori t1, t1, 1
    subu t0, zero, t1
    andi t0, t0, 0x7FFF
2:  sll t0, t0, 17                          # to 15 bits
    sra t0, t0, 17
    move dolder, dold
    move dold, t0
    sll t1, t0, 1
    sh t1, 0(t5)
    addiu a0, -1
    andi t1, a0, 7
    bnez t1, 1b
    addiu t5, 2
    move t6, t7                             # the second 8 nibbles
    bnez a0, 1b
    nop
    jr ra
    nop
    .endm

    .func Decode
Decode:
    lbu t0, 1(s1)                           # the header
    srl a1, t0, 4                           # shift: n << shift >> 1; 13-15: ((n >> 3) << 13) >> 1
    sltiu t2, a1, 13
    bnez t2, 1f
    li s4, 0
    li s4, 3
    li a1, 13
1:  lw t6, 8(s1)
    lw t7, 12(s1)
    addiu t5, kb, %lo(DEC) + 6
    li s0, 0x8000
    li a0, 16
    andi t0, 0x0C                           # filter * 4
    beqz t0, DecF0
    addiu t0, -4
    beqz t0, DecF1
    addiu t0, -4
    beqz t0, DecF2
    nop
    DECODE_LOOP 3
DecF0:
    DECODE_LOOP 0
DecF1:
    DECODE_LOOP 1
DecF2:
    DECODE_LOOP 2
    .endfunc
