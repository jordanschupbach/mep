#ifndef RUST_FORMAT_EXPR_CORE_H
#define RUST_FORMAT_EXPR_CORE_H

#include "rust_format_text.h"
#include "rust_format_shape.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    RustAstExprKind kind;
    const void* lhs;
    const void* rhs;
    bool short_path;
    bool has_attributes;
    bool float_ends_in_dot;
} RustFormatExprInfo;
typedef RustFormatExprInfo (*RustFormatExprInfoAt)(const void* expression);

bool rust_format_expr_simple(const void* expression, RustFormatExprInfoAt read);
bool rust_format_expr_nested_call(const void* expression, RustFormatExprInfoAt read);
bool rust_format_expr_overflow(const void* expression, RustFormatExprInfoAt read, bool single_block_arg,
                               bool combine_control, bool overflow_delimited);
bool rust_format_expr_keep_string(StrView text, bool modern);
uint8_t rust_format_expr_trailing_comma(StrView text, bool* trailing);

typedef enum {
    RUST_FORMAT_PAREN_BEFORE,
    RUST_FORMAT_PAREN_AFTER,
    RUST_FORMAT_PAREN_EXPRESSION
} RustFormatParenPart;
typedef struct {
    RustFormatSourceRange span;
    const void* nested;
    uint32_t comment_start;
} RustFormatParenExpr;
typedef struct {
    RustFormatParenExpr (*inspect)(const void* expression);
    bool (*rewrite)(void* context, RustFormatParenPart part, const void* expression, RustFormatSourceRange span,
                    RustFormatShape shape, StrView* out);
    void (*emit)(void* context, StrView text);
    void (*indent)(void* context, RustFormatIndent indent);
    void (*exceeds)(void* context, size_t width, RustFormatSourceRange span);
} RustFormatParenOps;
bool rust_format_expr_paren(const void* expression, RustFormatSourceRange span, RustFormatShape shape,
                            size_t max_width, size_t tab_spaces, bool remove_nested,
                            const RustFormatParenOps* ops, void* context);

typedef enum {
    RUST_FORMAT_INDEX_BASE,
    RUST_FORMAT_INDEX_INLINE,
    RUST_FORMAT_INDEX_NEXT_LINE
} RustFormatIndexPart;
typedef struct {
    bool (*rewrite)(void* context, RustFormatIndexPart part, RustFormatShape shape, StrView* out);
    void (*emit)(void* context, StrView text);
    void (*indent)(void* context, RustFormatIndent indent);
    void (*exceeds)(void* context, size_t width);
} RustFormatIndexOps;
bool rust_format_expr_index(RustFormatShape shape, size_t max_width, size_t tab_spaces,
                            const RustFormatIndexOps* ops, void* context);

typedef enum {
    RUST_FORMAT_RHS_DEFAULT,
    RUST_FORMAT_RHS_FORCE_NEXT,
    RUST_FORMAT_RHS_ALLOW_OVERFLOW
} RustFormatRhsTactic;
typedef struct {
    bool (*rewrite)(void* context, RustFormatShape shape, bool first, StrView* out);
    bool (*fits)(void* context, StrView text, RustFormatShape shape);
    void (*emit)(void* context, StrView text);
    void (*indent)(void* context, RustFormatIndent indent);
    void (*unknown)(void* context);
} RustFormatRhsOps;
bool rust_format_prefer_next_rhs(StrView original, StrView next, RustFormatRhsTactic tactic);
bool rust_format_expr_rhs(StrView lhs, RustFormatShape shape, size_t max_width, size_t tab_spaces,
                          size_t infinite_width, RustFormatRhsTactic tactic, bool has_comment,
                          const RustFormatRhsOps* ops, void* context);

const char* rust_format_unary_operator(RustAstUnOp op);
typedef enum { RUST_FORMAT_BORROW_REF, RUST_FORMAT_BORROW_RAW, RUST_FORMAT_BORROW_PIN } RustFormatBorrowKind;
const char* rust_format_borrow_operator(RustFormatBorrowKind kind, bool mutable_borrow);
typedef enum { RUST_FORMAT_GEN_ASYNC, RUST_FORMAT_GEN_GEN, RUST_FORMAT_GEN_ASYNC_GEN } RustFormatGenKind;
const char* rust_format_gen_keyword(RustFormatGenKind kind);

typedef bool (*RustFormatRewriteUnary)(void* context, RustFormatShape shape, StrView* out);
bool rust_format_expr_unary(StrView operator_text, bool prefix, RustFormatShape shape,
                            RustFormatRewriteUnary rewrite, RustFormatTextSink emit, void* context);

