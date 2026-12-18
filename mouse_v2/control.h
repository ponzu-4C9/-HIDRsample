// Mouse control from the PC over the CTRL UART (the Python API talks to this).
//
// The PC sends binary frames; each one is answered with a 16-byte reply.
// Commands that produce a mouse report (move, button, wheel) wait in a queue
// and are sent to the PC's USB side one report at a time by the main loop:
//
//   control_prepare()    main loop asks for the next software report
//   control_submitted()  USB accepted that report
//   control_completed()  the PC has read it -> the command is DONE
//
// This file has no hardware dependency, so the host tests run the same code.
#ifndef HID_CTRL_CONTROL_H
#define HID_CTRL_CONTROL_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "velocity.h"

#define CTRL_BAUD 460800
#define CTRL_FRAME_SIZE 16 // size of every reply, and of every request except VELOCITY (32)
#define CTRL_QUEUE_SIZE 16 // commands waiting for their mouse report

// Request commands.
enum { CTRL_PING=1, CTRL_MOVE, CTRL_DOWN, CTRL_UP, CTRL_WHEEL, CTRL_RELEASE, CTRL_SCALE,
       CTRL_VELOCITY, CTRL_CONNECT, CTRL_TIME, CTRL_TELEMETRY };
// Reply types. ACCEPTED = queued, DONE = finished, ERROR = refused or cancelled.
enum { CTRL_ACCEPTED=0x80, CTRL_DONE, CTRL_ERROR, CTRL_PONG };
// Error codes carried by an ERROR reply.
enum { CTRL_OK=0, CTRL_BAD_CRC, CTRL_BAD_COMMAND, CTRL_BAD_ARGUMENT,
       CTRL_NOT_READY, CTRL_FULL, CTRL_SEQUENCE_CONFLICT, CTRL_TIMEOUT, CTRL_STALE };

typedef struct {
    uint32_t accepted, completed, errors, crc_errors, link_timeouts;
    uint16_t software_buttons; // buttons currently held down by software
    uint8_t queued;
    bool ready;                // the C543 mouse is connected through to the PC
    uint16_t mouse_scale;
} control_status_t;

uint16_t control_crc16(const uint8_t *p, unsigned n);
uint32_t control_motion_id(bool software, bool correction);
void control_init(void);
// Give one received UART byte to the frame parser. Returns true if the byte
// belongs to a binary frame, false if it is ordinary text for the command line.
bool control_feed_us(uint8_t byte, uint32_t now_us);
// Hand over received bytes that start with whole, intact frames: those are
// handled at once and their size is returned. Returns 0 when the bytes have to
// go through control_feed_us() one by one (text, a damaged or split frame).
unsigned control_feed_frames(const uint8_t *data, unsigned size, uint32_t now_us);
// Call often: drops half-received frames and cancels everything when the PC
// has been silent for 2 s while commands or held buttons are outstanding.
void control_tick_us(uint32_t now_us);
// Millisecond variants of the two functions above, used by the host tests.
bool control_feed(uint8_t byte, uint32_t now_ms);
void control_tick(uint32_t now_ms);

velocity_t *control_velocity(void);
// Not ready cancels all queued commands and releases software buttons.
void control_set_ready(bool ready);
void control_get_status(control_status_t *out);

// Replies waiting to be written to the UART.
bool control_tx_peek(uint8_t packet[CTRL_FRAME_SIZE]);
void control_tx_pop(void);

// True if a software report should be sent and none is in flight.
bool control_pending(void);
// Apply a scale setting at the head of the command FIFO; DONE means applied.
bool control_apply_scale(uint16_t *factor);
// Fill `report` with the next software report. False if there is none.
bool control_prepare(uint8_t report[9]);
// `remainder` is the software motion that did not fit into the submitted report.
void control_submitted(const uint8_t remainder[9]);
void control_completed(void);
uint16_t control_buttons(void);

// Accept only the C543 Report ID 2 layout actually supported by the encoder.
bool control_mouse_descriptor(const uint8_t *descriptor, size_t length);
#endif
