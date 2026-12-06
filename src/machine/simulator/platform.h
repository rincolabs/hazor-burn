#ifndef platform_h

#ifdef  PLATFORM_LINUX
#include "platform_linux.h"
#elif  PLATFORM_OSX
#include "platform_osx.h"
#else
#include "platform_windows.h"
#endif

#define platform_h
#include <inttypes.h>

void platform_init();
void platform_terminate();

plat_thread_t* platform_start_thread(plat_threadfunc_t func);
void platform_stop_thread(plat_thread_t* thread);
void platform_kill_thread(plat_thread_t* thread);
// Ends the CALLING thread. grbl_enter() has no return path, so the grbl thread
// needs a way out that is not a cancellation from somewhere else.
void platform_thread_exit(void);
// 1 when the thread ended within the deadline, 0 on timeout.
int platform_join_thread(plat_thread_t* thread, long timeout_ms);

uint32_t  platform_ns();  //monotonically increasing nanoseconds since program start.
void platform_sleep(long microsec); //sleep for suggested time in microsec.

uint8_t platform_poll_stdin(); //non-blocking stdin read - returns 0 if no char present, 0xFF for EOF

#endif