typedef enum {
    RUST_FORMAT_BLOCK_MULTILINE,
    RUST_FORMAT_BLOCK_EMPTY,
    RUST_FORMAT_BLOCK_COMMENT
} RustFormatEmptyBlock;
RustFormatEmptyBlock rust_format_expr_empty_block(StrView source, size_t width, bool has_comment,
                                                  bool has_statements, StrView* comment);
bool rust_format_expr_single_block_shape(StrView prefix, RustFormatShape* shape);
bool rust_format_expr_single_block_fits(StrView prefix, StrView label, StrView body, size_t width);
bool rust_format_expr_try_single_block(StrView multiline, bool allowed);
void rust_format_expr_emit_block(StrView prefix, StrView label, StrView body, bool spaced,
                                 RustFormatTextSink emit, void* context);

typedef enum {
    RUST_FORMAT_UNSAFE_PLAIN,
    RUST_FORMAT_UNSAFE_COMMENT,
    RUST_FORMAT_UNSAFE_EXCEEDS,
    RUST_FORMAT_UNSAFE_BAD_OFFSET
} RustFormatUnsafePrefix;
RustFormatUnsafePrefix rust_format_expr_unsafe_prefix(StrView source, size_t brace, RustFormatShape* shape,
                                                       StrView* comment);
void rust_format_expr_emit_unsafe_prefix(StrView comment, bool has_comment, RustFormatTextSink emit, void* context);

const char* rust_format_struct_empty_suffix(size_t field_count, bool base, bool rest);
bool rust_format_struct_trailing_comma(bool inside_macro, bool original_comma, bool update, bool block_indent);
bool rust_format_struct_field_shape(RustFormatShape* shape, bool update);
void rust_format_struct_wrap(StrView fields, StrView attrs, bool has_attrs, bool single_line,
                             size_t one_line_width, RustFormatIndent outer, RustFormatIndent inner,
                             RustFormatTextSink emit, void (*indent)(void*, RustFormatIndent), void* context);

typedef struct {
    RustFormatRewriteUnary rewrite;
    RustFormatTextSink emit;
    void (*indent)(void* context, RustFormatIndent indent);
} RustFormatFieldOps;
bool rust_format_struct_field(StrView name, StrView attrs, StrView separator, bool shorthand,
                              size_t prefix_width, RustFormatShape shape, size_t max_width, size_t tab_spaces,
                              const RustFormatFieldOps* ops, void* context);

typedef bool (*RustFormatRewriteBranch)(void* context, bool else_branch, size_t width, StrView* out);
bool rust_format_expr_compact_if(StrView keyword, StrView condition, size_t width,
                                 RustFormatRewriteBranch rewrite, RustFormatTextSink emit, void* context);
void rust_format_expr_emit_else(StrView before, StrView after, StrView newline, bool force_newline,
                                RustFormatTextSink emit, void* context);

bool rust_format_expr_break_before_brace(StrView condition, size_t max_width, size_t start_column,
                                         size_t constrained_column, size_t prefix_width);
size_t rust_format_expr_emit_condition(StrView label, StrView keyword, StrView condition,
                                       StrView before, StrView after, StrView alternate_separator,
                                       bool has_condition, bool break_before_brace,
                                       RustFormatTextSink emit, void* context);

typedef struct {
    bool (*body)(void* context, RustFormatShape shape, StrView* out);
    bool (*alternative)(void* context, RustFormatShape shape, StrView* out);
    StrView (*else_keyword)(void* context, RustFormatShape shape);
    RustFormatTextSink emit;
} RustFormatControlBodyOps;
bool rust_format_expr_control_body(StrView condition, size_t used_width, RustFormatShape shape, size_t max_width,
                                   bool nested_if, bool has_else, bool else_if,
                                   const RustFormatControlBodyOps* ops, void* context);

bool rust_format_expr_control_header(RustFormatShape* shape, size_t max_width, bool nested_if);
bool rust_format_expr_condition_shape(RustFormatShape* shape, size_t prefix, size_t connector);
RustFormatShape rust_format_expr_condition_retry(RustFormatShape shape, size_t max_width, size_t tab_spaces);

typedef enum {
    RUST_FORMAT_COMMA_DEFAULT,
    RUST_FORMAT_COMMA_ALWAYS,
    RUST_FORMAT_COMMA_NEVER
} RustFormatCommaPolicy;
RustFormatCommaPolicy rust_format_expr_comma(bool in_macro, bool original_comma, bool singleton);
StrView rust_format_expr_raw_literal(StrView source);

