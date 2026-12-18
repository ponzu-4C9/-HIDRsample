#include "telemetry.h"
#include "control.h"
#include "mouse_report.h"
#include "pico/time.h"
#include <string.h>

// Sequence N covers [(N-1)*1000, N*1000) us since boot. Empty intervals
// stay implicit: even a long pause never causes a catch-up loop.
enum { SLOTS = 4096, PAGE = 40, HEADER = 36, ROW = 24 };
typedef struct {
    int16_t raw[2], physical[2];
    int32_t output[2];
    uint32_t command;
    uint16_t ports, reports;
} sample_t;
// Sequence N is kept in ring[N % SLOTS]. `turn` (N / SLOTS) tells which of the
// intervals that share the slot it holds. A slot never written has turn 0 and
// only zeros, which is also what an interval without events looks like.
typedef struct {
    uint32_t turn;
    sample_t sample;
} slot_t;
static slot_t ring[SLOTS];
static sample_t staged[3];
static uint64_t connected;
static uint8_t reply[HEADER + PAGE * ROW + 2];
static unsigned reply_size;

static sample_t *current(void) {
    uint64_t sequence = time_us_64() / 1000 + 1;
    slot_t *slot = &ring[sequence % SLOTS];
    const uint32_t turn = (uint32_t)(sequence / SLOTS);
    if (slot->turn != turn) *slot = (slot_t){.turn = turn};
    return &slot->sample;
}

void telemetry_input(int dx, int dy) {
    sample_t *s = current();
    s->raw[0] += dx;
    s->raw[1] += dy;
}

static int16_t axis(const uint8_t *p) {
    return (int16_t)(p[0] | (uint16_t)p[1] << 8);
}

void telemetry_stage(unsigned port, const uint8_t physical[9], const uint8_t output[9], uint32_t id) {
    sample_t *s = &staged[port];
    s->command = id;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned offset = MOUSE_OFFSET_X + 2 * i;
        s->physical[i] = axis(physical + offset);
        s->output[i] = axis(output + offset);
    }
}

void telemetry_finish(unsigned port, bool acknowledged) {
    sample_t *p = &staged[port];
    if (acknowledged) {
        sample_t *s = current();
        for (unsigned i = 0; i < 2; ++i) {
            s->physical[i] += p->physical[i];
            s->output[i] += p->output[i];
        }
        if (p->command && s->command && s->command != p->command) s->command = UINT32_MAX;
        else if (p->command) s->command = p->command;
        s->ports |= port;
        ++s->reports;
    }
    *p = (sample_t){0};
}

void telemetry_connect(void) {
    connected = time_us_64() / 1000;
    reply_size = 0;
}

// Explicit little endian wire layout, independent of compiler struct packing.
static void put(uint8_t *dst, uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) dst[i] = (uint8_t)(value >> (8 * i));
}

static void encode(uint8_t *dst, uint64_t sequence) {
    const slot_t *slot = &ring[sequence % SLOTS];
    if (slot->turn != (uint32_t)(sequence / SLOTS)) {
        memset(dst, 0, ROW);
        return;
    }
    const sample_t *s = &slot->sample;
    for (unsigned i = 0; i < 2; ++i) {
        put(dst + 2*i, s->raw[i], 2);
        put(dst + 4 + 2*i, s->physical[i], 2);
        put(dst + 8 + 4*i, s->output[i], 4);
    }
    put(dst + 16, s->command, 4);
    put(dst + 20, s->ports, 2);
    put(dst + 22, s->reports, 2);
}

bool telemetry_request(const uint8_t request[16]) {
    if (reply_size) return false;
    uint64_t now = time_us_64(), latest = now / 1000;
    uint64_t after = 0;
    for (unsigned i = 0; i < 6; ++i) after |= (uint64_t)request[8+i] << (8*i);
    if (after == 0xffffffffffffULL) after = connected;
    // Reserve one slot for the open interval.
    uint64_t oldest = latest >= SLOTS ? latest - SLOTS + 2 : 1;
    uint64_t first = after + 1 < oldest ? oldest : after + 1;
    unsigned count = 0;
    if (request[3] == CTRL_TELEMETRY && first <= latest)
        count = latest - first >= PAGE ? PAGE : (unsigned)(latest - first + 1);
    memcpy(reply, request, 8);
    reply[2] = 3;
    put(reply + 8, now, 8);
    put(reply + 16, connected, 8);
    put(reply + 24, first, 8);
    put(reply + 32, count, 2);
    put(reply + 34, SLOTS - 1, 2);
    for (unsigned i = 0; i < count; ++i) encode(reply + HEADER + ROW*i, first + i);
    unsigned length = HEADER + ROW * count;
    put(reply + length, control_crc16(reply + 2, length - 2), 2);
    reply_size = length + 2;
    return true;
}

const uint8_t *telemetry_reply(unsigned *size) {
    *size = reply_size;
    return reply;
}

void telemetry_sent(void) { reply_size = 0; }
