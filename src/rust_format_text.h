#ifndef RUST_FORMAT_TEXT_H
#define RUST_FORMAT_TEXT_H

#include "base/str.h"
#include "rust_ast_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

bool rust_format_unicode_whitespace(uint32_t c);
StrView rust_format_trim_start(StrView text);
StrView rust_format_trim_end(StrView text);
size_t rust_format_vertical_spacing(StrView output, size_t requested, size_t min_blank, size_t max_blank);

typedef struct {
    size_t line_start;
    size_t trailing_whitespace; /* SIZE_MAX when absent. */
} RustFormatSnippetState;

typedef void (*RustFormatTextSink)(void* context, StrView text);
/* Emits complete lines and returns the trimmed tail. The caller applies its indentation to the tail. */
bool rust_format_missing_code(StrView snippet, StrView code, size_t offset, RustFormatSnippetState* state,
                              RustFormatTextSink emit, void* context, StrView* tail, size_t* invalid_offset);

size_t rust_format_display_width(StrView text);
bool rust_format_next_line(StrView* remaining, StrView* line);
StrView rust_format_first_line(StrView text);
StrView rust_format_last_line(StrView text);
StrView rust_format_last_content_line(StrView text);
size_t rust_format_first_line_width(StrView text);
size_t rust_format_last_line_width(StrView text);
bool rust_format_last_line_extendable(StrView text);
bool rust_format_text_fits(StrView text, size_t first_width, size_t max_width, size_t last_width);
typedef struct {
    StrView text;
    uint32_t codepoint;
    bool in_string;
} RustFormatWhitespaceChar;
typedef RustFormatWhitespaceChar (*RustFormatWhitespaceAt)(const void* context, size_t index);
void rust_format_remove_trailing_space(Str* out, size_t count, RustFormatWhitespaceAt at, const void* context);

typedef struct {
    StrView text;
    bool preserve, string_content;
} RustFormatLayoutLine;
typedef RustFormatLayoutLine (*RustFormatLayoutLineAt)(const void* context, size_t index);
bool rust_format_trim_left_layout(Str* out, size_t count, size_t indent, size_t tab_spaces,
                                  RustFormatLayoutLineAt at, const void* context);
typedef size_t (*RustFormatSpanSearch)(StrView source, StrView needle);
bool rust_format_source_offset(StrView snippet, StrView needle, bool last, bool after,
                               RustFormatSpanSearch search, size_t* offset);
size_t rust_format_extra_offset(StrView text, size_t used_width);
typedef struct {
    const void* lhs;
    const void* rhs;
    const void* closure_body;
    RustAstExprKind kind;
    bool prefix_yield;
} RustFormatExprView;
typedef RustFormatExprView (*RustFormatExprInspect)(const void* expression);
bool rust_format_is_block_expr(const void* expression, StrView text, size_t tab_spaces,
                               RustFormatExprInspect inspect);
const void* rust_format_leftmost_expr(const void* expression, RustFormatExprInspect inspect);
bool rust_format_trailing_semicolon(RustAstExprKind kind, bool macro_definition, bool enabled);

typedef bool (*RustFormatOuterAttr)(const void* attrs, size_t index, uint32_t* lo);
uint32_t rust_format_outer_attr_start(uint32_t fallback, size_t count,
                                     RustFormatOuterAttr outer, const void* attrs);
typedef uint8_t (*RustFormatAttrStyleAt)(void* context, size_t index);
typedef void (*RustFormatAttrKeep)(void* context, size_t index);
void rust_format_filter_attributes(size_t count, uint8_t style, RustFormatAttrStyleAt at,
                                   RustFormatAttrKeep keep, void* context);
typedef struct { uint32_t lo, hi; } RustFormatSourceRange;
RustFormatSourceRange rust_format_generic_param_range(RustFormatSourceRange ident,
                                                      const uint32_t* attribute_lo,
                                                      const uint32_t* const_lo,
                                                      const uint32_t* bound_hi,
                                                      const uint32_t* type_hi);
typedef bool (*RustFormatStmtStart)(const void* statement, uint8_t kind, uint32_t* lo);
RustFormatSourceRange rust_format_stmt_range(RustFormatSourceRange original, uint8_t kind,
                                              RustFormatStmtStart start, const void* statement);
typedef struct { size_t lf, crlf; } RustFormatNewlines;
RustFormatNewlines rust_format_count_lf_crlf(StrView text);

typedef struct { size_t offset; StrView text; bool comment; } RustFormatMissingSlice;
typedef enum { RUST_SNIPPET_PLAIN, RUST_SNIPPET_INDENT, RUST_SNIPPET_NO_INDENT } RustFormatSnippetMode;

typedef struct {
    RustFormatTextSink emit;
    void (*indent)(void* context, bool newline);
    bool (*output_empty)(void* context);
    void (*vertical_spaces)(void* context, size_t count);
    void (*rewrite_comment)(void* context, StrView text, bool block_indent);
    bool (*last_comment_is_block)(void* context, StrView text);
} RustFormatMissingOps;

void rust_format_missing_tail(StrView tail, StrView snippet, RustFormatSnippetMode mode,
                              const RustFormatMissingOps* ops, void* context);
bool rust_format_missing_slices(StrView snippet, StrView prefix, size_t prefix_offset,
                                const RustFormatMissingSlice* slices, size_t count, RustFormatSnippetMode mode,
                                bool modern_style, const RustFormatMissingOps* ops, void* context,
                                size_t* invalid_offset);

#ifdef __cplusplus
}
#endif

#endif
