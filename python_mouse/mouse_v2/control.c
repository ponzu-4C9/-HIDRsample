#include "control.h"
#include "telemetry.h"
#include "mouse_report.h"
#include "prof.h"
#include <string.h>

// Frame layout. All values are little endian.
//
// Request, 16 bytes (kind 1):
//   0..1 magic A5 5A | 2 kind | 3 command | 4..7 sequence (never 0)
//   8..9 argument a | 10..11 argument b | 12..13 zero | 14..15 CRC
// Request, 32 bytes (kind 2, VELOCITY only):
//   0..7 as above | 8..11 vx | 12..15 vy (float) | 16..19 time to live, us
//   20..23 acceleration (float) | 24..27 session | 28..29 zero | 30..31 CRC
// Reply, always 16 bytes (kind 1):
//   0..7 as the request, with the reply type in byte 3
//   8..9 error code | 10..11 queued commands | 12..13 PONG id | 14..15 CRC
//
// The CRC is CRC-16/CCITT-FALSE over everything between the magic and the CRC.
enum { MAGIC_0 = 0xa5, MAGIC_1 = 0x5a };
enum { KIND_SHORT = 1, KIND_LONG = 2 };
enum { SHORT_FRAME = 16, LONG_FRAME = 32 };
// Byte positions in a frame.
enum { AT_KIND = 2, AT_COMMAND = 3, AT_SEQUENCE = 4 };
enum { AT_A = 8, AT_B = 10, AT_SHORT_ZERO = 12 };
enum { AT_VX = 8, AT_VY = 12, AT_TTL = 16, AT_ACCEL = 20, AT_SESSION = 24, AT_LONG_ZERO = 28 };
enum { AT_REPLY_ERROR = 8, AT_REPLY_QUEUED = 10, AT_REPLY_PONG_ID = 12, AT_REPLY_CRC = 14 };
#define PONG_ID 0x1250 // protocol id; the lowest bit reports "ready"
#define FRAME_GAP_US 50000 // a frame whose bytes pause this long is dropped
#define LINK_TIMEOUT_US 2000000 // PC silent this long: cancel everything

#define EVENT_CAP 64
#define HISTORY_CAP 64

// Every accepted request is remembered by sequence number. A repeated request
// (the PC resends when a reply is lost) gets the recorded answer again and is
// not executed twice.
typedef struct {
    uint8_t request[32], response, error;
    bool pending; // still in the command queue; such an entry is not reused
} history_t;
typedef struct {
    uint8_t history;
} command_t; // index into history[]
static history_t history[HISTORY_CAP];
static uint8_t history_next;
// The same sequence numbers again (0 = unused entry), packed for the search
// that every request goes through, and the largest one among them. Requests
// normally arrive with rising numbers, and one above the largest cannot be a
// repeat: then there is nothing to search.
static uint32_t history_sequence[HISTORY_CAP];
static uint32_t history_largest;

// Commands waiting for their mouse report, oldest at `head`.
static command_t commands[CTRL_QUEUE_SIZE];
static unsigned head, count;

// Replies waiting for the UART, oldest at `event_head`.
static uint8_t events[EVENT_CAP][16];
static unsigned event_head, event_count;

// Frame being received.
static uint8_t rx[32];
static unsigned rx_used;
static uint32_t last_byte, last_contact; // us: last UART byte, last valid request

// Progress of the report belonging to the command at `head`.
//   active            a software report is in flight to the PC
//   release_pending   an all-buttons-up report must be sent (after a cancel)
//   *_release         the prepared / in-flight report is that release report
//   partial           the command's motion did not fit; `remaining` goes next
static bool active, active_release, prepared_release, release_pending;
static uint16_t prepared_buttons;
static uint8_t remaining[MOUSE_REPORT_SIZE];
static bool partial;

static control_status_t status;
static velocity_t velocity;
static uint32_t velocity_session, velocity_sequence;