bool rust_format_float_ends_in_dot(StrView symbol, StrView suffix);
const char* rust_format_expr_range_separator(const void* lhs, const void* rhs, bool inclusive,
                                             RustFormatExprInfoAt read);

typedef enum {
    RUST_FORMAT_PREFIX_TRY,
    RUST_FORMAT_PREFIX_TYPED_TRY,
    RUST_FORMAT_PREFIX_GENERATOR
} RustFormatBlockPrefix;
typedef bool (*RustFormatRewritePrefixedBlock)(void* context, StrView prefix, RustFormatShape shape,
                                               bool compact, StrView* out);
bool rust_format_expr_prefixed_block(StrView prefix, RustFormatBlockPrefix kind, RustFormatShape shape,
                                      RustFormatRewritePrefixedBlock rewrite, RustFormatTextSink emit,
                                      void* context);
bool rust_format_expr_typed_try_shape(RustFormatShape* shape);
StrView rust_format_expr_typed_try_keyword(void);

typedef struct {
    bool (*skip)(void* context);
    bool (*semicolon)(void* context);
    void (*original)(void* context);
    bool (*rewrite)(void* context, RustFormatShape shape);
    void (*recover_comments)(void* context);
    bool (*attributes)(void* context, RustFormatShape shape);
    bool (*join)(void* context, RustFormatShape shape);
    void (*exceeds)(void* context, size_t width);
} RustFormatExpressionOps;
bool rust_format_expr_run(RustFormatShape shape, bool statement, const RustFormatExpressionOps* ops, void* context);

typedef enum {
    RUST_FORMAT_ROUTE_Array,
    RUST_FORMAT_ROUTE_Lit,
    RUST_FORMAT_ROUTE_Call,
    RUST_FORMAT_ROUTE_Move,
    RUST_FORMAT_ROUTE_Paren,
    RUST_FORMAT_ROUTE_Binary,
    RUST_FORMAT_ROUTE_Unary,
    RUST_FORMAT_ROUTE_Struct,
    RUST_FORMAT_ROUTE_Tup,
    RUST_FORMAT_ROUTE_Let,
    RUST_FORMAT_ROUTE_ControlFlow,
    RUST_FORMAT_ROUTE_ConstBlock,
    RUST_FORMAT_ROUTE_Block,
    RUST_FORMAT_ROUTE_Match,
    RUST_FORMAT_ROUTE_Path,
    RUST_FORMAT_ROUTE_Assign,
    RUST_FORMAT_ROUTE_AssignOp,
    RUST_FORMAT_ROUTE_Continue,
    RUST_FORMAT_ROUTE_Break,
    RUST_FORMAT_ROUTE_Yield,
    RUST_FORMAT_ROUTE_Closure,
    RUST_FORMAT_ROUTE_Chain,
    RUST_FORMAT_ROUTE_MacCall,
    RUST_FORMAT_ROUTE_Ret,
    RUST_FORMAT_ROUTE_Become,
    RUST_FORMAT_ROUTE_Yeet,
    RUST_FORMAT_ROUTE_AddrOf,
    RUST_FORMAT_ROUTE_Cast,
    RUST_FORMAT_ROUTE_Index,
    RUST_FORMAT_ROUTE_Repeat,
    RUST_FORMAT_ROUTE_Range,
    RUST_FORMAT_ROUTE_InlineAsm,
    RUST_FORMAT_ROUTE_TryBlock,
    RUST_FORMAT_ROUTE_Gen,
    RUST_FORMAT_ROUTE_Underscore,
    RUST_FORMAT_ROUTE_Unsupported,
    RUST_FORMAT_ROUTE_Err,
    RUST_FORMAT_ROUTE_COUNT
} RustFormatExprRoute;
RustFormatExprRoute rust_format_expr_route(RustAstExprKind kind);

typedef struct {
    bool (*rewrite)(void* context, bool preserve_inner_attrs, StrView* out);
    RustFormatTextSink emit;
} RustFormatConstBlockOps;
bool rust_format_expr_const_block(bool block_operand, const RustFormatConstBlockOps* ops, void* context);

typedef struct {
    bool (*general)(void* context);
    bool (*empty)(void* context);
    bool (*multiline)(void* context);
} RustFormatBlockExprOps;
bool rust_format_expr_block(bool statement, bool unsafe_block, const RustFormatBlockExprOps* ops, void* context);

void rust_format_expr_jump_prefix(RustAstExprKind kind, StrView label, bool has_operand,
                                  RustFormatTextSink emit, void* context);

#ifdef __cplusplus
}
#endif

#endif
