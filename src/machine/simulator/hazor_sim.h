/*
  hazor_sim.h - C entry point for the grblHAL firmware running inside Hazor.

  This is what replaces the stock simulator's main.c. The firmware, its
  simulated MCU and the HAL driver are all unmodified; what changes is who
  drives them: Hazor owns the lifecycle, and the UART's two byte streams are
  in-memory rings instead of stdin/stdout or a listening socket.

  The grblHAL core keeps its state in globals (one `hal`, one `sys`, one set of
  peripherals), so exactly one instance can run per process.

  Part of Hazor Burn. grblHAL is GPL-3.0; see PROVENANCE.md.
*/

#ifndef HAZOR_SIM_H
#define HAZOR_SIM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HAZOR_SIM_OK = 0,
    HAZOR_SIM_ERR_ALREADY_RUNNING,
    HAZOR_SIM_ERR_NOT_RUNNING,
    HAZOR_SIM_ERR_THREAD,
    // hazor_sim_stop() could not get the firmware thread to leave. It is still
    // running inside the core, so its peripherals were deliberately NOT freed
    // and no further instance may be started in this process.
    HAZOR_SIM_ERR_STUCK,
    // What every start() after that returns. The only recovery is a new
    // process, which is the honest answer: one `hal`, one `sys` and one
    // planner cannot be shared with a thread that will not stop using them.
    HAZOR_SIM_ERR_POISONED
} hazor_sim_status_t;

typedef struct {
    // File backing the firmware's persisted settings ($n). NULL keeps the
    // stock behaviour: "EEPROM.DAT" in the process working directory, which
    // for a GUI application is the wrong place -- pass a writable app-data
    // path instead.
    const char *eeprom_path;
    // Simulated-time multiplier: 1.0 tracks real time, 0 runs as fast as the
    // host allows. Motion timing is simulated either way; this only decides
    // how simulated time maps onto wall time.
    float speedup;
} hazor_sim_config_t;

// Invoked ON THE SIMULATOR THREAD when the firmware finishes a response line.
// Must not block and must not touch Qt objects directly.
typedef void (*hazor_sim_notify_fn)(void *user);

// Starts the firmware: two threads, as upstream does -- one running
// grbl_enter() (the firmware's own main loop) and one running sim_loop() (the
// hardware clock, ISRs and UART).
hazor_sim_status_t hazor_sim_start(const hazor_sim_config_t *config);

// Stops it through the firmware's own graceful path (drain, then idle), then
// joins the simulator thread. Safe to call when already stopped.
hazor_sim_status_t hazor_sim_stop(void);

int hazor_sim_is_running(void);

// Host -> firmware, as if the bytes had arrived on the UART. GRBL realtime
// bytes ('?', '!', '~', 0x18) need no separate lane: the firmware recognises
// them as it receives them, ahead of its line buffer, exactly as on real
// hardware. Returns the number of bytes accepted (short write when full).
size_t hazor_sim_write(const uint8_t *data, size_t len);

// Firmware -> host. Drains up to `cap` bytes; returns how many were read.
size_t hazor_sim_read(uint8_t *dst, size_t cap);

void hazor_sim_set_notify(hazor_sim_notify_fn fn, void *user);

#ifdef __cplusplus
}
#endif

#endif