velocity_t *control_velocity(void) { return &velocity; }

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
// Sequence number of a request frame.
static uint32_t sequence_of(const uint8_t *p) { return u32(p + AT_SEQUENCE); }
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
// CRC-16/CCITT-FALSE, one table look-up per byte. The table is built on first
// use and lives in RAM, where reading it never waits for the flash.
static uint16_t crc_table[256];
static void crc_table_build(void) {
    for (unsigned byte = 0; byte < 256; ++byte) {
        uint16_t crc = (uint16_t)(byte << 8);
        for (unsigned i = 0; i < 8; ++i) crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
        crc_table[byte] = crc;
    }
}
uint16_t control_crc16(const uint8_t *p, unsigned n) {
    if (!crc_table[1]) crc_table_build();
    uint32_t crc = 0xffff;
    while (n--) crc = ((crc << 8) & 0xff00) ^ crc_table[(crc >> 8) ^ *p++];
    return (uint16_t)crc;
}

// Queue a reply to `request`.
static void emit(const uint8_t *request, uint8_t type, uint8_t error) {
    // Admission below reserves an event for every pending completion.
    if (event_count >= EVENT_CAP) return;
    uint8_t *p = events[(event_head + event_count++) % EVENT_CAP];
    memset(p, 0, 16);
    p[0] = MAGIC_0;
    p[1] = MAGIC_1;
    p[AT_KIND] = KIND_SHORT;
    p[AT_COMMAND] = type;
    memcpy(p + AT_SEQUENCE, request + AT_SEQUENCE, 4);
    put16(p + AT_REPLY_ERROR, error);
    put16(p + AT_REPLY_QUEUED, (uint16_t)count);
    put16(p + AT_REPLY_PONG_ID, type == CTRL_PONG ? (uint16_t)(PONG_ID | status.ready) : 0);
    put16(p + AT_REPLY_CRC, control_crc16(p + AT_KIND, 12));
}
static void reject(const uint8_t *p, uint8_t error) {
    ++status.errors;
    emit(p, CTRL_ERROR, error);
}

void control_init(void) {
    memset(history, 0, sizeof(history));
    memset(history_sequence, 0, sizeof(history_sequence));
    memset(&status, 0, sizeof(status));
    history_next = 0;
    history_largest = 0;
    crc_table_build();
    head = count = event_head = event_count = rx_used = 0;
    last_byte = last_contact = 0;
    active = active_release = prepared_release = release_pending = false;
    prepared_buttons = 0;
    partial = false;
    mouse_report_idle(0, remaining);
    status.mouse_scale = MOUSE_SCALE_UNIT;
    velocity_stop(&velocity);
    velocity_session = velocity_sequence = 0;
}

// Answer every queued command with `error` and let go of software buttons.
static void cancel_commands(uint8_t error) {
    while (count) {
        history_t *h = &history[commands[head].history];
        h->response = CTRL_ERROR;
        h->error = error;
        h->pending = false;
        head = (head + 1) % CTRL_QUEUE_SIZE;
        --count;
        reject(h->request, error);
    }
    active = false;
    partial = false;
    if (status.software_buttons || active_release) release_pending = true;
    active_release = false;
    status.software_buttons = 0;
}

void control_set_ready(bool ready) {
    if (!ready) velocity_stop(&velocity);
    if (status.ready && !ready) cancel_commands(CTRL_NOT_READY);
    status.ready = ready;
}

void control_tick(uint32_t now_ms) { control_tick_us(now_ms * 1000); }
void control_tick_us(uint32_t now_us) {
    velocity_tick(&velocity, now_us);
    if (rx_used && (uint32_t)(now_us - last_byte) > FRAME_GAP_US) rx_used = 0;
    if ((count || status.software_buttons || active) && (uint32_t)(now_us - last_contact) > LINK_TIMEOUT_US) {
        ++status.link_timeouts;
        cancel_commands(CTRL_TIMEOUT);
    }
}

