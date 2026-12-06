#ifdef platform_h
#error "platform implementation already defined"
#else

#include <stddef.h>
#include <pthread.h>


typedef struct {
  pthread_t tid;
  int exit;
} plat_thread_t;

typedef void*(*plat_threadfunc_t)(void*);
#define PLAT_THREAD_FUNC(name,arg) void* name(void* arg)

#define PLATFORM_EXTRA_CR '\r'

size_t strlcpy(char *dst, const char *src, size_t size);

#endif
