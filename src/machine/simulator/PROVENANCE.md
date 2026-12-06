# grblHAL simulator (incorporated)

This directory holds the **simulated hardware layer** of the grblHAL simulator,
incorporated into Hazor Burn as first-class source: Hazor owns it and modifies
it. The firmware it drives is *not* here — see "Firmware sources" below.

Upstream: https://github.com/grblHAL/Simulator at commit `9c0a064`
("Updated submodules", `origin/master`).
License: GPL-3.0 (`COPYING`), the same licence as Hazor Burn, so the combined
work stays distributable. Original copyrights (Jens Geisler, Adam Shelly,
Terje Io) are retained in every file header.

## What was taken

The emulated MCU and the HAL driver that make the firmware believe it is
running on real hardware:

| File | Role |
|---|---|
| `mcu.c/.h` | Timers, GPIO ports, pin-change IRQs, the UART, the tick-skipping fast path |
| `driver.c/.h` | The grblHAL HAL driver: steppers, spindle, coolant, probe, limits, delays |
| `serial.c/.h` | The UART ISR and the core's `io_stream_t` byte path |
| `simulator.c/.h` | The master clock, `sim_loop()`, the speedup controller |
| `grbl_interface.c/.h` | Per-tick/per-byte hooks, the idle detection that drives shutdown |
| `eeprom.c/.h`, `grbl_eeprom_extensions.c/.h` | Settings persistence (`$n`) backed by a file |
| `fs_posix.c/.h` | Host-directory VFS mount for the SD card plugin |
| `platform.h`, `platform_linux.c/.h`, `platform_windows.c/.h` | Threads, monotonic clock, sleep |

## What was left out, and why

- **`main.c`** — the command-line program: argv parsing, raw terminal, the
  listening TCP socket. Replaced by `hazor_sim.c`, which performs the same
  init/run/shutdown cycle under Hazor's control. This is the whole point of the
  integration: no child process, no virtual serial port, no sockets.
- **`validator.c`, `validator_driver.c`** — the standalone `grblHAL_validator`
  executable. Nothing in Hazor drives it.
- **`CMakeLists.txt`, `CMakeLists.tpl`, `mingw.cmake`, `driver.json`,
  `build_info.h.in`, `doc/`, `README.md`, `OPTIMIZATION_PLAN.md`** — upstream's
  own build system and documentation. Hazor builds this as the
  `grblhal_sim_lib` target from the root `CMakeLists.txt`.

## Local modifications

- **`hazor_sim.c/.h` (new)** — the embedded entry point. Defines the
  `arg_vars_t args` globals `main.c` used to own, points `sim.getchar` /
  `sim.putchar` at two SPSC byte rings instead of stdin/stdout, and starts and
  stops the firmware and simulator threads. It also supplies a null `FILE*`
  sink for the block/step logs, which `grbl_interface.c` writes to
  unconditionally (`driver.c` calls `grbl_print_recent_block()` on every
  planned block, and a null stream there is a crash).
- **`eeprom.c`** — upstream opens the settings file behind a `tried` latch that
  never clears, so the second firmware boot in one process got a `NULL FILE*`
  and segfaulted in `nvs_buffer_init()`. The latch now marks only an
  unopenable path and is cleared by `eeprom_close()`; `eeprom_get_char()` /
  `eeprom_put_char()` check the stream, and the path buffer holds an app-data
  path rather than a 128-byte working-directory name.
- **`driver.c`, `platform.h`, `platform_linux.c`, `platform_windows.c`** —
  shutting the simulator down used to leave the grbl thread alive: upstream's
  `main()` exits the process, so a thread that `grbl_enter()` never returns
  from costs nothing there. In-process it spun a core forever after a
  disconnect. `sim_yield()` now ends that thread when `sim.exit` is `exit_OK`
  (`platform_thread_exit()`), and `hazor_sim_stop()` joins it with a deadline
  (`platform_join_thread()`) instead of cancelling it. The thread handles are
  also freed, which upstream leaked once per start.