// Handle one complete frame `p` of `length` bytes. `crc_ok`: its CRC is right.
static void dispatch(const uint8_t *p, unsigned length, uint32_t now_us, bool crc_ok) {
    // 1. Is the frame well formed?
    if (!crc_ok) {
        ++status.crc_errors;
        reject(p, CTRL_BAD_CRC);
        return;
    }
    if (p[AT_KIND] == KIND_SHORT && (p[AT_COMMAND] == CTRL_TIME || p[AT_COMMAND] == CTRL_TELEMETRY)) {
        if (!sequence_of(p)) reject(p, CTRL_BAD_ARGUMENT);
        else if (!telemetry_request(p)) reject(p, CTRL_FULL);
        return;
    }
    bool is_velocity = p[AT_KIND] == KIND_LONG && p[AT_COMMAND] == CTRL_VELOCITY;
    if (!is_velocity && (p[AT_KIND] != KIND_SHORT || p[AT_COMMAND] < CTRL_PING ||
                         p[AT_COMMAND] > CTRL_CONNECT || p[AT_COMMAND] == CTRL_VELOCITY)) {
        reject(p, CTRL_BAD_COMMAND);
        return;
    }
    if (!sequence_of(p) || (!is_velocity && u16(p + AT_SHORT_ZERO))) {
        reject(p, CTRL_BAD_ARGUMENT);
        return;
    }
    int16_t a = (int16_t)u16(p + AT_A), b = (int16_t)u16(p + AT_B);
    bool valid = is_velocity                 ? !u16(p + AT_LONG_ZERO) :
                 p[AT_COMMAND] == CTRL_MOVE  ? (a != -32768 && b != -32768) :
                 p[AT_COMMAND] == CTRL_SCALE ? (a >= 0 && !b) :
                 p[AT_COMMAND] == CTRL_WHEEL ? (a >= -MOUSE_WHEEL_LIMIT && a <= MOUSE_WHEEL_LIMIT &&
                                                b >= -MOUSE_WHEEL_LIMIT && b <= MOUSE_WHEEL_LIMIT) :
                 (p[AT_COMMAND] == CTRL_DOWN || p[AT_COMMAND] == CTRL_UP) ? (a >= 1 && a <= 16 && !b) :
                                                                            (!a && !b);
    if (!valid) {
        reject(p, CTRL_BAD_ARGUMENT);
        return;
    }
    last_contact = now_us;

    // 2. Commands answered at once, without history.
    if (p[AT_COMMAND] == CTRL_PING) {
        emit(p, CTRL_PONG, 0);
        return;
    }
    // CONNECT establishes a velocity session. Retransmitting the same handshake
    // neither resets sequence freshness nor changes a running command.
    if (p[AT_COMMAND] == CTRL_CONNECT) {
        if (velocity_session != sequence_of(p)) {
            velocity_stop(&velocity);
            telemetry_connect();
            velocity_session = sequence_of(p);
            velocity_sequence = 0;
        }
        emit(p, CTRL_DONE, 0);
        return;
    }

    // 3. A repeated request gets its recorded answer and is not run again.
    const uint32_t sequence = sequence_of(p);
    if (sequence <= history_largest) {
        for (unsigned i = 0; i < HISTORY_CAP; ++i) {
            if (history_sequence[i] != sequence) continue;
            const history_t *h = &history[i];
            if (memcmp(h->request, p, length)) reject(p, CTRL_SEQUENCE_CONFLICT);
            else emit(p, h->response, h->error);
            return;
        }
    }

    // 4. Can it be accepted now?
    float vx = 0, vy = 0, accel = 0;
    bool stop = false;
    if (is_velocity) {
        // Only the current session, and only newer than the last velocity.
        if (!velocity_session || u32(p + AT_SESSION) != velocity_session ||
            sequence_of(p) <= velocity_sequence) {
            reject(p, CTRL_STALE);
            return;
        }
        memcpy(&vx, p + AT_VX, 4);
        memcpy(&vy, p + AT_VY, 4);
        memcpy(&accel, p + AT_ACCEL, 4);
        // Both zero. As in velocity.c, a number too small to be normalised
        // (exponent bits clear) is zero: that is how the chip's float code sees it.
        stop = !((u32(p + AT_VX) | u32(p + AT_VY)) & 0x7f800000u);
    }
    if (!status.ready && !stop) {
        reject(p, CTRL_NOT_READY);
        return;
    }
    // Latest velocity (including stop) still applies if reply storage is full;
    // lack of reply space must not keep an older target alive. Other commands
    // reserve enough room for replies and all queued completions.
    if (event_count + count + 2 >= EVENT_CAP && !is_velocity) return;
    if (!is_velocity && count == CTRL_QUEUE_SIZE) {
        reject(p, CTRL_FULL);
        return;
    }
    if (is_velocity) {
        const uint32_t started = prof_begin();
        const bool applied = velocity_set(&velocity, vx, vy, u32(p + AT_TTL), accel, now_us);
        prof_end(PROF_VELOCITY_SET, started);
        if (!applied) {
            reject(p, CTRL_BAD_ARGUMENT);
            return;
        }
        velocity_sequence = sequence_of(p);
    }

    // 5. Remember it. Reuse the oldest history entry that is not still queued.
    unsigned index = history_next;
    while (history[index].pending) index = (index + 1) % HISTORY_CAP;
    history_next = (uint8_t)((index + 1) % HISTORY_CAP);
    history_t *h = &history[index];
    const uint32_t replaced = history_sequence[index];
    memset(h, 0, sizeof(*h));
    memcpy(h->request, p, length);
    history_sequence[index] = sequence;
    if (sequence >= history_largest) {
        history_largest = sequence;
    } else if (replaced == history_largest) {
        // The entry with the largest number is gone: find the new largest.
        history_largest = 0;
        for (unsigned i = 0; i < HISTORY_CAP; ++i)
            if (history_sequence[i] > history_largest) history_largest = history_sequence[i];
    }

    // 6. Velocity takes effect immediately; everything else waits for its report.
    if (is_velocity) {
        h->response = CTRL_DONE;
        ++status.accepted;
        ++status.completed;
        emit(p, CTRL_DONE, 0);
        return;
    }
    h->pending = true;
    h->response = CTRL_ACCEPTED;
    if (p[AT_COMMAND] == CTRL_MOVE) velocity_stop(&velocity);
    commands[(head + count++) % CTRL_QUEUE_SIZE].history = (uint8_t)index;
    ++status.accepted;
    emit(p, CTRL_ACCEPTED, 0);
}

