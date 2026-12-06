/*
  sim_trace.c - motion telemetry straight out of the firmware.

  Part of Hazor Burn. grblHAL is GPL-3.0; see PROVENANCE.md.
*/

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "sim_trace.h"

#include "simulator.h"

#include "grbl/hal.h"

// 16 k samples is about a second of stepping at the rate a 30 000 mm/min rapid
// produces, which is far more head room than a consumer draining on its own
// thread needs.
#define TRACE_RING_SIZE 16384u
#define TRACE_RING_MASK (TRACE_RING_SIZE - 1u)

static sim_trace_sample_t samples[TRACE_RING_SIZE];
static _Atomic unsigned head; // producer: the stepper ISR, on the simulator thread
static _Atomic unsigned tail; // consumer: the host thread
static _Atomic uint64_t dropped_samples;

static _Atomic bool tracing;
static uint32_t threshold_steps = 1;
static uint32_t threshold_us = 0;

// The beam is commanded from the firmware's own thread (M3/M4/M5) while the
// per-move PWM is applied from the stepper ISR on the simulator's, so neither
// may write the ring. Both only publish state here, and the motion side -- the
// ring's single producer -- picks it up and marks the edge.
static _Atomic bool spindle_on;
static _Atomic uint32_t spindle_power_milli;
static _Atomic uint32_t spindle_epoch;

// Whether the beam was emitting in the last sample pushed. An on/off edge is
// always worth a sample; a change of power alone is not (see sim_trace.h).
static bool last_beam_on;

// THE SPINDLE'S ENABLE, and deliberately not "enable AND power > 0".
//
// The power below is the best figure the firmware makes available, but it is
// not reliably delivered for every kind of block: a CONSTANT-power cut reaches
// the controller as a bare `M3` with the power on the following `G1` words, so
// at the moment set_state() runs the commanded speed is still zero, and whether
// the stepper then applies a per-move PWM depends on the core's own rate-update
// flag. Gating the beam on power therefore reported a whole cut as a rapid --
// the job moved and burned nothing. A rapid reported as a burn is a cosmetic
// error; a burn reported as a rapid hides the job.
//
// What the two cases genuinely need is decided where both are known: the
// trajectory says where a raster's image is and when, and nothing else burns
// with the beam enabled and the power at zero.
static bool beam_on (void)
{
    return atomic_load_explicit(&spindle_on, memory_order_relaxed);
}

// Producer-owned, touched only on the simulator thread.
static int32_t last_x_steps;
static int32_t last_y_steps;
static uint64_t last_time_us;
static uint32_t seen_spindle_epoch;
static bool have_last;

static uint64_t sim_time_us (void)
{
    return (sim.masterclock * 1000000ull) / (uint64_t)F_CPU;
}

// Machine steps into the work frame the job commands (see sim_trace.h).
// gc_get_offset() with real_time set reads the offset the STEPPER is
// executing with -- the per-block queue the core keeps for exactly this
// purpose, the same figure a status report's WCO is built from -- so a
// G10/G92 mid-job moves the trace where it moves the status report, not a
// planner-depth earlier.
static int32_t work_steps (uint_fast8_t axis, int32_t machine_steps)
{
    const float offset_mm = gc_get_offset(axis, true);

    return machine_steps - (int32_t)lroundf(offset_mm * settings.axis[axis].steps_per_mm);
}

static void push (int32_t x_steps, int32_t y_steps, uint64_t time_us)
{
    const unsigned slot = atomic_load_explicit(&head, memory_order_relaxed);
    const unsigned next = slot + 1u;

    if ((next & TRACE_RING_MASK) == (atomic_load_explicit(&tail, memory_order_acquire) & TRACE_RING_MASK)) {
        atomic_fetch_add_explicit(&dropped_samples, 1, memory_order_relaxed);
        return;
    }

    samples[slot & TRACE_RING_MASK] = (sim_trace_sample_t){
        .time_us = time_us,
        .x_steps = x_steps,
        .y_steps = y_steps,
        .power = (float)atomic_load_explicit(&spindle_power_milli, memory_order_relaxed) / 1000.0f,
        .laser_on = beam_on()
    };
    last_beam_on = samples[slot & TRACE_RING_MASK].laser_on;

    atomic_store_explicit(&head, next, memory_order_release);

    last_x_steps = x_steps;
    last_y_steps = y_steps;
    last_time_us = time_us;
    have_last = true;
}

