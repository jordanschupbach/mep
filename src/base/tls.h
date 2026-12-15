#ifndef MEP_BASE_TLS_H
#define MEP_BASE_TLS_H

// TinyCC has no _Thread_local. Give each zero-initialized variable its
// own pthread key. The accessor lives in the defining translation unit,
// so external declarations see the same slot from every caller.
#ifdef __TINYC__
#include <pthread.h>
#include <stdlib.h>

#define MEP_TLS_DECLARE(type, name) type *name##_slot(void)
#define MEP_TLS_DEFINE(scope, type, name)                                         \
    static pthread_key_t name##_key;                                             \
    static pthread_once_t name##_once = PTHREAD_ONCE_INIT;                       \
    static void name##_make_key(void) {                                          \
        if (pthread_key_create(&name##_key, free)) abort();                      \
    }                                                                            \
    scope type *name##_slot(void) {                                              \
        if (pthread_once(&name##_once, name##_make_key)) abort();                \
        void *ptr = pthread_getspecific(name##_key);                             \
        if (!ptr) {                                                              \
            ptr = calloc(1, sizeof(type));                                       \
            if (!ptr || pthread_setspecific(name##_key, ptr)) abort();           \
        }                                                                        \
        return ptr;                                                              \
    }
#else
#define MEP_TLS_DECLARE(type, name) extern _Thread_local type name
#define MEP_TLS_DEFINE(scope, type, name) scope _Thread_local type name;
#endif

#endif
