#ifndef MEP_TEST_LINES_H
#define MEP_TEST_LINES_H
#include "base/str.h"
#include <stdlib.h>

// Use inside a block. The array and its strings must outlive any borrowed views.
typedef struct {
    const char *const *items;
    size_t len;
} Lines;
#define LINES(...)                                                                                                     \
    ((Lines){(const char *[]){NULL, __VA_ARGS__} + 1,                                                                  \
             sizeof((const char *[]){NULL, __VA_ARGS__}) / sizeof(const char *) - 1})

static inline StrView *test_line_views(Lines lines) {
    if (!lines.len) return NULL;
    StrView *views = calloc(lines.len, sizeof(*views));
    if (!views) abort();
    for (size_t i = 0; i < lines.len; i++)
        views[i] = sv_from_cstr(lines.items[i]);
    return views;
}
#endif