bool control_feed(uint8_t byte, uint32_t now_ms) { return control_feed_us(byte, now_ms * 1000); }
bool control_feed_us(uint8_t byte, uint32_t now_us) {
    if (rx_used && (uint32_t)(now_us - last_byte) > FRAME_GAP_US) rx_used = 0;
    last_byte = now_us;
    if (!rx_used) {
        if (byte != MAGIC_0) return false;
        rx[rx_used++] = byte;
        return true;
    }
    if (rx_used == 1 && byte != MAGIC_1) {
        rx_used = byte == MAGIC_0 ? 1 : 0;
        return true; // a malformed binary prefix is never an ASCII command
    }
    rx[rx_used++] = byte;
    while (rx_used >= 3) {
        unsigned length = rx[AT_KIND] == KIND_LONG ? LONG_FRAME : SHORT_FRAME;
        if (rx_used < length) break;
        bool crc_ok = control_crc16(rx + AT_KIND, length - 4) == u16(rx + length - 2);
        const uint32_t started = prof_begin();
        dispatch(rx, length, now_us, crc_ok);
        prof_end(PROF_DISPATCH, started);
        // Search retained bytes too: a damaged 32-byte frame can already
        // contain an entire valid 16-byte frame when the CRC fails.
        unsigned start = crc_ok ? length : 1;
        for (; start < rx_used; ++start) {
            if (rx[start] == MAGIC_0 && (start + 1 == rx_used || rx[start + 1] == MAGIC_1)) break;
        }
        rx_used -= start;
        memmove(rx, rx + start, rx_used);
    }
    return true;
}

// The usual case: nothing is half received and `data` starts with one or more
// whole frames with a good CRC. They are handled where they lie, with the same
// result as feeding their bytes one by one. Returns the bytes used; the rest,
// and anything unusual, goes through control_feed_us().
unsigned control_feed_frames(const uint8_t *data, unsigned size, uint32_t now_us) {
    unsigned used = 0;
    while (!rx_used && size - used >= SHORT_FRAME && data[used] == MAGIC_0 && data[used + 1] == MAGIC_1) {
        const uint8_t *p = data + used;
        const unsigned length = p[AT_KIND] == KIND_LONG ? LONG_FRAME : SHORT_FRAME;
        if (size - used < length || control_crc16(p + AT_KIND, length - 4) != u16(p + length - 2)) break;
        last_byte = now_us;
        const uint32_t started = prof_begin();
        dispatch(p, length, now_us, true);
        prof_end(PROF_DISPATCH, started);
        used += length;
    }
    return used;
}

