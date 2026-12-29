#ifndef MEP_BASE_WOULD_BLOCK_H
#define MEP_BASE_WOULD_BLOCK_H

/// @file
/// Whether a failed read or write on a non-blocking descriptor only means "not now".

#include <errno.h>
#include <stdbool.h>

/** @brief True when `error` (an errno value) is EAGAIN or EWOULDBLOCK, which are one value on most systems and two on others. */
static inline bool error_would_block(int error) {
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    if (error == EWOULDBLOCK) return true;
#endif
    return error == EAGAIN;
}

#endif
