/* Minimal replacement for newlib's sys/lock.h, so libctru's public headers
 * (3ds/synchronization.h) compile on Linux. LightLock becomes a pthread
 * mutex; the shim implements LightLock_* on top of it. */
#ifndef _SYS_LOCK_H_
#define _SYS_LOCK_H_

#include <pthread.h>

typedef struct { pthread_mutex_t m; } _LOCK_T;
typedef struct { pthread_mutex_t m; } _LOCK_RECURSIVE_T;

#endif
