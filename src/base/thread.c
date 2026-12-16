#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // clock_gettime/pthread under -std=c17
#endif

#include "base/thread.h"

#include <errno.h>
#include <stdlib.h>
#include <time.h>

#include "base/mem.h"

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#endif

#ifndef _WIN32
#include <stdatomic.h>
#include <unistd.h>
#endif

typedef struct ThreadStart {
    ThreadFn fn;
    void *ctx;
} ThreadStart;

#ifdef _WIN32

static unsigned __stdcall thread_main(void *p) {
    ThreadStart s = *(ThreadStart *)p;
    free(p);
    s.fn(s.ctx);
    return 0;
}

bool thread_start(Thread *t, ThreadFn fn, void *ctx) { return thread_start_stack(t, fn, ctx, 0); }

bool thread_start_stack(Thread *t, ThreadFn fn, void *ctx, size_t stack_bytes) {
    ThreadStart *s = (ThreadStart *)xmalloc(sizeof *s);
    s->fn = fn;
    s->ctx = ctx;
    uintptr_t h = _beginthreadex(NULL, (unsigned)stack_bytes, thread_main, s, 0, NULL);
    if (h == 0) {
        free(s);
        t->started = false;
        return false;
    }
    t->handle = (MepWinHandle)h;
    t->started = true;
    return true;
}

void thread_join(Thread *t) {
    if (!t->started) return;
    WaitForSingleObject((HANDLE)t->handle, INFINITE);
    CloseHandle((HANDLE)t->handle);
    t->started = false;
}

void thread_detach(Thread *t) {
    if (!t->started) return;
    CloseHandle((HANDLE)t->handle);
    t->started = false;
}

void mutex_init(Mutex *m) { InitializeSRWLock((PSRWLOCK)&m->srw); }
void mutex_destroy(Mutex *m) { (void)m; }
void mutex_lock(Mutex *m) { AcquireSRWLockExclusive((PSRWLOCK)&m->srw); }
void mutex_unlock(Mutex *m) { ReleaseSRWLockExclusive((PSRWLOCK)&m->srw); }
bool mutex_try_lock(Mutex *m) { return TryAcquireSRWLockExclusive((PSRWLOCK)&m->srw) != 0; }

void cond_init(Cond *c) { InitializeConditionVariable((PCONDITION_VARIABLE)&c->cv); }
void cond_destroy(Cond *c) { (void)c; }
void cond_wait(Cond *c, Mutex *m) { SleepConditionVariableSRW((PCONDITION_VARIABLE)&c->cv, (PSRWLOCK)&m->srw, INFINITE, 0); }
bool cond_wait_ms(Cond *c, Mutex *m, uint32_t ms) {
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)&c->cv, (PSRWLOCK)&m->srw, ms, 0) != 0;
}
void cond_signal(Cond *c) { WakeConditionVariable((PCONDITION_VARIABLE)&c->cv); }
void cond_broadcast(Cond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)&c->cv); }

static BOOL CALLBACK once_trampoline(PINIT_ONCE once, PVOID fn, PVOID *ctx) {
    (void)once;
    (void)ctx;
    ((void (*)(void))fn)();
    return TRUE;
}

void once_run(Once *once, void (*fn)(void)) {
    InitOnceExecuteOnce((PINIT_ONCE)&once->init_once, once_trampoline, (PVOID)fn, NULL);
}

int64_t atomic_int_load(const AtomicInt *a) {
    return InterlockedCompareExchange64((volatile LONG64 *)&a->v, 0, 0);
}
void atomic_int_store(AtomicInt *a, int64_t v) { InterlockedExchange64((volatile LONG64 *)&a->v, v); }
int64_t atomic_int_add(AtomicInt *a, int64_t d) { return InterlockedExchangeAdd64((volatile LONG64 *)&a->v, d); }
bool atomic_int_cas(AtomicInt *a, int64_t *expected, int64_t desired) {
    LONG64 prev = InterlockedCompareExchange64((volatile LONG64 *)&a->v, desired, *expected);
    if (prev == *expected) return true;
    *expected = prev;
    return false;
}

#else  // POSIX

static void *thread_main(void *p) {
    ThreadStart s = *(ThreadStart *)p;
    free(p);
    s.fn(s.ctx);
    return NULL;
}

bool thread_start(Thread *t, ThreadFn fn, void *ctx) { return thread_start_stack(t, fn, ctx, 0); }

bool thread_start_stack(Thread *t, ThreadFn fn, void *ctx, size_t stack_bytes) {
    ThreadStart *s = (ThreadStart *)xmalloc(sizeof *s);
    s->fn = fn;
    s->ctx = ctx;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stack_bytes) pthread_attr_setstacksize(&attr, stack_bytes);
    const int rc = pthread_create(&t->handle, &attr, thread_main, s);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(s);
        t->started = false;
        return false;
    }
    t->started = true;
    return true;
}

void thread_join(Thread *t) {
    if (!t->started) return;
    pthread_join(t->handle, NULL);
    t->started = false;
}

void thread_detach(Thread *t) {
    if (!t->started) return;
    pthread_detach(t->handle);
    t->started = false;
}

void mutex_init(Mutex *m) { pthread_mutex_init(&m->m, NULL); }
void mutex_destroy(Mutex *m) { pthread_mutex_destroy(&m->m); }
void mutex_lock(Mutex *m) { pthread_mutex_lock(&m->m); }
void mutex_unlock(Mutex *m) { pthread_mutex_unlock(&m->m); }
bool mutex_try_lock(Mutex *m) { return pthread_mutex_trylock(&m->m) == 0; }

void cond_init(Cond *c) { pthread_cond_init(&c->c, NULL); }
void cond_destroy(Cond *c) { pthread_cond_destroy(&c->c); }
void cond_wait(Cond *c, Mutex *m) { pthread_cond_wait(&c->c, &m->m); }

bool cond_wait_ms(Cond *c, Mutex *m, uint32_t ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(ms / 1000u);
    ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) == 0;
}

void once_run(Once *once, void (*fn)(void)) { pthread_once(&once->o, fn); }

void cond_signal(Cond *c) { pthread_cond_signal(&c->c); }
void cond_broadcast(Cond *c) { pthread_cond_broadcast(&c->c); }

// The struct holds a plain int64_t so the header stays includable from
// C++ (where _Atomic is not a thing before C++23); here it is accessed as
// the _Atomic type of the same size and alignment, which the C11 atomics
// on every compiler mep supports treat as lock-free.
#define AS_ATOMIC(a) ((_Atomic int64_t *)(void *)&(a)->v)

int64_t atomic_int_load(const AtomicInt *a) { return atomic_load(AS_ATOMIC((AtomicInt *)a)); }
void atomic_int_store(AtomicInt *a, int64_t v) { atomic_store(AS_ATOMIC(a), v); }
int64_t atomic_int_add(AtomicInt *a, int64_t d) { return atomic_fetch_add(AS_ATOMIC(a), d); }
bool atomic_int_cas(AtomicInt *a, int64_t *expected, int64_t desired) {
    return atomic_compare_exchange_strong(AS_ATOMIC(a), expected, desired);
}

#endif

int64_t time_monotonic_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;  // fixed at boot, so a benign race
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (int64_t)((double)now.QuadPart * 1e9 / (double)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
#endif
}

int thread_hardware_concurrency(void) {
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return (int)info.dwNumberOfProcessors;
#else
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 0;
#endif
}

void thread_sleep_ms(uint32_t ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
#endif
}