bool control_tx_peek(uint8_t packet[16]) {
    if (!event_count) return false;
    memcpy(packet, events[event_head], 16);
    return true;
}
void control_tx_pop(void) {
    if (event_count) {
        event_head = (event_head + 1) % EVENT_CAP;
        --event_count;
    }
}

bool control_pending(void) { return !active && (release_pending || count); }
uint16_t control_buttons(void) { return status.software_buttons; }

// The command at `head` is finished: answer DONE and drop it from the queue.
static void finish_command(void) {
    history_t *h = &history[commands[head].history];
    head = (head + 1) % CTRL_QUEUE_SIZE;
    --count;
    h->pending = false;
    h->response = CTRL_DONE;
    ++status.completed;
    emit(h->request, CTRL_DONE, 0);
}

bool control_apply_scale(uint16_t *factor) {
    if (!status.ready || active || release_pending || !count) return false;
    const uint8_t *p = history[commands[head].history].request;
    if (p[AT_COMMAND] != CTRL_SCALE) return false;
    *factor = status.mouse_scale = u16(p + AT_A);
    finish_command();
    return true;
}

bool control_prepare(uint8_t report[9]) {
    if (!status.ready || !control_pending()) return false;
    // A scale command produces no report; control_apply_scale() handles it.
    if (!release_pending && count && history[commands[head].history].request[AT_COMMAND] == CTRL_SCALE)
        return false;
    memset(report, 0, 9);
    report[0] = MOUSE_REPORT_ID;
    prepared_release = release_pending;
    prepared_buttons = prepared_release ? 0 : status.software_buttons;
    if (!prepared_release && partial) {
        memcpy(report, remaining, MOUSE_REPORT_SIZE);
    } else if (!prepared_release) {
        const uint8_t *p = history[commands[head].history].request;
        switch (p[AT_COMMAND]) {
        case CTRL_MOVE: memcpy(report + MOUSE_OFFSET_X, p + AT_A, 4); break; // a = X, b = Y
        case CTRL_DOWN: prepared_buttons |= (uint16_t)(1u << (u16(p + AT_A) - 1)); break;
        case CTRL_UP: prepared_buttons &= (uint16_t)~(1u << (u16(p + AT_A) - 1)); break;
        case CTRL_WHEEL:
            report[MOUSE_OFFSET_WHEEL] = (uint8_t)u16(p + AT_A);
            report[MOUSE_OFFSET_PAN] = (uint8_t)u16(p + AT_B);
            break;
        case CTRL_RELEASE: prepared_buttons = 0; break;
        default: return false;
        }
    }
    put16(report + MOUSE_OFFSET_BUTTONS, prepared_buttons);
    return true;
}

uint32_t control_motion_id(bool software, bool correction) {
    if (software && !prepared_release && count) {
        const uint8_t *request = history[commands[head].history].request;
        if (request[AT_COMMAND] == CTRL_MOVE)
            return correction ? UINT32_MAX : sequence_of(request);
    }
    return correction ? velocity_sequence : 0;
}

void control_submitted(const uint8_t remainder[9]) {
    active = true;
    active_release = prepared_release;
    memcpy(remaining, remainder, MOUSE_REPORT_SIZE);
    status.software_buttons = prepared_buttons;
    if (prepared_release) release_pending = false;
}

void control_completed(void) {
    if (!active) return;
    active = false;
    if (active_release) {
        active_release = false;
        return;
    }
    if (!count) return;
    partial = mouse_report_motion(remaining);
    if (partial) return; // DONE acknowledges all motion, including overflow.
    finish_command();
}

void control_get_status(control_status_t *out) {
    *out = status;
    out->queued = (uint8_t)count;
}

