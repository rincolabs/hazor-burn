/*
  hazor_sim.c - the embedded replacement for the stock simulator's main.c.

  Keeps the upstream startup order (platform_init -> sim hooks ->
  init_simulator -> firmware thread -> sim_loop) and drops only what belongs to
  a command-line program: argv parsing, the raw terminal, the listening socket.

  sim.getchar/sim.putchar are the indirection the simulator already uses to
  choose between stdin/stdout and a socket; pointing them at two in-memory
  rings leaves the firmware's own UART path (serial.c's ISR, the core's stream
  handling, realtime command recognition) completely untouched. Responses are
  therefore produced by the firmware, never synthesised here.

  Part of Hazor Burn. grblHAL is GPL-3.0; see PROVENANCE.md.
*/

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "hazor_sim.h"

#include "eeprom.h"
#include "grbl_interface.h"
#include "mcu.h"
#include "simulator.h"

#include "grbl/grbl.h"     // CMD_EXIT
#include "grbl/grbllib.h"

// --- the globals main.c used to own ------------------------------------------

arg_vars_t args;

// grbl_interface.c writes the block log and the step log through these without
// checking them: driver.c calls grbl_print_recent_block() for every planned
// block, which fprintf()s to args.block_out_file. A null FILE* there is a
// crash, so the embedded build needs a real sink even though nothing reads it.
static FILE *null_sink;

static FILE *open_null_sink (void)
{
#ifdef PLATFORM_WINDOWS
    return fopen("NUL", "w");
#else
    return fopen("/dev/null", "w");
#endif
}

// --- byte rings --------------------------------------------------------------
//
// One producer and one consumer per direction (the host fills rx and drains tx;
// the simulator thread drains rx and fills tx), so a pair of SPSC rings with
// acquire/release indices is enough -- the same discipline serial.c already
// uses for the firmware's own buffers. No mutex sits between the UART ISR and
// the UI thread.

#define RING_SIZE 8192u
#define RING_MASK (RING_SIZE - 1u)

typedef struct {
    uint8_t data[RING_SIZE];
    _Atomic unsigned head; // producer
    _Atomic unsigned tail; // consumer
} ring_t;

static ring_t rx_ring; // host -> firmware
static ring_t tx_ring; // firmware -> host

static void ring_reset (ring_t *ring)
{
    atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
}

static size_t ring_push (ring_t *ring, const uint8_t *src, size_t len)
{
    unsigned head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    unsigned tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t pushed = 0;

    while (pushed < len && ((head + 1u) & RING_MASK) != (tail & RING_MASK)) {
        ring->data[head & RING_MASK] = src[pushed++];
        head++;
    }

    atomic_store_explicit(&ring->head, head, memory_order_release);

    return pushed;
}

static size_t ring_pop (ring_t *ring, uint8_t *dst, size_t cap)
{
    unsigned tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    unsigned head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t popped = 0;

    while (popped < cap && (tail & RING_MASK) != (head & RING_MASK)) {
        dst[popped++] = ring->data[tail & RING_MASK];
        tail++;
    }

    atomic_store_explicit(&ring->tail, tail, memory_order_release);

    return popped;
}

// --- the two sim hooks that used to be stdin/stdout --------------------------

static hazor_sim_notify_fn notify_fn;
static void *notify_user;

// A REALTIME BYTE'S OWN LANE.
//
// On real hardware a realtime command is recognised by the UART handler as it
// arrives, ahead of the line buffer, so it overtakes everything the sender has
// already put on the wire. The rx ring alone could not do that: a CMD_EXIT
// pushed into it waits behind however much G-code is still queued, and is
// dropped outright when the ring happens to be full -- which is exactly the
// moment a shutdown is most likely to be asked for. One atomic, read first,
// restores the overtaking the firmware's own path assumes.
static _Atomic int rt_byte;

// 0 means "no byte this slot", which is exactly what the stdin and socket
// pollers upstream return when nothing is pending.
static uint8_t sim_rx_byte (void)
{
    const int rt = atomic_exchange(&rt_byte, 0);

    if (rt)
        return (uint8_t)rt;

    uint8_t byte = 0;

    return ring_pop(&rx_ring, &byte, 1) == 1 ? byte : 0;
}

static void sim_tx_byte (uint8_t byte)
{
    // A real UART stalls the firmware when the host stops reading; dropping
    // the byte instead delivered status lines with holes punched through them
    // ("<Jog|MPo:11300,144.58,300.000|Bf:89,023"), which parse as garbage.
    while (ring_push(&tx_ring, &byte, 1) == 0) {
        // Shutting down, or a host that will never drain again: giving up
        // beats hanging the join in hazor_sim_stop().
        if (sim.exit == exit_OK)
            return;
        if (notify_fn)
            notify_fn(notify_user);
        platform_sleep(200);
    }

    // GRBL is a line protocol, so a completed line is the useful wake-up point
    // for the host; notifying per byte would wake it ~11k times a simulated
    // second for nothing.
    if (byte == '\n' && notify_fn)
        notify_fn(notify_user);
}

