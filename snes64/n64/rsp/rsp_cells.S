###############################################################################
#
# rsp_cells: decoded 8x8 cells copied into the retained planes (snes64/n64/cells.h; the jobs are plane.h's, S64_PUT_JOBS).
#
# A cell is 8 rows of 8 bytes, a plane's width apart: one DMA with a skip. The CPU's eight uncached stores of it cost
# most of a decoded cell (8 to 14 us on the console); here the CPU only lists it.
#
# Command 0x0, PUT, 16 bytes:
#   w0  jobs (at least 1)
#   w1  RDRAM address of the jobs, 16-byte aligned (read 128 bytes at a time: past the last one to the next multiple)
#   w2  RDRAM address of the images, 64 bytes each, 8-byte aligned
#   w3  RDRAM address of the slab, 8-byte aligned
# A job: bits 0-19 the cell's offset from the slab over 8, bit 20 the plane's width (0: 256 bytes, 1: 512), bits 21-31
# its image. Returns with the DMA idle: a following command may start the RDP on the texels.
#
# The DMA engine runs its transfers in order, one waiting behind the one running, so an image may come in behind the
# last cell going out of the same place, and a cell go out behind its image coming in, with no wait between.
#
###############################################################################

#include <rsp_queue.inc>

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand CellsCmd_Put, 16         # 0x0
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
PAD:    .long 0, 0
RSPQ_EndSavedState

    .bss
    .balign 16
JOBS:   .dcb.b 128
IMAGE:  .dcb.b 64

    .text

    .func CellsCmd_Put
CellsCmd_Put:
    #define left  s5
    #define cur   s6
    #define at_   s7
    #define job   s8
    #define img   t3
    andi left, a0, 0xFFFF
    li cur, -1
PutChunk:
    move s0, a1
    li s4, %lo(JOBS)
    jal DMAIn                                   # (waits for the cells going out too)
    li t0, DMA_SIZE(128, 1)
    addiu a1, 128
    li at_, %lo(JOBS)
PutJob:
    lw job, 0(at_)
    srl img, job, 21
    beq img, cur, PutOut
    sll s0, img, 6
    move cur, img
    addu s0, a2
    li s4, %lo(IMAGE)
    jal DMAInAsync
    li t0, DMA_SIZE(64, 1)
PutOut:
    sll s0, job, 12
    srl s0, 9                                   # bits 0-19, times 8
    addu s0, a3
    srl t1, job, 20
    andi t1, 1
    addiu t1, 1
    sll t1, 8                                   # the plane's width: the DMA's pitch
    li s4, %lo(IMAGE)
    jal DMAOutAsync
    li t0, DMA_SIZE(8, 8)
    addiu left, -1
    beqz left, PutDone
    addiu at_, 4
    li t0, %lo(JOBS) + 128
    bne at_, t0, PutJob
    nop
    b PutChunk
    nop
PutDone:
    jal DMAWaitIdle
    nop
    j RSPQ_Loop
    nop
    #undef left
    #undef cur
    #undef at_
    #undef job
    #undef img
    .endfunc
