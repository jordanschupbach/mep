#ifndef RUST_FORMAT_VISITOR_CORE_H
#define RUST_FORMAT_VISITOR_CORE_H

#include "rust_format_text.h"
#include "rust_format_shape.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t (*RustFormatVisitorAttrEnd)(const void* context, size_t index);
size_t rust_format_visitor_skip_start(StrView source, uint32_t main_start, size_t count,
                                      RustFormatVisitorAttrEnd attr_end, const void* context);
bool rust_format_visitor_macro_needs_semicolon(StrView rewrite);
StrView rust_format_visitor_rewrite_text(StrView rewritten, StrView original);
enum { RUST_VISITOR_EMPTY_DROP, RUST_VISITOR_EMPTY_MISSING, RUST_VISITOR_EMPTY_COMMENT, RUST_VISITOR_EMPTY_SEMI };
uint8_t rust_format_visitor_empty_stmt(StrView gap, bool preserve, StrView* comment, bool* newline);
typedef bool (*RustFormatVisitorNextLine)(const void* context, uint32_t start, uint32_t end, uint32_t* next);
typedef bool (*RustFormatVisitorSnippet)(const void* context, uint32_t start, uint32_t end, StrView* text);
uint32_t rust_format_visitor_skip_empty(uint32_t start, uint32_t end, RustFormatVisitorNextLine next,
                                       RustFormatVisitorSnippet snippet, const void* context);

typedef enum {
    RUST_VISITOR_TAIL_NO_SEMICOLON,
    RUST_VISITOR_TAIL_CONTROL_FLOW,
    RUST_VISITOR_TAIL_EXPRESSION
} RustFormatVisitorTail;
bool rust_format_visitor_tail_semicolon(RustFormatVisitorTail tail, bool macro_definition,
                                       bool trailing_semicolon, bool loop_block,
                                       bool edition_2024, bool style_2027);

typedef enum {
    RUST_VISITOR_STMT_OTHER,
    RUST_VISITOR_STMT_EMPTY,
    RUST_VISITOR_STMT_ITEM,
    RUST_VISITOR_STMT_USE
} RustFormatVisitorStmtKind;
typedef struct {
    RustFormatVisitorStmtKind (*kind)(const void* context, size_t index);
    void (*statement)(void* context, size_t index, bool preserve_empty);
    void (*imports)(void* context, size_t start, size_t end);
} RustFormatVisitorWalkOps;
void rust_format_visitor_walk_stmts(size_t count, const RustFormatVisitorWalkOps* ops, void* context);

typedef struct {
    void (*emit)(void* context, StrView text);
    uint32_t (*opening_end)(const void* context);
    RustFormatVisitorSnippet snippet;
    void (*visit_body)(void* context, uint32_t start, uint32_t end);
} RustFormatVisitorModuleOps;
uint32_t rust_format_visitor_module(StrView visibility, StrView safety, StrView name, bool inline_module,
                                   uint32_t item_end, uint32_t inner_end,
                                   const RustFormatVisitorModuleOps* ops, void* context);

uint8_t rust_format_visitor_open_block(StrView source, size_t* newline);

typedef struct {
    void (*emit)(void* context, StrView text);
    void (*indent)(void* context, RustFormatIndent indent);
    void (*comment)(void* context, StrView text, RustFormatShape shape);
    size_t (*line_width)(const void* context);
} RustFormatCloseBlockOps;
typedef struct {
    size_t tab_spaces, max_width, comment_width;
    bool unindent_comment, modern;
} RustFormatCloseBlock;
uint8_t rust_format_visitor_close_block(StrView source, RustFormatIndent* indent, RustFormatCloseBlock options,
                                        const RustFormatCloseBlockOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