// --- lifecycle ---------------------------------------------------------------

static plat_thread_t *firmware_thread;
static plat_thread_t *sim_thread;
static int running;
// Set once grbl_enter() has unwound on its own, which is the only shutdown
// that leaves the core's statics fit for another instance (see hazor_sim_stop).
static _Atomic int firmware_left;
// A firmware thread that would not leave. Nothing may boot after that: a
// second grbl_enter() would run over one `hal`, one `sys` and one planner that
// a live thread is still using, and the result is not a failure that reports
// itself -- it is two firmwares answering one UART. See hazor_sim_stop().
static int poisoned;

PLAT_THREAD_FUNC(firmware_main, exit_flag)
{
    (void)exit_flag;

    grbl_enter(); // returns when the firmware is told to exit (CMD_EXIT)

    atomic_store(&firmware_left, 1);

    return 0;
}

PLAT_THREAD_FUNC(sim_main, exit_flag)
{
    (void)exit_flag;

    sim_loop(); // returns once sim.exit reaches exit_OK

    return 0;
}

hazor_sim_status_t hazor_sim_start (const hazor_sim_config_t *config)
{
    static char eeprom_name[512];

    if (running)
        return HAZOR_SIM_ERR_ALREADY_RUNNING;

    if (poisoned)
        return HAZOR_SIM_ERR_POISONED;

    null_sink = open_null_sink();

    memset(&args, 0, sizeof(arg_vars_t));
    args.block_out_file = null_sink;
    args.step_out_file = null_sink;
    args.serial_out_file = null_sink;
    args.comment_char = 0;
    args.step_time = 0.0;   // no step logging, and it keeps print_steps() cheap
    args.speedup = config && config->speedup >= 0.0f ? config->speedup : 1.0f;
    args.port = 0;          // no socket: the rings are the UART

    snprintf(eeprom_name, sizeof(eeprom_name), "%s",
             config && config->eeprom_path ? config->eeprom_path : "EEPROM.DAT");
    set_eeprom_name(eeprom_name);

    ring_reset(&rx_ring);
    ring_reset(&tx_ring);
    atomic_store(&rt_byte, 0);
    atomic_store(&firmware_left, 0);

    platform_init();

    sim.exit = exit_NO;
    sim.release_requested = 0;
    sim.masterclock = 0;
    sim.started = 0;
    sim.grbl_pulse = 0;
    sim.socket_fd = 0;      // also keeps grbl_per_byte() off the host keyboard

    sim.on_init = grbl_app_init;
    sim.on_shutdown = grbl_app_exit;
    sim.on_tick = grbl_per_tick;
    sim.on_byte = grbl_per_byte;

    init_simulator();

    // Blank hardware before either thread runs. driver_init() resets the MCU
    // too, but that happens on the FIRMWARE thread -- so on a second boot the
    // simulator thread could start clocking timers and firing ISRs that the
    // previous instance had left enabled, into a core halfway through
    // re-initialising itself.
    mcu_reset();

    sim.getchar = sim_rx_byte;
    sim.putchar = sim_tx_byte;

    // Order matters: the firmware has to be running before sim_loop() starts
    // delivering bytes, because simulate_serial() gates input on the firmware's
    // boot heartbeat (sim.grbl_pulse).
    if (!(firmware_thread = platform_start_thread(firmware_main))) {
        platform_terminate();
        return HAZOR_SIM_ERR_THREAD;
    }

    if (!(sim_thread = platform_start_thread(sim_main))) {
        platform_kill_thread(firmware_thread);
        firmware_thread = NULL;
        platform_terminate();
        return HAZOR_SIM_ERR_THREAD;
    }

    running = 1;

    return HAZOR_SIM_OK;
}

// How long each stage of the shutdown is given, in milliseconds of WALL time.
// The polite route is short because it either works at once or not at all: the
// firmware answers a realtime byte within a simulated millisecond, and
// simulated time runs hundreds of times faster than this. The direct route
// gets the longer budget, because what it waits for is a thread unwinding
// through its own cleanup rather than a message being noticed.
#define STOP_UART_WAIT_MS   300
#define STOP_DIRECT_WAIT_MS 1700
#define STOP_JOIN_MS        1000

