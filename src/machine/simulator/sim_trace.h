/*
  sim_trace.h - motion telemetry straight out of the firmware.

  Where the head is and what the beam is doing, sampled from the stepper ISR in
  simulated time. This is not a status report: nothing is asked of the
  controller and no bytes cross the UART, so it costs the running machine
  nothing and stays correct at any speedup.

  Two consumers, one mechanism: the virtual machine's window draws live motion
  from it, and the offline Preview run reconstructs its timeline from it.

  Part of Hazor Burn. grblHAL is GPL-3.0; see PROVENANCE.md.
*/

#ifndef SIM_TRACE_H
#define SIM_TRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // Simulated time since boot, which is the only clock a sample can be
    // placed on: at speedup 0 wall time has no relation to machine time.
    uint64_t time_us;
    // Steps in the WORK frame the job commands -- the machine's step count
    // less the active work offset (G54 + G92 + tool length, what a status
    // report calls WCO), in steps. A job is compiled in that frame and the
    // planned path is drawn in it, so a trace in raw machine steps was off
    // by the offset whenever one existed: on a virtual machine whose
    // EEPROM still held a G10 L20 from an earlier version, the animation ran
    // beside the plan it was supposed to follow. Converted here, at the
    // source, so both consumers get one answer.
    int32_t x_steps;
    int32_t y_steps;
    // The best figure the firmware makes available for what the beam is
    // emitting, as a fraction of full scale (0..1): the per-move PWM the
    // stepper ISR applies where the core produces one, and the speed commanded
    // with M3/M4 otherwise. Informational -- see beam_on() in sim_trace.c for
    // why `laser_on` does not depend on it.
    float power;
    // The spindle is enabled: the beam is on as far as the controller is
    // concerned. In laser mode it stays enabled across a whole raster, where
    // the gaps between lit pixels are S0 moves rather than M5s -- a raster's
    // own burn is therefore read from the job's image, not from this flag.
    bool laser_on;
} sim_trace_sample_t;

// Begins sampling and empties the ring. A sample is kept once the head has
// moved `min_steps` or `min_us` have passed, whichever comes first; the beam
// being enabled or disabled is worth four times that resolution, because that
// is the edge that separates a cut from a rapid through the same point.
//
// Neither a change of POWER alone nor a beam edge finer than that resolution
// forces a sample: a dithered raster switches the beam at every other pixel,
// and sampling each one made the trace (and the timeline built from it) scale
// with the image's pixel count rather than with the motion -- millions of
// segments for one photograph, none of them separable on screen.
void sim_trace_start (uint32_t min_steps, uint32_t min_us);
void sim_trace_stop (void);
bool sim_trace_is_active (void);

// Drains up to `cap` samples; returns how many were written.
size_t sim_trace_read (sim_trace_sample_t *dst, size_t cap);

// Samples the consumer never collected. Each one costs resolution and nothing
// else: samples carry absolute time and absolute position, so a gap is
// interpolated across rather than accumulating error.
uint64_t sim_trace_dropped (void);

// --- simulator side, called from driver.c ------------------------------------

void sim_trace_note_motion (void);
// The spindle's own enable/disable (M3/M4/M5), from the grbl thread. `power`
// is the COMMANDED fraction of full scale (S against $30), which stands in
// until the stepper ISR applies the first per-move PWM of the move.
void sim_trace_note_spindle (bool on, float power);
// The per-move PWM the stepper ISR applies, from the simulator thread.
// `off_value` is the duty that means "beam off" and `period` full scale, both
// as the core precomputed them, so this stays the driver's units and the
// normalisation happens once, here.
void sim_trace_note_pwm (uint_fast16_t pwm, uint_fast16_t off_value, uint_fast16_t period);

#ifdef __cplusplus
}
#endif

#endif
