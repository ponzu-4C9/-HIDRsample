// Software mouse movement at a commanded speed ("set_velocity" in the Python API).
//
// The PC sends a target speed with a short time-to-live and refreshes it while
// the movement should continue. This module ramps the actual speed toward the
// target, turns speed into whole counts, and stops by itself when the PC stops
// refreshing or the reports cannot be delivered.
#ifndef HID_VELOCITY_H
#define HID_VELOCITY_H
#include <stdbool.h>
#include <stdint.h>

#define VELOCITY_MAX_SPEED 20000.0f     // counts per second
#define VELOCITY_MAX_ACCEL 10000000.0f  // counts per second squared
#define VELOCITY_MAX_TTL_US 100000u     // longest time one command stays valid
#define VELOCITY_TICK_US 1000u          // speed is updated about once per millisecond
#define VELOCITY_STALL_US 10000u        // stop if updates or delivery stall this long
#define VELOCITY_REPORT_LIMIT 127.0f    // largest movement kept waiting, in counts

typedef struct {
    float target[2];   // commanded speed, X and Y
    float current[2];  // speed right now, ramping toward the target
    float pending[2];  // movement produced but not yet sent, in counts
    int32_t added[2];  // whole counts the last velocity_add() put into a report
    float accel;       // limit on speeding up; slowing down is immediate
    uint32_t deadline, updated, blocked_since; // microsecond timestamps
    bool running;
    bool blocked;      // whole counts are waiting for a USB report
} velocity_t;

void velocity_stop(velocity_t *v);
// Returns false if any argument is out of range; the state is then unchanged.
bool velocity_set(velocity_t *v, float x, float y, uint32_t ttl_us, float accel, uint32_t now);
void velocity_tick(velocity_t *v, uint32_t now);
// Tick, then tell whether a whole count is waiting for a report.
bool velocity_pending(velocity_t *v, uint32_t now);
// Add the waiting whole counts to an already merged report, as far as the report's
// range allows. A preview only: failed USB submissions leave pending data available
// until expiry/stall.
void velocity_add(velocity_t *v, uint8_t report[9]);
// velocity_pending() and, if it says so, velocity_add().
bool velocity_prepare(velocity_t *v, uint8_t report[9], uint32_t now);
// Consume the counts the last velocity_add() put into the report; the rest waits.
void velocity_submitted(velocity_t *v);
#endif