// Keeps sim_tx_byte() from blocking the simulator thread while a shutdown is in
// progress. That thread IS the simulated clock, so a full tx ring there stops
// time -- and then nothing the firmware has to do in order to leave can
// happen, including noticing that it was asked to. Discarding is right: the
// run is over and nobody is going to read these.
//
// Same thread as the host's own reader (OfflineSimulator calls this from its
// worker, SimulatorEngine from the UI thread, each after its own last read), so
// the ring keeps its single consumer.
static void drain_tx_discard (void)
{
    uint8_t scratch[512];

    while (ring_pop(&tx_ring, scratch, sizeof(scratch)) > 0)
        ;
}

// 1 once grbl_enter() has returned. Drains output throughout, so the wait
// cannot be the reason the thing it waits for never happens.
static int await_firmware_exit (int timeout_ms)
{
    for (int waited_ms = 0; waited_ms < timeout_ms; waited_ms += 10) {
        if (atomic_load(&firmware_left))
            return 1;
        drain_tx_discard();
        platform_sleep(10 * 1000);
    }

    return atomic_load(&firmware_left);
}

hazor_sim_status_t hazor_sim_stop (void)
{
    if (!running)
        return HAZOR_SIM_ERR_NOT_RUNNING;

    // A shutdown was asked for: this is what driverRelease() reads, so the
    // firmware's main loop unwinds instead of starting over. Set BEFORE
    // anything asks it to exit, or the loop restarts before the flag is seen.
    sim.release_requested = 1;

    // STAGE 1, the firmware's own way out. Ctrl-C (CMD_EXIT, grbl.h) resets
    // motion and sets sys.flags.exit, protocol_main_loop() returns,
    // driverRelease() declines to loop again and grbl_enter() unwinds -- which
    // is what makes the NEXT instance in this process viable. Shutting down any
    // other way (exiting the thread from inside a core callback) leaves the
    // task dispatcher's static re-entrancy guard set, and the next firmware
    // then boots, prints its banner and never receives another byte.
    //
    // It goes through the realtime lane rather than the ring, so a queued job
    // cannot delay it and a full ring cannot swallow it. The simulator thread
    // still has to be running for the byte to be delivered at all: the UART is
    // clocked by simulated time.
    atomic_store(&rt_byte, CMD_EXIT);

    if (!await_firmware_exit(STOP_UART_WAIT_MS)) {
        // STAGE 2, the same request without the UART in the way. Everything
        // stage 1 depends on -- a running clock, a byte slot, room in the
        // receive buffer, a firmware that still services its interrupts -- is
        // a thing that can be broken, and a forced stop is asked for precisely
        // when something is. grbl_request_exit() makes the two writes
        // CMD_EXIT's handler would have made, straight into the core.
        grbl_request_exit();
        await_firmware_exit(STOP_DIRECT_WAIT_MS);
    }

    const int left = atomic_load(&firmware_left);

    // Only now: this is what lets the grbl thread leave through sim_yield(),
    // and it also stops the clock, so it must come after everything above that
    // needed the clock to run.
    sim.exit = exit_OK;

    platform_stop_thread(sim_thread);
    sim_thread = NULL;

    // Joined, not cancelled: sim_yield() lets the grbl thread leave on its own
    // now that sim.exit is exit_OK. Cancelling it could stop it holding the
    // stdio lock of the EEPROM file or the allocator's, which the next start
    // would then deadlock on.
    if (!left && !platform_join_thread(firmware_thread, STOP_JOIN_MS)) {
        // Nothing reached it. pthread_cancel() is not a way out of here
        // either: every spin loop on that thread passes through sched_yield(),
        // which is not a cancellation point, so the request would simply never
        // be acted on -- and this function would return having left a thread
        // running inside the core. Say so instead, and refuse to boot again:
        // freeing the peripherals below, or starting a second grbl_enter()
        // over them, turns a thread that is merely stuck into memory two
        // firmwares are writing.
        poisoned = 1;
        firmware_thread = NULL;
        running = 0;

        return HAZOR_SIM_ERR_STUCK;
    }
    firmware_thread = NULL;

    // After the threads: this frees the peripherals their ISRs and main loop
    // were still reading.
    shutdown_simulator();

    eeprom_close();
    platform_terminate();

    if (null_sink) {
        fclose(null_sink);
        null_sink = NULL;
    }

    running = 0;

    return HAZOR_SIM_OK;
}

int hazor_sim_is_running (void)
{
    return running;
}

size_t hazor_sim_write (const uint8_t *data, size_t len)
{
    return running ? ring_push(&rx_ring, data, len) : 0;
}

size_t hazor_sim_read (uint8_t *dst, size_t cap)
{
    return ring_pop(&tx_ring, dst, cap);
}

void hazor_sim_set_notify (hazor_sim_notify_fn fn, void *user)
{
    notify_user = user;
    notify_fn = fn;
}
