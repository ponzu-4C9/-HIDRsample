// Shared between j2_device.c and j2_front.S (only preprocessor definitions
// may be visible to the assembler).
#ifndef J2_FRONT_H
#define J2_FRONT_H

// What j2_front() found and did.
#define J2_KIND_NOTHING 0       // no byte arrived at all; nothing re-armed
#define J2_KIND_GARBAGE 1       // bad SYNC, packet ended early or never ended; nothing re-armed
#define J2_KIND_OTHER 2         // DATA or special PID where a token was expected; nothing re-armed
#define J2_KIND_HANDSHAKE 3     // ACK/NAK/STALL from the host; receiver re-armed
#define J2_KIND_TOKEN 4         // SOF, SETUP or OUT; receiver re-armed
#define J2_KIND_IN_OTHER 5      // IN for another address or endpoint; receiver re-armed
#define J2_KIND_IN_HANDSHAKE 6  // IN for us: NAK or STALL is being sent
#define J2_KIND_IN_DATA 7       // IN for us: the armed packet is being sent

// j2_data_ack() result flags, above the 16-bit byte count.
#define J2_DATA_ENDED (1 << 16) // an end of packet was seen
#define J2_DATA_GOOD (1 << 17)  // SYNC, length and CRC16 are right
#define J2_DATA_SENT (1 << 18)  // a handshake is being sent

// Layout of in_ep_t (j2_device.c checks it).
#define J2_EP_TOK 0
#define J2_EP_ARMED 4
#define J2_EP_ENC 8
#define J2_EP_ENC_LEN 12
#define J2_EP_HANDSHAKE 16
#define J2_EP_SHIFT 5           // 32 bytes each
#define J2_EP_COUNT_ASM 4

#define J2_RX_MAX 68            // SYNC, PID, 64 bytes, CRC16
#define J2_RX_PROGRAM_OFFSET 22 // where the decoder program sits in PIO1 (j2_init checks it)

// Polls (seven CPU cycles each) allowed for the next byte, the end of packet,
// the start of a DATA packet and the next byte inside one.
#define J2_BYTE_POLLS 40
#define J2_EOP_POLLS 40
#define J2_SOP_POLLS 40
#define J2_GAP_POLLS 40

// Extra cycles before an IN token is answered and before a DATA packet is
// acknowledged (see the timing notes in j2_front.S).
#ifndef J2_IN_NOPS
#define J2_IN_NOPS 0
#endif
#ifndef J2_ACK_NOPS
#define J2_ACK_NOPS 0
#endif

#ifndef __ASSEMBLER__
#include <stdint.h>
// Receive the start of the next packet and do everything that cannot wait.
// first_polls: polls allowed for the first byte (at most 255).
// Returns kind | SYNC << 8 | PID << 16 | polls used for the first byte << 24,
// and the 16-bit token payload in the upper half.
uint64_t j2_front(uint32_t first_polls);
// Receive the DATA packet after a SETUP/OUT token into buffer (J2_RX_MAX
// bytes) and send `handshake` (five TX FIFO words) if the packet is good, or
// in any case if `always` is set. Returns the byte count and J2_DATA_* flags.
uint32_t j2_data_ack(uint8_t *buffer, const uint32_t *handshake, uint32_t always);
#endif
#endif