void sim_trace_start (uint32_t min_steps, uint32_t min_us)
{
    atomic_store_explicit(&tracing, false, memory_order_release);

    atomic_store_explicit(&head, 0, memory_order_relaxed);
    atomic_store_explicit(&tail, 0, memory_order_relaxed);
    atomic_store_explicit(&dropped_samples, 0, memory_order_relaxed);
    atomic_store_explicit(&spindle_on, false, memory_order_relaxed);
    atomic_store_explicit(&spindle_power_milli, 0, memory_order_relaxed);
    atomic_store_explicit(&spindle_epoch, 0, memory_order_relaxed);

    threshold_steps = min_steps > 0 ? min_steps : 1;
    threshold_us = min_us;
    seen_spindle_epoch = 0;
    have_last = false;
    last_beam_on = false;

    atomic_store_explicit(&tracing, true, memory_order_release);
}

void sim_trace_stop (void)
{
    atomic_store_explicit(&tracing, false, memory_order_release);
}

bool sim_trace_is_active (void)
{
    return atomic_load_explicit(&tracing, memory_order_acquire);
}

size_t sim_trace_read (sim_trace_sample_t *dst, size_t cap)
{
    unsigned pos = atomic_load_explicit(&tail, memory_order_relaxed);
    const unsigned end = atomic_load_explicit(&head, memory_order_acquire);
    size_t read = 0;

    while (read < cap && (pos & TRACE_RING_MASK) != (end & TRACE_RING_MASK))
        dst[read++] = samples[pos++ & TRACE_RING_MASK];

    atomic_store_explicit(&tail, pos, memory_order_release);

    return read;
}

uint64_t sim_trace_dropped (void)
{
    return atomic_load_explicit(&dropped_samples, memory_order_relaxed);
}

void sim_trace_note_motion (void)
{
    if (!atomic_load_explicit(&tracing, memory_order_acquire))
        return;

    // One step behind what this pulse is about to emit: the core advances
    // sys.position after calling the driver. At 80 steps/mm that is 12 um,
    // below anything the view or the timeline resolves.
    const int32_t x = work_steps(X_AXIS, sys.position[X_AXIS]);
    const int32_t y = work_steps(Y_AXIS, sys.position[Y_AXIS]);
    const uint64_t now = sim_time_us();

    if (!have_last) {
        seen_spindle_epoch = atomic_load_explicit(&spindle_epoch, memory_order_acquire);
        push(x, y, now);
        return;
    }

    const int32_t dx = x - last_x_steps;
    const int32_t dy = y - last_y_steps;
    const uint32_t moved = (uint32_t)((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy));
    const uint64_t waited = now - last_time_us;

    // A beam edge is worth four times the resolution of plain motion, and no
    // more than that: a dithered raster switches the beam at every other pixel,
    // and a sample per switch made the trace -- and the timeline built from it
    // -- scale with the image's pixel count instead of with the motion. An edge
    // too close to the last sample to resolve stays PENDING (the epoch is only
    // latched when a sample goes out), so it is delayed, never lost.
    const uint32_t epoch = atomic_load_explicit(&spindle_epoch, memory_order_acquire);
    const bool edge = epoch != seen_spindle_epoch || beam_on() != last_beam_on;
    const uint32_t steps_needed = edge ? (threshold_steps > 4u ? threshold_steps / 4u : 1u)
                                       : threshold_steps;
    const uint64_t us_needed = edge ? threshold_us / 4u : threshold_us;

    if (moved >= steps_needed || (us_needed && waited >= us_needed)) {
        seen_spindle_epoch = epoch;
        push(x, y, now);
    }
}

void sim_trace_note_spindle (bool on, float power)
{
    if (!atomic_load_explicit(&tracing, memory_order_acquire))
        return;

    atomic_store_explicit(&spindle_power_milli,
                          on && power > 0.0f ? (uint32_t)(power * 1000.0f) : 0,
                          memory_order_relaxed);
    atomic_store_explicit(&spindle_on, on, memory_order_relaxed);
    atomic_fetch_add_explicit(&spindle_epoch, 1, memory_order_release);
}

void sim_trace_note_pwm (uint_fast16_t pwm, uint_fast16_t off_value, uint_fast16_t period)
{
    if (!atomic_load_explicit(&tracing, memory_order_acquire))
        return;

    // No epoch bump: this lands on the ring's producer thread, so the next
    // pulse reads it anyway, and bumping would force a sample per pixel.
    uint32_t milli = 0;
    if (pwm > off_value && period > off_value)
        milli = (uint32_t)(((uint64_t)(pwm - off_value) * 1000u) / (period - off_value));

    atomic_store_explicit(&spindle_power_milli, milli, memory_order_relaxed);
}
