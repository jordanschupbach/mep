#ifndef RUST_FORMAT_OVERFLOW_CORE_H
#define RUST_FORMAT_OVERFLOW_CORE_H

#include "rust_format_shape.h"
#include "rust_format_text.h"
#include "rust_format_list_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

bool rust_format_overflow_special(StrView callee, bool macro, bool attribute, bool modern, size_t* before);
typedef struct { RustFormatShape single, nested; size_t width; } RustFormatOverflowShapes;
RustFormatOverflowShapes rust_format_overflow_shapes(RustFormatShape shape, StrView callee,
                                                     size_t tab_spaces, size_t max_width);
typedef struct {
    StrView callee, open, close, items, inner_indent, outer_indent;
    size_t width;
    bool block_indent, modern, in_macro, extendable;
} RustFormatOverflowCall;
void rust_format_spell_overflow_call(Str* out, RustFormatOverflowCall call);

typedef StrView (*RustFormatOverflowTextAt)(const void* context, size_t index);
bool rust_format_overflow_last_shape(RustFormatShape* shape, size_t count, bool single_nested_call,
                                      size_t args_max_width, RustFormatOverflowTextAt at, const void* context);
enum { RUST_OVERFLOW_REWRITE_LAST, RUST_OVERFLOW_KEEP_LAST, RUST_OVERFLOW_TRY_UNBROKEN };
uint8_t rust_format_overflow_last_action(size_t count, bool horizontal, StrView candidate);
bool rust_format_overflow_single_arg(StrView arg, bool has_comment, size_t used, size_t budget);

typedef struct {
    RustFormatListMeasureAt measure;
    bool (*special)(const void* context, size_t* before, bool* simple);
    bool (*simple)(const void* context);
} RustFormatOverflowTacticOps;
uint8_t rust_format_overflow_tactic(size_t count, size_t auto_width, size_t inline_width,
                                    size_t nested_width, size_t short_width, const RustFormatOverflowTacticOps* ops,
                                    const void* context, size_t* special);
bool rust_format_overflow_ends_with_newline(uint8_t tactic, bool block_indent);

#ifdef __cplusplus
}
#endif

#endif
