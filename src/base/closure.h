#ifndef MEP_BASE_CLOSURE_H
#define MEP_BASE_CLOSURE_H

// Callbacks (C_MIGRATION_PLAN.md Stage 1): what lambdas and std::function
// were. The convention throughout mep's C is a function pointer whose
// first parameter is a `void *ctx`, passed alongside the context it gets:
//
//     typedef void (*LineFn)(void *ctx, StrView line);
//     void each_line(StrView text, LineFn fn, void *ctx);
//
// A lambda's captures become a struct the caller fills in and passes as
// ctx. When a callback is stored rather than called right away (a job's
// completion handler, an event subscription), store the pair together;
// Closure is that pair for the common no-argument case, and a struct like
// it with its own fn type serves any other signature.
//
// Who owns ctx is part of each API's contract. Where the callee keeps it,
// the API takes a `void (*free_ctx)(void *ctx)` too (or documents that
// the caller keeps ctx alive until a matching cancel/unsubscribe).

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Closure {
    void (*fn)(void *ctx);
    void *ctx;
} Closure;

typedef void (*ClosureFreeFn)(void *ctx);

static inline void closure_call(Closure c) {
    if (c.fn) c.fn(c.ctx);
}

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_CLOSURE_H
