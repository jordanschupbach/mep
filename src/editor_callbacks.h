#ifndef MEP_EDITOR_CALLBACKS_H
#define MEP_EDITOR_CALLBACKS_H

#include "base/closure.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Registering one of these transfers ownership of ctx when ctx_free is
// present. String views are borrowed for the duration of the call.
typedef struct EditorPromptCallback {
    void (*fn)(void *ctx, StrView text);
    void *ctx;
    ClosureFreeFn ctx_free;
} EditorPromptCallback;

typedef struct EditorConfirmCallback {
    void (*fn)(void *ctx, bool confirmed);
    void *ctx;
    ClosureFreeFn ctx_free;
} EditorConfirmCallback;

typedef struct EditorHtmlMeasureCallback {
    int (*fn)(void *ctx, StrView html, StrView base_dir, int cols);
    void *ctx;
    ClosureFreeFn ctx_free;
} EditorHtmlMeasureCallback;

#ifdef __cplusplus
}
#endif

#endif
