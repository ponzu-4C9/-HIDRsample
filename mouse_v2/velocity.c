#include "velocity.h"
#include "mouse_report.h"
#include "prof.h"
#include <math.h>
#include <string.h>

// The RP2040 has no floating-point unit: every float operation is a call into
// the ROM (about 100 CPU cycles) and a comparison costs as much as a
// multiplication. So this file compares floats through their bit patterns,
// which the CPU does in one or two cycles, and skips arithmetic whose result
// is known in advance. The results are the same as those of the plain float
// code run on this chip; only the sign of a zero may differ, and nothing looks
// at that.
//
// For finite values the bits without the sign order like the absolute value,
// and non-negative values order like their bits. The ROM takes every number
// too small to be normalised (below 1.2e-38: the exponent bits are all clear)
// for zero, and so do the tests here.
static inline uint32_t bits_of(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}
#define BITS_SMALLEST 0x00800000u  // the smallest normalised number; below it: zero
#define BITS_INFINITY 0x7f800000u  // magnitudes from here on are infinity or NaN
// The absolute value as an integer that orders the same way.
static inline uint32_t magnitude(float value) {
    const uint32_t bits = bits_of(value) & 0x7fffffffu;
    return bits < BITS_SMALLEST ? 0 : bits;
}
static inline bool is_zero(float value) { return !(bits_of(value) & BITS_INFINITY); }

#define BITS_ONE 0x3f800000u       // 1.0f
#define BITS_MAX_ACCEL 0x4b189680u // VELOCITY_MAX_ACCEL, 10000000.0f
#define BITS_SLOW_AXIS 0x465cf800u // 14142.0f: with both axes at most this, the speed is below VELOCITY_MAX_SPEED
#define BITS_SHORT_AXIS 0x42b20000u // 89.0f: with both axes at most this, the length is below VELOCITY_REPORT_LIMIT

void velocity_stop(velocity_t *v) { memset(v, 0, sizeof(*v)); }

// The part of the current speed that is kept when the target changes: the
// smaller of the two while they point the same way, nothing after a reversal.
// Keeping it means slowing down takes effect at once and only speeding up is
// limited by the acceleration.
static inline float kept_speed(float current, float target) {
    const bool same_direction = !((bits_of(current) ^ bits_of(target)) >> 31) && !is_zero(current) && !is_zero(target);
    if (same_direction) return magnitude(current) < magnitude(target) ? current : target;
    return 0;
}

// True when at least one whole count is waiting to be sent.
static inline bool has_whole_count(const velocity_t *v) {
    return magnitude(v->pending[0]) >= BITS_ONE || magnitude(v->pending[1]) >= BITS_ONE;
}

// Move the state forward to `now`. Without `force` this does nothing until a
// full tick has passed.
static void advance(velocity_t *v, uint32_t now, bool force) {
    if (!v->running) return;
    uint32_t elapsed = now - v->updated;
    // Stop when the command expired, when this function was not called for too
    // long, or when whole counts could not be delivered for too long.
    if ((int32_t)(now - v->deadline) >= 0 || elapsed > VELOCITY_STALL_US ||
        (v->blocked && (uint32_t)(now - v->blocked_since) > VELOCITY_STALL_US)) {
        velocity_stop(v);
        return;
    }
    if (!force && elapsed < VELOCITY_TICK_US) return;

    const uint32_t started = prof_begin();
    float dt = (float)elapsed * 0.000001f;
    float kept[2], delta[2];
    bool changing = false;
    for (unsigned i = 0; i < 2; ++i) {
        kept[i] = kept_speed(v->current[i], v->target[i]);
        // delta = target - kept. Usually the target is already reached (nothing
        // left) or the axis starts from rest (everything left).
        if (is_zero(kept[i])) delta[i] = is_zero(v->target[i]) ? 0 : v->target[i];
        else if (bits_of(kept[i]) == bits_of(v->target[i])) delta[i] = 0;
        else delta[i] = v->target[i] - kept[i];
        if (!is_zero(delta[i])) changing = true;
    }
    if (changing) {
        // Limit the change of the speed vector as a whole, so the direction of
        // the acceleration is kept.
        float length = sqrtf(delta[0] * delta[0] + delta[1] * delta[1]);
        float limit = v->accel * dt;
        // Neither is negative, so "length > limit" can be asked of the bits.
        float ratio = bits_of(length) > bits_of(limit) ? limit / length : 1;
        for (unsigned i = 0; i < 2; ++i) v->current[i] = kept[i] + delta[i] * ratio;
    } else {
        v->current[0] = kept[0];
        v->current[1] = kept[1];
    }
    for (unsigned i = 0; i < 2; ++i)
        if (!is_zero(v->current[i])) v->pending[i] += v->current[i] * dt;
    // Bounded pending displacement: never accumulate an unbounded catch-up burst.
    // The length only needs working out when an axis is long enough to matter.
    if (magnitude(v->pending[0]) > BITS_SHORT_AXIS || magnitude(v->pending[1]) > BITS_SHORT_AXIS) {
        float length = sqrtf(v->pending[0] * v->pending[0] + v->pending[1] * v->pending[1]);
        if (length > VELOCITY_REPORT_LIMIT)
            for (unsigned i = 0; i < 2; ++i) v->pending[i] *= VELOCITY_REPORT_LIMIT / length;
    }
    if (has_whole_count(v) && !v->blocked) {
        v->blocked = true;
        v->blocked_since = now;
    }
    v->updated = now;
    prof_end(PROF_TICK_ADVANCE, started);
}

