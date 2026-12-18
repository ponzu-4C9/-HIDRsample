// Time-critical part of the J2 packet handler (see j2_device.c).
//
// Written in assembly because the number of CPU cycles between a bus event
// and the register write that answers it decides whether USB timing is met.
// Compiled C needed 60..95 cycles in these places; a bit time is ten cycles
// at 120 MHz.
//
// Bus timing below counts bit times from the start of a packet. A token is
// 32 bits; its end of packet is SE0 during 32..34 and J during 34..35.
//   - The host may start the next packet (the DATA packet after SETUP/OUT, or
//     the next token after a handshake) two bit times after the J begins: 36.
//   - A device must start its answer between two and 6.5 bit times after the
//     J begins: 36..40.5.
// The PIO edge detector raises the end-of-packet flag 0.8..1.9 bit times into
// the SE0 and then waits until the flag is cleared before it looks for the
// next packet. The decoder also needs a restart, because it counts one more
// bit during the SE0.
//
// Every wait loop takes seven cycles per pass. Cycle counts, from the
// instruction that reads the last byte (counted on the built code, not
// measured on the bus):
//   re-arm after a token or handshake    27, or 11 after the pass that sees the flag
//                                        -> done by 35.7 (token), 19.7 (handshake)
//   IN answered with data                51 + J2_IN_NOPS: DMA trigger at 36.7..37.8,
//                                        packet starts about 38.1..39.5
//   IN answered with NAK/STALL           47 + J2_IN_NOPS: first FIFO word at 36.3..37.4,
//                                        packet starts about 37.3..38.7
//   ACK after a DATA packet              33 + J2_ACK_NOPS from the flag read, flag seen up to 12 later:
//                                        starts 5.1..7.7 bit times after the last data bit (allowed 4..8.5)
#include "hardware/regs/addressmap.h"
#include "hardware/regs/dma.h"
#include "hardware/regs/pio.h"
#include "j2_front.h"

.syntax unified
.cpu cortex-m0plus
.thumb

// J2 uses PIO1: state machine 0 transmits, 1 decodes, 2 detects edges; DMA channel 1.
#define J2_PIO_BASE PIO1_BASE
#define FSTAT PIO_FSTAT_OFFSET
#define RXF PIO_RXF1_OFFSET
#define TXF PIO_TXF0_OFFSET
#define IRQ PIO_IRQ_OFFSET
#define TX_INSTR PIO_SM0_INSTR_OFFSET
#define RX_INSTR PIO_SM1_INSTR_OFFSET
#define RX_EMPTY_SHIFT (PIO_FSTAT_RXEMPTY_LSB + 1 + 1)   // state machine 1's "RX FIFO empty" bit into the carry
#define RX_EOP_SHIFT 3                                   // interrupt flag 2 (end of packet) into the carry
#define RX_RESTART (1 << (PIO_CTRL_SM_RESTART_LSB + 1))  // 0x20
#define RX_FLAGS 30                                      // flags 1..4: everything the receiver uses
#define RX_SET_X 0xe020                                  // PIO instruction "set x, 0"
#define RX_JMP_START J2_RX_PROGRAM_OFFSET                // PIO instruction "jmp <first instruction of the decoder>"
#define CTRL_SET (REG_ALIAS_SET_BITS + PIO_CTRL_OFFSET)  // 0x2000: write-1-to-set alias of CTRL
#define DMA_CH (DMA_BASE + DMA_CH1_READ_ADDR_OFFSET)
#define DMA_READ 0
#define DMA_COUNT_TRIG (DMA_CH1_AL1_TRANS_COUNT_TRIG_OFFSET - DMA_CH1_READ_ADDR_OFFSET)

// Registers kept through j2_front:
//   r7  PIO base            r5  RX_SET_X          r6  CTRL_SET offset
//   r4  polls left          r3  scratch           r12 SYNC byte
//   lr  polls used for the first byte (the return address is on the stack)

