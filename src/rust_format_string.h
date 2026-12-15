#ifndef RUST_FORMAT_STRING_H
#define RUST_FORMAT_STRING_H

#include "rust_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

bool rust_format_string_next_cluster(StrView* remaining, StrView* cluster);
bool rust_format_string_cluster_space(StrView cluster);
bool rust_format_string_cluster_punctuation(StrView cluster);
void rust_format_string_strip_continuations(Str* out, StrView text);
StrView rust_format_string_trim_keep_newline(StrView text);

typedef struct {
    StrView opener, closer, line_start, line_end, indent;
    size_t width, max_width, continuation_width;
    bool trim_end;
} RustFormatStringLayout;
bool rust_format_wrap_string(Str* out, StrView original, RustFormatStringLayout layout);

#ifdef __cplusplus
}
#endif

#endif