bool velocity_set(velocity_t *v, float x, float y, uint32_t ttl_us, float accel, uint32_t now) {
    const uint32_t size_x = magnitude(x), size_y = magnitude(y);
    const bool stop = !(size_x | size_y);
    // All three finite, 0 < accel <= VELOCITY_MAX_ACCEL, and a time to live
    // that is in range and not zero for a movement.
    if (size_x >= BITS_INFINITY || size_y >= BITS_INFINITY ||
        bits_of(accel) - BITS_SMALLEST > BITS_MAX_ACCEL - BITS_SMALLEST ||
        ttl_us > VELOCITY_MAX_TTL_US || (!ttl_us && !stop)) return false;
    if (size_x > BITS_SLOW_AXIS || size_y > BITS_SLOW_AXIS) {
        float speed = sqrtf(x * x + y * y);
        if (!isfinite(speed) || speed > VELOCITY_MAX_SPEED) return false;
    }
    if (stop) {
        velocity_stop(v);
        return true;
    }
    advance(v, now, true);
    float target[2] = {x, y};
    for (unsigned i = 0; i < 2; ++i) {
        const bool reversed = ((bits_of(target[i]) ^ bits_of(v->target[i])) >> 31) && !is_zero(target[i]) &&
                              !is_zero(v->target[i]);
        // Clear old unsent movement on a slowdown, stop or change of direction.
        if (is_zero(target[i]) || reversed || magnitude(target[i]) < magnitude(v->current[i])) v->pending[i] = 0;
        v->current[i] = kept_speed(v->current[i], target[i]);
        v->target[i] = target[i];
    }
    if (!has_whole_count(v)) v->blocked = false;
    v->accel = accel;
    v->deadline = now + ttl_us;
    v->updated = now;
    v->running = true;
    return true;
}

void velocity_tick(velocity_t *v, uint32_t now) { advance(v, now, false); }

bool velocity_pending(velocity_t *v, uint32_t now) {
    advance(v, now, false);
    return has_whole_count(v);
}

void velocity_add(velocity_t *v, uint8_t report[9]) {
    for (unsigned i = 0; i < 2; ++i) { // X, then Y
        unsigned offset = MOUSE_OFFSET_X + i * 2;
        int32_t original = (int16_t)(report[offset] | (uint16_t)report[offset + 1] << 8);
        int32_t sum = original + (int32_t)v->pending[i];
        if (sum > MOUSE_XY_LIMIT) sum = MOUSE_XY_LIMIT;
        if (sum < -MOUSE_XY_LIMIT) sum = -MOUSE_XY_LIMIT;
        v->added[i] = sum - original;
        report[offset] = (uint8_t)sum;
        report[offset + 1] = (uint8_t)((uint16_t)sum >> 8);
    }
}

bool velocity_prepare(velocity_t *v, uint8_t report[9], uint32_t now) {
    if (!velocity_pending(v, now)) return false;
    velocity_add(v, report);
    return true;
}

void velocity_submitted(velocity_t *v) {
    for (unsigned i = 0; i < 2; ++i) {
        v->pending[i] -= (float)v->added[i];
        v->added[i] = 0;
    }
    v->blocked = false;
}