// Wait for a received byte and put it into \reg (not r3, r4).
.macro RX_BYTE reg, timeout
1:  subs r4, #1
    beq \timeout
    ldr r3, [r7, #FSTAT]
    lsrs r3, r3, #RX_EMPTY_SHIFT
    bcs 1b
    ldr \reg, [r7, #RXF]
    lsrs \reg, \reg, #24
.endm

// Wait for the end of the packet being received.
.macro WAIT_EOP timeout
    movs r4, #J2_EOP_POLLS
1:  subs r4, #1
    beq \timeout
    ldr r3, [r7, #IRQ]
    lsrs r3, r3, #RX_EOP_SHIFT
    bcc 1b
.endm

// Send the decoder to its first instruction, "set y, 6". y counts the 1 bits
// in a row to find stuffed bits; a packet that ends in 1 bits can leave it at
// 0, and the first bit of the next packet would then be dropped as a stuffed
// bit. Done before the end of packet is awaited, so it costs nothing after it.
// (The extra bit the decoder counts during the SE0 may lower y to 5: harmless,
// because the SYNC pattern starts with a 0 bit, which sets y to 6 again.)
.macro DECODER_TO_START
    movs r3, #RX_INSTR
    movs r4, #RX_JMP_START
    str r4, [r7, r3]
.endm

// Decoder: previous line state J, bit counter cleared. Edge detector: look
// for the next packet. Nine cycles.
.macro REARM
    movs r3, #RX_INSTR
    str r5, [r7, r3]
    movs r3, #RX_RESTART
    str r3, [r7, r6]
    movs r3, #RX_FLAGS
    str r3, [r7, #IRQ]
.endm

// Clear our end-of-packet flag and start the transmitter: "jmp 4, side J"
// (0x1004) drives the bus to J. Nine cycles; uses r3, r4.
.macro TX_START
    movs r3, #1
    str r3, [r7, #IRQ]
    movs r3, #0x10
    lsls r3, r3, #8
    adds r3, #4
    movs r4, #TX_INSTR
    str r3, [r7, r4]
.endm

// Five encoded bytes of a handshake into the eight-entry TX FIFO.
.macro TX_WORDS ptr
    ldr r3, [\ptr, #0]
    str r3, [r7, #TXF]
    ldr r3, [\ptr, #4]
    str r3, [r7, #TXF]
    ldr r3, [\ptr, #8]
    str r3, [r7, #TXF]
    ldr r3, [\ptr, #12]
    str r3, [r7, #TXF]
    ldr r3, [\ptr, #16]
    str r3, [r7, #TXF]
.endm

.macro NOPS count
    .rept \count
    nop
    .endr
.endm

// ---------------------------------------------------------------------------
// uint64_t j2_front(uint32_t first_polls)
// ---------------------------------------------------------------------------
.section .time_critical.j2_front, "ax", %progbits
.global j2_front
.type j2_front, %function
.thumb_func
j2_front:
    push {r4, r5, r6, r7, lr}
    movs r4, r0
    mov lr, r0
    ldr r7, =J2_PIO_BASE
    ldr r5, =RX_SET_X
    ldr r6, =CTRL_SET
    movs r1, #0                     @ PID
    movs r2, #0                     @ token payload
    mov r12, r1                     @ SYNC
    RX_BYTE r0, .Lnothing
    mov r12, r0
    mov r3, lr
    subs r3, r3, r4
    mov lr, r3                      @ polls used for the first byte
    movs r4, #J2_BYTE_POLLS
    RX_BYTE r1, .Lgarbage
    @ PID class in its low two bits: 01 token, 11 data, 10 handshake, 00 special.
    lsls r3, r1, #30
    lsrs r3, r3, #31                @ carry = bit 0, zero flag = bit 1 clear
    bcs .Ltoken_or_data
    beq .Lother
    @ Handshake from the host: only the end of packet follows, and the next
    @ token may come two bit times after it.
    DECODER_TO_START
    WAIT_EOP .Lgarbage
    REARM
    movs r3, #J2_KIND_HANDSHAKE
    b .Lreturn

    @ Exits, placed here so that every conditional branch reaches them.
.Lgarbage:
    movs r3, #J2_KIND_GARBAGE
    b .Lreturn
.Lother:
    movs r3, #J2_KIND_OTHER
    b .Lreturn
.Lnothing:
    movs r3, #J2_KIND_NOTHING
    b .Lreturn
.Lreturn_in:
    movs r1, #0x69
.Lreturn:
    @ r3 kind, r12 SYNC, r1 PID, lr polls, r2 token payload
    lsls r1, r1, #16
    mov r0, r12
    lsls r0, r0, #8
    orrs r0, r1
    orrs r0, r3
    mov r3, lr
    lsls r3, r3, #24
    orrs r0, r3
    movs r1, r2
    pop {r4, r5, r6, r7, pc}

.Ltoken_or_data:
    bne .Lother                     @ 11: a DATA packet nobody asked for
    mov r3, r12
    cmp r3, #0x80
    bne .Lgarbage
    movs r4, #J2_BYTE_POLLS
    RX_BYTE r2, .Lgarbage
    RX_BYTE r0, .Lgarbage
    lsls r0, r0, #8
    orrs r2, r0                     @ address, endpoint, CRC5
    cmp r1, #0x69
    beq .Lin
    @ SOF, SETUP or OUT. After SETUP/OUT the DATA packet follows at once.
    DECODER_TO_START
    WAIT_EOP .Lgarbage
    REARM
    movs r3, #J2_KIND_TOKEN
    b .Lreturn

.Lin:
    lsrs r0, r2, #7
    movs r3, #15
    ands r0, r3                     @ endpoint number
    cmp r0, #(J2_EP_COUNT_ASM - 1)
    bhi .Lin_other
    lsls r0, r0, #J2_EP_SHIFT
    ldr r3, =j2_in_ep
    adds r0, r0, r3
    ldr r3, [r0, #J2_EP_TOK]
    cmp r3, r2                      @ our address, right CRC5?
    bne .Lin_other
    ldr r3, [r0, #J2_EP_ARMED]
    cmp r3, #0
    beq .Lin_handshake
    @ Send the armed packet through the DMA channel.
    ldr r1, [r0, #J2_EP_ENC]
    ldr r0, [r0, #J2_EP_ENC_LEN]
    ldr r6, =DMA_CH
    WAIT_EOP .Lgarbage_in
    NOPS J2_IN_NOPS
    TX_START
    str r1, [r6, #DMA_READ]
    str r0, [r6, #DMA_COUNT_TRIG]
    movs r3, #J2_KIND_IN_DATA
    b .Lreturn_in

.Lin_handshake:
    ldr r1, [r0, #J2_EP_HANDSHAKE]  @ NAK or STALL
    WAIT_EOP .Lgarbage_in
    NOPS J2_IN_NOPS
    TX_START
    TX_WORDS r1
    movs r3, #J2_KIND_IN_HANDSHAKE
    b .Lreturn_in

.Lin_other:
    DECODER_TO_START
    WAIT_EOP .Lgarbage_in
    REARM
    movs r3, #J2_KIND_IN_OTHER
    b .Lreturn_in

.Lgarbage_in:
    movs r1, #0x69
    b .Lgarbage

.ltorg
.size j2_front, . - j2_front

// ---------------------------------------------------------------------------
// uint32_t j2_data_ack(uint8_t *buffer, const uint32_t *handshake, uint32_t always)
// ---------------------------------------------------------------------------
// r0 buffer, r1 byte count, r2 CRC16, r5 CRC table, r12 handshake, lr "always"
.section .time_critical.j2_data_ack, "ax", %progbits
.global j2_data_ack
.type j2_data_ack, %function
.thumb_func
j2_data_ack:
    push {r4, r5, r6, r7, lr}
    mov r12, r1
    mov lr, r2
    ldr r7, =J2_PIO_BASE
    ldr r5, =crc16_tbl
    movs r1, #0
    ldr r2, =0xffff
    movs r4, #J2_SOP_POLLS
.Ldata_loop:
    ldr r3, [r7, #FSTAT]
    lsrs r3, r3, #RX_EMPTY_SHIFT
    bcs .Ldata_empty
    ldr r3, [r7, #RXF]
    lsrs r3, r3, #24
    cmp r1, #J2_RX_MAX
    bhs 1f
    strb r3, [r0, r1]
1:  cmp r1, #2
    blo 2f
    eors r3, r2                     @ CRC16 over everything after SYNC and PID
    uxtb r3, r3
    lsls r3, r3, #1
    ldrh r3, [r5, r3]
    lsrs r2, r2, #8
    eors r2, r3
2:  adds r1, #1
    movs r4, #J2_GAP_POLLS
    b .Ldata_loop
.Ldata_empty:
    ldr r3, [r7, #IRQ]
    lsrs r3, r3, #RX_EOP_SHIFT
    bcs .Ldata_ended
    subs r4, #1
    bne .Ldata_loop
    movs r2, #0                     @ the packet never came or never ended
    b .Ldata_return
.Ldata_ended:
    ldr r3, =0xb001                 @ what a correct payload plus CRC leaves
    cmp r2, r3
    bne .Ldata_bad
    cmp r1, #4
    blo .Ldata_bad
    cmp r1, #J2_RX_MAX
    bhi .Ldata_bad
    ldrb r3, [r0, #0]
    cmp r3, #0x80
    bne .Ldata_bad
    movs r2, #((J2_DATA_ENDED | J2_DATA_GOOD) >> 16)
.Ldata_send:
    mov r6, r12
    NOPS J2_ACK_NOPS
    TX_START
    TX_WORDS r6
    adds r2, #(J2_DATA_SENT >> 16)
    b .Ldata_return
.Ldata_bad:
    movs r2, #(J2_DATA_ENDED >> 16)
    mov r3, lr
    cmp r3, #0
    bne .Ldata_send
.Ldata_return:
    lsls r2, r2, #16
    orrs r1, r2
    movs r0, r1
    pop {r4, r5, r6, r7, pc}

.ltorg
.size j2_data_ack, . - j2_data_ack