- **`hazor_sim.c`, `grbl_interface.c/.h` — stopping a firmware that stopped
  answering.** Upstream has no such problem to solve: its `main()` exits the
  process. In-process the shutdown has to leave the core's statics fit for
  another instance, and the only route that does is the firmware's own
  (`CMD_EXIT` -> `mc_reset()` -> `protocol_main_loop()` returns ->
  `driverRelease()` -> `grbl_enter()` unwinds). Asking for it over the UART
  depends on a great deal still working: a running clock, a byte slot, room in
  the receive buffer, and the whole queue ahead of the byte draining first --
  and a forced stop is wanted precisely when one of those has broken. Three
  changes: a realtime byte gets its own lane (`rt_byte`) so `CMD_EXIT`
  overtakes a queued job instead of waiting behind it, and cannot be dropped by
  a full ring; `hazor_sim_stop()` escalates to `grbl_request_exit()`, which
  makes the same two writes `CMD_EXIT`'s own handler does, straight into the
  core; and it drains the output ring throughout, because `sim_tx_byte()`
  blocks the simulator thread when that ring fills, and that thread is the
  simulated clock -- so a shutdown that stopped reading stopped time, and then
  nothing the firmware needed to do in order to leave could happen.
  `pthread_cancel()` is gone from this path: every spin loop on the grbl thread
  passes through `sched_yield()`, which is not a cancellation point, so the
  request was never acted on and the function returned having left a thread
  running inside the core -- after which the next `hazor_sim_start()` ran a
  second `grbl_enter()` over the same `hal`, `sys` and planner. A thread that
  will not leave now poisons the process instead (`HAZOR_SIM_ERR_STUCK` /
  `HAZOR_SIM_ERR_POISONED`), its peripherals are deliberately not freed, and
  the user is told to restart rather than shown whatever two firmwares sharing
  one UART happen to produce.
- **`platform_linux.c/.h`** — carries upstream's uncommitted `strlcpy()`
  compatibility shim. glibc did not provide `strlcpy` until 2.38, and the
  core's own implementation in `grbl/strutils.c` is guarded by
  `#if defined(_WIN32) || ...`, so the Linux build has no other definition.
- **`driver.c`, `simulator.c` — the limit switches.** Upstream leaves the limit
  pins permanently open (its sketch for driving them is a commented-out block
  in `simulate_hardware()`), so a homing cycle seeks until it faults and `$H`
  can never succeed — and Home is one of the controls the virtual machine has
  to answer. `driver_update_limit_switches()` (new, called once per simulated
  tick) trips one switch per axis just below machine zero, at the MIN end.
  Which end is not a free choice: it is the end the head must reach for
  machine zero to land on the profile's origin corner, which is what every
  coordinate Hazor emits assumes (`MachineView::toDevice()` maps that corner
  to device (0,0) and the bed to positive coordinates from it). It therefore
  comes with two settings in `SimProvisioning.cpp` — `$23=3` (home toward the
  negative end) and `$22`'s "set machine origin to 0" bit — and the three are
  one contract. grblHAL's own defaults ($23=0, origin not forced) point the
  cycle at the opposite end, where there is nothing to find: `$H` drove the
  head 1.5x the travel the wrong way and ended in ALARM:8 a minute later.
