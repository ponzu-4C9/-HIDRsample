// Cycle and timing measurements for the mouse build, core 1 only.
// Built in with -DV2_PROFILE=ON; otherwise every call compiles to nothing.
//
// Sections are timed with the core's SysTick counter (one count per CPU
// cycle). Interrupts that run inside a section are included in its time.
#ifndef V2_PROF_H
#define V2_PROF_H
#include <stdint.h>

#define PROF_SECTIONS(X) \
    X(LOOP) X(TUD) X(TUH) X(TICK) X(FORWARD) X(CONSOLE) X(FLUSH) \
    X(RX_SHORT) X(RX_LONG) X(DISPATCH) X(VELOCITY_SET) X(FORWARD_SEND) X(TICK_ADVANCE)
#define PROF_ENUM(name) PROF_##name,
enum { PROF_SECTIONS(PROF_ENUM) PROF_COUNT };
enum { PROF_PHASE_RX, PROF_PHASE_REPLY, PROF_PHASE_HID, PROF_PHASE_ARM, PROF_PHASE_COUNT };

#ifdef V2_PROFILE
#include "hardware/structs/systick.h"
typedef struct {
    uint32_t count, max, min;
    uint64_t sum;
} prof_slot_t;
extern prof_slot_t prof_slots[PROF_COUNT];

static inline uint32_t prof_begin(void) { return systick_hw->cvr; }
static inline void prof_end(unsigned id, uint32_t begin) {
    const uint32_t cycles = (begin - systick_hw->cvr) & 0xffffffu;
    prof_slot_t *const s = &prof_slots[id];
    if (!s->count || cycles < s->min) s->min = cycles;
    if (cycles > s->max) s->max = cycles;
    s->sum += cycles;
    ++s->count;
}
// Where in the USB frame of J1 something happened.
void prof_phase(unsigned which);
#else
static inline uint32_t prof_begin(void) { return 0; }
static inline void prof_end(unsigned id, uint32_t begin) { (void)id; (void)begin; }
static inline void prof_phase(unsigned which) { (void)which; }
#endif
#endif
