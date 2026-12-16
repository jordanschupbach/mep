#ifndef MEP_BASE_THREAD_H
#define MEP_BASE_THREAD_H

// Threads, locks and atomics (C_MIGRATION_PLAN.md Stage 1): what
// std::thread, std::mutex, std::condition_variable and std::atomic were.
// C11's <threads.h> would do, but macOS has none, so this sits on
// pthreads, or Win32 on Windows. The atomics are sequentially consistent,
// std::atomic's default.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
// Only the handle types; <windows.h> stays out of every includer.
typedef void *MepWinHandle;
#else
#include <pthread.h>
#endif

typedef void (*ThreadFn)(void *ctx);

typedef struct Thread {
#ifdef _WIN32
    MepWinHandle handle;
#else
    pthread_t handle;
#endif
    bool started;
} Thread;

/** @brief Runs fn(ctx) on a new thread. */
bool thread_start(Thread *t, ThreadFn fn, void *ctx);
/** @brief thread_start with a stack of `stack_bytes` (address space: pages are committed as touched); 0 is the default. */
bool thread_start_stack(Thread *t, ThreadFn fn, void *ctx, size_t stack_bytes);
/** @brief Waits for the thread to finish; a no-op if it never started. */
void thread_join(Thread *t);
/** @brief Lets a started thread run on unjoined; its resources go when it ends. */
void thread_detach(Thread *t);
/** @brief The online hardware threads (std::thread::hardware_concurrency); 0 when unknown. */
int thread_hardware_concurrency(void);

typedef struct Mutex {
#ifdef _WIN32
    void *srw;  // SRWLOCK, which is one pointer
#else
    pthread_mutex_t m;
#endif
} Mutex;

void mutex_init(Mutex *m);
void mutex_destroy(Mutex *m);
void mutex_lock(Mutex *m);
void mutex_unlock(Mutex *m);
/** @brief Locks only if that needs no waiting; true when it did. */
bool mutex_try_lock(Mutex *m);

typedef struct Cond {
#ifdef _WIN32
    void *cv;  // CONDITION_VARIABLE, also one pointer
#else
    pthread_cond_t c;
#endif
} Cond;

void cond_init(Cond *c);
void cond_destroy(Cond *c);
/** @brief Unlocks `m`, waits for a signal, relocks `m`. Spurious wakeups happen: wait in a loop. */
void cond_wait(Cond *c, Mutex *m);
/** @brief As cond_wait, giving up after `ms` milliseconds; false on timeout. */
bool cond_wait_ms(Cond *c, Mutex *m, uint32_t ms);
void cond_signal(Cond *c);
void cond_broadcast(Cond *c);

/**
 * @brief Run-exactly-once, for lazy initialization reachable from several
 * threads (what a C++ function-local static gave for free):
 *     static Once once = ONCE_INIT;
 *     once_run(&once, init_fn);
 */
typedef struct Once {
#ifdef _WIN32
    void *init_once;  // INIT_ONCE, one pointer
#else
    pthread_once_t o;
#endif
} Once;

#ifdef _WIN32
#define ONCE_INIT {NULL}
#else
#define ONCE_INIT {PTHREAD_ONCE_INIT}
#endif

void once_run(Once *once, void (*fn)(void));

/** @brief Blocks the calling thread for about `ms` milliseconds. */
void thread_sleep_ms(uint32_t ms);

/** @brief A monotonic clock (never set back), in nanoseconds from an arbitrary origin. */
int64_t time_monotonic_ns(void);

typedef struct AtomicInt {
    volatile int64_t v;  // only through the functions below
} AtomicInt;

int64_t atomic_int_load(const AtomicInt *a);
void atomic_int_store(AtomicInt *a, int64_t v);
/** @brief Adds `delta`; returns the value before. */
int64_t atomic_int_add(AtomicInt *a, int64_t delta);
/** @brief Sets to `desired` if it equals `*expected`; otherwise stores the current value in `*expected`. */
bool atomic_int_cas(AtomicInt *a, int64_t *expected, int64_t desired);

#endif  // MEP_BASE_THREAD_H
