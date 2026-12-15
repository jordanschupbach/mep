#ifndef RUST_FORMAT_MATCH_CORE_H
#define RUST_FORMAT_MATCH_CORE_H

#include "rust_format_shape.h"
#include "rust_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

const char* rust_format_match_comma(bool trailing_block_comma, bool plain_block);
bool rust_format_match_inline_allowed(StrView pattern, bool guard, bool empty_block, bool attrs);
bool rust_format_match_inline_fits(StrView body, size_t width, bool block);
bool rust_format_match_choose_next(StrView original, bool next_ok, bool prefer_next, bool extend, size_t width);

typedef struct {
    StrView pattern, body, comment, outer_indent, inner_indent, comma;
    bool inline_body, block, wrap, forbid_inline, semicolon, trailing_block_comma;
} RustFormatMatchArm;
void rust_format_spell_match_arm(Str* out, RustFormatMatchArm arm);

typedef bool (*RustFormatGuardRewrite)(void* context, RustFormatShape shape, StrView* out);
enum { RUST_GUARD_INLINE, RUST_GUARD_INDENTED, RUST_GUARD_WIDTH, RUST_GUARD_FAILED };
uint8_t rust_format_rewrite_guard(RustFormatShape shape, size_t pattern_width, bool multiline_pattern,
                                  size_t tab_spaces, size_t max_width, RustFormatGuardRewrite rewrite,
                                  void* context, StrView* out, RustFormatIndent* indent);
enum { RUST_MATCH_BLOCK_KEEP, RUST_MATCH_BLOCK_COLLAPSE, RUST_MATCH_BLOCK_INVALID };
uint8_t rust_format_match_collapse(StrView text, size_t width);
bool rust_format_match_can_flatten(const void* expression, RustFormatExprInspect inspect);

typedef bool (*RustFormatArmRewrite)(void* context, RustFormatShape shape, bool next, StrView* out);
typedef bool (*RustFormatArmPreferNext)(StrView original, StrView next);
enum { RUST_ARM_INLINE, RUST_ARM_NEXT, RUST_ARM_FAILED };
uint8_t rust_format_match_rewrite_body(RustFormatShape shape, RustFormatIndent next_indent, size_t max_width,
                                       StrView pattern, size_t comma_width, bool forbid_inline, bool block,
                                       bool extend, RustFormatArmRewrite rewrite, RustFormatArmPreferNext prefer,
                                       void* context, StrView* out);
size_t rust_format_match_pattern_overhead(bool labeled_block, size_t label_width);

bool rust_format_match_condition_shape(RustFormatShape* shape, size_t max_width);
typedef struct {
    StrView condition, arms, attrs, outer_indent, inner_indent, empty_body, original;
    size_t condition_width;
    bool empty, postfix;
} RustFormatMatch;
void rust_format_spell_match(Str* out, RustFormatMatch match);

typedef size_t (*RustFormatMatchArrowSearch)(StrView snippet);
bool rust_format_match_arrow_comment(StrView snippet, bool legacy, RustFormatMatchArrowSearch search,
                                      StrView* comment);

typedef struct {
    const void* inner;
    bool simple, inner_block, inner_attrs;
} RustFormatMatchBlock;
typedef RustFormatMatchBlock (*RustFormatMatchInspectBlock)(const void* context, const void* body);
typedef bool (*RustFormatMatchMultilineCond)(const void* context, const void* expr);
const void* rust_format_match_flatten(const void* body, bool try_condition, bool force_multiline,
                                     RustFormatMatchInspectBlock block, RustFormatExprInspect inspect,
                                     RustFormatMatchMultilineCond condition, const void* context, bool* extend);
uint32_t rust_format_match_arm_lo(StrView pattern, uint32_t arm_lo, uint32_t pattern_lo);

#ifdef __cplusplus
}
#endif

#endif
