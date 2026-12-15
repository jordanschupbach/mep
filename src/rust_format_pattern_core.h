#ifndef RUST_FORMAT_PATTERN_CORE_H
#define RUST_FORMAT_PATTERN_CORE_H

#include "base/str.h"
#include "rust_ast_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const void* sub;
    const void* expr;
    size_t elements, path_segments;
    uint32_t offset, expr_offset;
    RustAstPatKind kind;
    RustAstExprKind expr_kind, operand_kind;
    bool negated;
} RustFormatPatternView;

typedef RustFormatPatternView (*RustFormatPatternInspect)(const void* pattern);
typedef const void* (*RustFormatPatternElement)(const void* pattern, size_t index);
enum { RUST_PATTERN_LONG, RUST_PATTERN_SHORT, RUST_PATTERN_MISSING, RUST_PATTERN_BAD_EXPR, RUST_PATTERN_BAD_NEGATED };
uint8_t rust_format_short_pattern(const void* pattern, StrView text, bool legacy,
                                  RustFormatPatternInspect inspect, RustFormatPatternElement element,
                                  uint32_t* error_offset);
typedef bool (*RustFormatPatternExprOverflow)(const void* context, const void* expr, size_t count);
bool rust_format_pattern_overflow(const void* pattern, size_t count, bool block_indent,
                                  RustFormatPatternInspect inspect, RustFormatPatternExprOverflow expr_overflow,
                                  const void* context);

void rust_format_pattern_rest(Str* out, StrView fields, StrView indent, size_t width, bool trailing_comma);
bool rust_format_tuple_pattern_comma(size_t count, bool has_path, bool last_rest);
bool rust_format_pattern_field_inline(StrView name, StrView pattern, size_t width);
void rust_format_spell_pattern_field(Str* out, StrView name, StrView pattern, StrView indent, bool inline_field);
enum { RUST_PATTERN_RANGE_EXCLUDED, RUST_PATTERN_RANGE_DOTS, RUST_PATTERN_RANGE_INCLUDED };
const char* rust_format_pattern_range_operator(uint8_t kind);

typedef struct {
    uint32_t lo, hi, name_lo, name_hi, sub_lo;
    StrView mut, ref, pin, ref_mut, name;
    size_t width;
    bool has_sub;
} RustFormatBinding;
typedef struct {
    uint32_t (*find)(void* context, uint32_t lo, uint32_t hi, StrView token, bool after);
    bool (*rewrite_sub)(void* context, size_t width, StrView* out);
    bool (*combine)(void* context, StrView left, StrView right, uint32_t lo, uint32_t hi, StrView* out);
} RustFormatBindingOps;
enum { RUST_BINDING_OK, RUST_BINDING_REWRITE_FAILED, RUST_BINDING_WIDTH, RUST_BINDING_PIN, RUST_BINDING_REF_MUT };
uint8_t rust_format_rewrite_binding(RustFormatBinding b, const RustFormatBindingOps* ops, void* context,
                                    StrView* out);

#ifdef __cplusplus
}
#endif

#endif