// Walk the HID report descriptor and accept it only if Report ID 2 has exactly
// the layout described in mouse_report.h. Anything unusual is refused, so the
// firmware never edits a report whose layout it does not know.
bool control_mouse_descriptor(const uint8_t *d, size_t length) {
    // HID item types and tags (HID 1.11, section 6.2.2).
    enum { TYPE_MAIN = 0, TYPE_GLOBAL = 1, TYPE_LOCAL = 2 };
    enum {
        GLOBAL_USAGE_PAGE = 0,
        GLOBAL_REPORT_SIZE = 7,
        GLOBAL_REPORT_ID = 8,
        GLOBAL_REPORT_COUNT = 9,
        GLOBAL_PUSH = 10,
        GLOBAL_POP = 11
    };
    enum { LOCAL_USAGE = 0, LOCAL_USAGE_MIN = 1, LOCAL_USAGE_MAX = 2 };
    enum { MAIN_INPUT = 8 };
    enum { PAGE_DESKTOP = 1, PAGE_BUTTON = 9, PAGE_CONSUMER = 12 };
    enum { USAGE_X = 0x30, USAGE_Y = 0x31, USAGE_WHEEL = 0x38, USAGE_AC_PAN = 0x238 };
    enum { INPUT_ABSOLUTE = 2, INPUT_RELATIVE = 6 }; // both "data, variable"
    enum { HAS_BUTTONS = 1, HAS_XY = 2, HAS_WHEEL = 4, HAS_PAN = 8, HAS_ALL = 15 };

    uint32_t page = 0, size = 0, count_items = 0, id = 0, umin = 0, umax = 0, usages[8] = {0};
    unsigned used = 0, bits = 0, found = 0;
    for (size_t i = 0; i < length;) {
        uint8_t tag = d[i++];
        if (tag == 0xfe) return false; // unsupported long items; never guess a layout
        unsigned n = tag & 3;
        if (n == 3) n = 4;
        if (i + n > length) return false;
        uint32_t value = 0;
        for (unsigned j = 0; j < n; ++j) value |= (uint32_t)d[i++] << (j * 8);
        unsigned type = (tag >> 2) & 3, key = tag >> 4;
        if (type == TYPE_GLOBAL) {
            if (key == GLOBAL_USAGE_PAGE) page = value;
            else if (key == GLOBAL_REPORT_SIZE) size = value;
            else if (key == GLOBAL_REPORT_ID) id = value;
            else if (key == GLOBAL_REPORT_COUNT) count_items = value;
            else if (key == GLOBAL_PUSH || key == GLOBAL_POP) return false;
        } else if (type == TYPE_LOCAL) {
            if (key == LOCAL_USAGE && used < 8) usages[used++] = value;
            else if (key == LOCAL_USAGE_MIN) umin = value;
            else if (key == LOCAL_USAGE_MAX) umax = value;
        } else if (type == TYPE_MAIN) {
            if (key == MAIN_INPUT && id == MOUSE_REPORT_ID) {
                // `bits` is the position of this field after the report ID byte.
                if (bits == 0 && page == PAGE_BUTTON && size == 1 && count_items == 16 && umin == 1 &&
                    umax == 16 && value == INPUT_ABSOLUTE)
                    found |= HAS_BUTTONS;
                if (bits == 16 && page == PAGE_DESKTOP && size == 16 && count_items == 2 && used == 2 &&
                    usages[0] == USAGE_X && usages[1] == USAGE_Y && value == INPUT_RELATIVE)
                    found |= HAS_XY;
                if (bits == 48 && page == PAGE_DESKTOP && size == 8 && count_items == 1 && used == 1 &&
                    usages[0] == USAGE_WHEEL && value == INPUT_RELATIVE)
                    found |= HAS_WHEEL;
                if (bits == 56 && page == PAGE_CONSUMER && size == 8 && count_items == 1 && used == 1 &&
                    usages[0] == USAGE_AC_PAN && value == INPUT_RELATIVE)
                    found |= HAS_PAN;
                if (size > 32 || count_items > 64) return false;
                bits += (unsigned)(size * count_items);
            }
            used = 0;
            umin = umax = 0;
        }
    }
    return found == HAS_ALL && bits == 64;
}