- **`sim_trace.c/.h` (new)** — motion telemetry taken from the stepper ISR
  (`driver.c`'s `stepperPulseStart()`) and the spindle calls, decimated into an
  SPSC ring the host drains. It costs the running machine nothing because it
  asks the controller for nothing, which is what lets the virtual machine's
  window animate while status is polled once a second, and what the Preview
  reconstructs its timeline from. Positions are recorded in the WORK frame
  the job commands — `sys.position` less the active offset the core's own
  `gc_get_offset(axis, true)` reports (the stepper-synchronised figure a
  status report's `WCO` is built from) — so a `G54`/`G92` offset moves the
  trace exactly where it moves the machine's `WPos`, and the animation stays
  on the planned path.
- **`mcu.c` — the UART's delivery rate.** Upstream's `simulate_serial()`
  delivers at most one byte per pass of the grbl main loop (`sim.grbl_pulse`),
  which paces the UART against that thread's scheduling rather than against the
  baud rate. At speedup 0 — the Preview's accelerated run — that is not a
  throttle but a stall: the firmware ran out of lines to plan and decelerated to
  a full stop at every pixel of a raster, so the job's SIMULATED duration came
  out several times what the same stream produces on real hardware (297 s
  against 66 s on a 20 k-line raster) and the calculation itself was an order of
  magnitude slower. A byte now goes out per simulated byte slot once the grbl
  thread is past the boot sequence that flushes the input stream; the firmware's
  own receive buffer (`get_rx_buffer_free()`, upstream's own check) stays as the
  backpressure a real board has. `serial_pulse_seen` went with it.
- **`driver.c` — the spindle's PWM handlers.** Upstream leaves
  `spindle_set_speed()` (the core's `update_pwm`) empty, `spindleGetPWM()`
  returning 0 and the precomputed `spindle_pwm` table a dead static inside
  `spindleConfig()`. With no `get_pwm` the core's stepper prep has nothing to
  install, so nothing ever observed the per-move laser power: the trace only
  ever saw the speed that arrived with an `M3`/`M4`. Both handlers are
  implemented (the table hoisted to file scope) and report to `sim_trace`, and
  `spindleSetState()` reports power as a fraction of the spindle's full scale
  rather than a raw RPM, which is the unit the trace records.
- **`driver.c` — the spindle's laser capability.** Upstream also leaves the
  `spindle_update_caps()` call inside `spindleConfig()` commented out, and it
  is the one call that derives `spindle_cap_t::laser` from `settings.mode`.
  Without it the capability keeps the value it was given when the spindle was
  first selected — the `$32` the controller BOOTED with — so the `$32=1` that
  provisioning writes afterwards moved the core into laser mode while leaving
  the spindle a plain spindle. `gcode.c` consults the SPINDLE for that
  ("`if((laser = spindle_is_laser(sspindle)))`"), so every `S` word on a `G1`
  was taken for a spindle speed change and got a `protocol_buffer_synchronize()`
  of its own: the lookahead was drained before every raster pixel, each move
  ran rest-to-rest, and the planner sat empty for the whole job. The same
  symptom as the `mcu.c` entry above and the other half of it — on a
  controller with no stored settings yet (a fresh install, where `EEPROM.DAT`
  does not exist) a 2.4 k-line raster came out at 126 s against 17 s, and
  nothing about the settings readback showed it: `$$` reported `$32=1` either
  way. `tests/unit/test_offline_simulation.cpp` pins it, from a blank
  controller and as its first case, because the capability lives in the core's
  statics and survives `hazor_sim_stop()` — any earlier boot in the same
  process hides the defect entirely.
- **`hazor_sim.c`, `driver.c`, `simulator.h`, `mcu.c`, `serial.c` — booting the
  firmware MORE THAN ONCE per process.** Upstream never does (its `main()`
  exits), so several per-boot statics were never reset and the second instance
  came up mute: it printed its banner and then answered nothing, or corrupted
  the heap. Four distinct causes, all fixed here:
  - `hazor_sim_stop()` asks the firmware to leave through its own door —
    `CMD_EXIT` (Ctrl-C), which sets `sys.flags.exit` so `protocol_main_loop()`
    returns and `driverRelease()` (new, `driver.c`) declines to loop again, so
    `grbl_enter()` unwinds. Exiting the thread from inside a core callback
    instead left the task dispatcher's `static volatile bool lock`
    (`grbl/grbllib.c`) set for the life of the process, after which the core
    never dispatched another realtime event. `sim_process_realtime()` therefore
    yields with `sim_host_yield()` rather than `sim_yield()`: it must not be
    the place the thread dies.
  - `sim.release_requested` (new, `simulator.h`) carries that request instead
    of `sim.exit`, because `exit_REQ` also tells `print_steps()` to stop the
    simulator thread as soon as the machine looks idle — and the firmware needs
    that thread alive to receive the `CMD_EXIT` byte at all.
  - `hazor_sim_start()` calls `mcu_reset()` before either thread runs:
    otherwise the simulator thread could clock timers the previous instance had
    left enabled into a half-initialised core. It also used to clear the serial
    feed's per-boot pacing state, which starved the second boot's UART; the
    delivery-rate change above retired that state altogether.
  - `serialInit()` resets the UART buffers and the realtime-command handler.
    The handler installed by the previous instance claimed every arriving byte
    as already handled.
- **`driver.c/.h`, `simulator.c`, `mcu.c` — stepper segment-buffer pacing at
  accelerated speed.** On a real MCU `st_prep_buffer()` runs at MHz speeds
  between stepper ticks, so the 9-slot `segment_buffer` never underruns while
  blocks remain in the planner. At `speedup = 0` (`OfflineSimulator`),
  `sim_loop()` jumps from ISR to ISR in tens of microseconds of wall time and
  can drain all 9 segments whenever the grbl thread yields, plans a move or is
  preempted. The stepper ISR treats an empty `segment_buffer` as cycle
  completion (`st_go_idle()` + `EXEC_CYCLE_COMPLETE`); if that lands while the
  grbl thread is inside `protocol_buffer_synchronize()` (every `M5`, `M3`/`M4`
  change, `M9`, `G4`), `sys_state` drops to `STATE_IDLE` with blocks still in
  the planner and the synchronize loop spins forever because
  `protocol_auto_cycle_start()` is only called before the loop. `driver.c` now
  tracks distinct segments consumed per `sim.grbl_pulse` beat
  (`SIM_SEGMENTS_PER_PULSE = 2`) and `sim_loop()` pauses simulated time and
  yields (`driver_stepper_needs_prep()` / `driver_sim_yield()`) until the grbl
  thread completes a realtime pass, keeping at least half of `segment_buffer`
  filled without distorting simulated time. `mcu_timer_enable()` also pairs a
  release fence with timer enable so `load`/`value` writes are visible before
  the simulator thread observes the timer enabled.
- **`serial.c` — lost TX-interrupt wakeup race.** `uart_interrupt_handler()`
  cleared `uart.tx_irq_enable` on the simulator thread after seeing
  `bptr == txbuffer.head`, which could overwrite `uart.tx_irq_enable = 1`
  written concurrently by `serialPutC()` on the grbl thread for a newly queued
  byte, stranding replies (`ok` / status reports) in `txbuffer`. Both sides now
  use a `seq_cst` Dekker re-check.

Nothing else was altered; every other file is byte-identical to upstream, which
is what keeps future merges mechanical.

## Firmware sources (not in this directory, not in git)

The grblHAL core and the SD card plugin are consumed essentially unmodified —
one patch, below — so they are treated as dependencies rather than incorporated
source. They live under `3rdparty/grblhal/` — gitignored like every other
dependency — and are populated once per checkout by
`scripts/build/fetch-grblhal.sh`:

| Dependency | Upstream | Pinned commit |
|---|---|---|
| `3rdparty/grblhal/grbl` | https://github.com/grblHAL/core | `ffbb587ad527ca7caef2c2ec219a4f755dbd348e` |
| `3rdparty/grblhal/sdcard` | https://github.com/grblHAL/Plugin_SD_card | `25fc177a10a3adf0257412d61550e1ef43695f1d` |

Both are GPL-3.0. The commits are pinned in `scripts/build/versions.sh` and
verified by `scripts/build.sh --prepare`; they are bumped **together**, because
the Simulator repository tracks core API changes in lockstep (its history is a
run of "Updated submodules" / "Updated for core change" commits).

The directory names are load-bearing: the core includes its own headers as
`"grbl/hal.h"`, so the include root is `3rdparty/grblhal/` with the core in
`grbl/` beneath it — the same layout as upstream's `src/grbl` and
`src/sdcard`.

### The one patch

`scripts/build/patches/` holds patches that `fetch-grblhal.sh` applies after
checkout, tracked in git because `3rdparty/` is not. There is currently one:

| Patch | What it fixes |
|---|---|
| `grbl-core-nvs-buffer-free-clears-pointer.patch` | `nvs_buffer_free()` frees the NVS buffer without clearing `nvsbuffer.addr`, and `nvs_buffer_alloc()` only allocates when that pointer is NULL — so the second `grbl_enter()` in a process runs the settings layer through freed memory. Heap corruption, then a jump through a null pointer inside `protocol_main_loop()`. |

It is not the "Simulator: fix for double free bug" of core build 20251023
(grblHAL/Simulator issue #17), which the pinned commit already includes, and it
is still present on `grblHAL/core` master — so bumping the pin will not retire
it. The patch file itself carries the full reasoning and the crash it produces;
read it before changing anything there. Applying is idempotent, and a patch
that stops applying is a hard error from the fetch script rather than something
it forces through.
