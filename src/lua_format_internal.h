#ifndef MEP_LUA_FORMAT_INTERNAL_H
#define MEP_LUA_FORMAT_INTERNAL_H

// Internals shared by the Lua formatter's translation units
// (lua_format.c: statements, blocks, assignments, trivia; lua_format_expr.c:
// expressions, calls, functions, tables). The layout rules follow StyLua
// 2.3.1's formatters module; names mirror its functions so the two can be
// read side by side.
//
// Nodes are immutable and shared (lua_format_cst.h); every formatter
// returns a new node built in the format call's arena. The C++ original's
// templates over node types are functions taking an LfNodeKind.

#include <stdbool.h>
#include <stddef.h>

#include "lua_format_cst.h"
#include "lua_format_walk.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LfConfig {
    size_t column_width;
    size_t indent_width;
    bool tabs;
} LfConfig;

/** @brief One format call's arena, work budget and scratch buffer (lua_format.c). */
typedef struct LfState LfState;

typedef struct LfCtx {
    LfConfig cfg;
    bool formatting_disabled;
    LfState *st;
} LfCtx;

Arena *lf_arena(const LfCtx *ctx);

// StyLua's tactics re-format sub-expressions to compare layouts, which goes
// exponential on pathological nesting (f(f(f(...))) hundreds deep). Every
// formatting step spends from a budget proportional to the input's size; an
// exhausted budget abandons the format (the input comes back unchanged):
// lf_spend_work longjmps out of the whole format.
void lf_spend_work(const LfCtx *ctx);

typedef struct LfIndent {
    size_t width;
    size_t block;
    size_t additional;
} LfIndent;

typedef struct LfShape {
    LfIndent indent;
    size_t offset;
    size_t column_width;
    bool simple_heuristics;
} LfShape;

/** @brief Lines(s): the count and the first / last line lengths (a line's `\r` before `\n` dropped). */
typedef struct LfLines {
    size_t count;
    size_t first_len;
    size_t last_len;
} LfLines;
LfLines lf_lines(StrView s);

LfShape shape_new(const LfCtx *ctx);
LfShape shape_infinite(LfShape s);
LfShape shape_with_indent(LfShape s, LfIndent i);
LfShape shape_inc_block(LfShape s);
LfShape shape_inc_additional(LfShape s);
LfShape shape_add_indent_level(LfShape s, size_t n);
LfShape shape_with_additional(LfShape s, size_t n);
size_t shape_used(LfShape s);
bool shape_over(LfShape s);
LfShape shape_add(LfShape s, size_t w);
LfShape shape_simple(LfShape s);
LfShape shape_reset(LfShape s);
LfShape shape_take_first(LfShape s, LfLines l);
LfShape shape_take_last(LfShape s, LfLines l);

// ---- printing (into the format call's scratch buffer) -----------------------

/** @brief Print(node) with the first token's leading / last token's trailing trivia left out when asked. */
size_t lf_len(LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail);
/** @brief Lines(Print(...)) of the same. */
LfLines lf_node_lines(const LfCtx *ctx, LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail);
/** @brief The printed text in the scratch buffer: valid until the next print. */
StrView lf_scratch_print(const LfCtx *ctx, LfNodeKind kind, const void *node, bool strip_lead, bool strip_trail);

// ---- token arrays -----------------------------------------------------------------

typedef struct LfTokBuf {
    LfToken *items;
    size_t len;
    size_t cap;
} LfTokBuf;

void tb_push(const LfCtx *ctx, LfTokBuf *b, LfToken t);
void tb_append(const LfCtx *ctx, LfTokBuf *b, LfTokens v);
LfTokens tb_done(LfTokBuf *b);
/** @brief A fresh copy of `v` with `t` appended (the array is never written in place). */
void toks_push(const LfCtx *ctx, LfTokens *v, LfToken t);
void toks_append(const LfCtx *ctx, LfTokens *v, LfTokens more);
LfTokens toks1(const LfCtx *ctx, LfToken t);
LfTokens toks2(const LfCtx *ctx, LfToken a, LfToken b);
extern const LfTokens kNoToks;

/** @brief A shallow arena copy of a node. */
void *lf_clone(const LfCtx *ctx, LfNodeKind kind, const void *node);
void *lf_new(const LfCtx *ctx, size_t size);
void list_push(const LfCtx *ctx, LfList *l, const void *v, const LfTokenRef *punct);

// ---- trivia updates -----------------------------------------------------------

typedef enum LfFTMode { LF_FT_APPEND, LF_FT_REPLACE, LF_FT_NO_CHANGE } LfFTMode;
typedef struct LfFT {
    LfFTMode mode;
    LfTokens v;
} LfFT;
LfFT ft_append(LfTokens t);
LfFT ft_replace(LfTokens t);
LfFT ft_no_change(void);
void apply_ft(const LfCtx *ctx, LfTokens *dst, LfFT ft);

const void *upd_lead(const LfCtx *ctx, LfNodeKind kind, const void *n, LfFT ft);
const void *upd_trail(const LfCtx *ctx, LfNodeKind kind, const void *n, LfFT ft);
const void *upd_trivia(const LfCtx *ctx, LfNodeKind kind, const void *n, LfFT lead, LfFT trail);
LfTokens lead_trivia(LfNodeKind kind, const void *n);
LfTokens trail_trivia(LfNodeKind kind, const void *n);

typedef enum LfCS { LF_CS_SINGLE, LF_CS_MULTILINE, LF_CS_ALL } LfCS;

bool is_comment_search(const LfToken *t, LfCS s);
bool any_comment(LfTokens v, LfCS s);
bool trivia_is_newline(const LfToken *t);
bool trivia_is_whitespace(const LfToken *t);
bool has_leading_comments(LfNodeKind kind, const void *n, LfCS s);
bool has_trailing_comments(LfNodeKind kind, const void *n, LfCS s);
LfTokens leading_comments(const LfCtx *ctx, LfNodeKind kind, const void *n);
LfToken lf_spaces(const LfCtx *ctx, size_t n);
LfTokens trailing_comments_search(const LfCtx *ctx, LfNodeKind kind, const void *n, LfCS s);
LfTokens trailing_comments(const LfCtx *ctx, LfNodeKind kind, const void *n);
/** @brief TakeLeadingComments: the node without leading trivia; its comments in *comments. */
const void *take_leading_comments(const LfCtx *ctx, LfNodeKind kind, const void *n, LfTokens *comments);
const void *take_trailing_comments(const LfCtx *ctx, LfNodeKind kind, const void *n, LfTokens *comments);
const void *take_trailing_trivia(const LfCtx *ctx, LfNodeKind kind, const void *n, LfTokens *trivia);

bool token_contains_comments(const LfTokenRef *t);
bool contains_comments(LfNodeKind kind, const void *n);
/** @brief HasInlineComments: false for a token or Var, the expression rule otherwise. */
bool has_inline_comments(LfNodeKind kind, const void *n);
bool expr_has_inline_comments(const LfExpr *e);
bool punctuated_inline_comments(const LfCtx *ctx, const LfList *p, LfNodeKind elem, bool include_leading);
bool spans_multiple_lines(const LfCtx *ctx, LfNodeKind kind, const void *n);

typedef struct LfRange {
    size_t first;
    size_t second;
} LfRange;
LfRange lf_range(LfNodeKind kind, const void *n);

/** @brief test_over_budget: the node's tokens in node order with comments dropped. */
bool test_over_budget(const LfCtx *ctx, LfShape shape, LfNodeKind kind, const void *n);

// ---- tokens the formatter makes ----------------------------------------------------

LfToken lf_tabs(const LfCtx *ctx, size_t n);
LfToken newline_tok(void);
LfToken indent_trivia(const LfCtx *ctx, LfShape shape);
/** @brief TokenReference::symbol: "  x " with the spaces kept as trivia. */
LfTokenRef lf_sym(const LfCtx *ctx, const char *text);

// ---- general.rs ---------------------------------------------------------------------

typedef enum LfFTT { LF_FTT_TOKEN, LF_FTT_LEADING, LF_FTT_TRAILING } LfFTT;
typedef enum LfEndTokenType { LF_END_INDENT_COMMENTS, LF_END_INLINE_COMMENTS } LfEndTokenType;

typedef struct LfFormattedToken {
    LfToken tok;
    LfTokens leading, trailing;
    bool has_leading, has_trailing;
} LfFormattedToken;
LfFormattedToken format_token(const LfCtx *ctx, const LfToken *t, LfFTT type, LfShape shape);
LfTokens trivia_to_vec(const LfCtx *ctx, const LfFormattedToken *ft);
LfTokens load_token_trivia(const LfCtx *ctx, LfTokens trivia, LfFTT type, LfShape shape);
LfTokenRef format_token_ref(const LfCtx *ctx, const LfTokenRef *t, LfShape shape);
LfTokenRef format_symbol(const LfCtx *ctx, const LfTokenRef *cur, const LfTokenRef *wanted, LfShape shape);
LfTokenRef fmt_symbol(const LfCtx *ctx, const LfTokenRef *cur, const char *text, LfShape shape);
LfTokenRef format_end_token(const LfCtx *ctx, const LfTokenRef *t, LfEndTokenType type, LfShape shape);
LfSpan format_contained_span(const LfCtx *ctx, const LfSpan *c, LfShape shape);
LfTokenRef format_eof(const LfCtx *ctx, const LfTokenRef *eof, LfShape shape);
LfTokenRef prepend_newline_indent_tok(const LfCtx *ctx, const LfTokenRef *t, LfShape shape);

LfTokens prepend_newline_indent_trivia(const LfCtx *ctx, LfTokens leading, LfShape shape);
const void *prepend_newline_indent(const LfCtx *ctx, LfNodeKind kind, const void *n, LfShape shape);

/** @brief A formatter for one list element (a node of the list's element kind). */
typedef const void *(*LfFmtFn)(const LfCtx *ctx, const void *value, LfShape shape);

/** @brief hang_level: SIZE_MAX for none. */
#define LF_NO_HANG ((size_t)-1)

LfList format_punctuated(const LfCtx *ctx, const LfList *old, LfNodeKind elem, LfShape shape, LfFmtFn fmt);
LfList format_punctuated_multiline(const LfCtx *ctx, const LfList *old, LfNodeKind elem, LfShape shape, LfFmtFn fmt,
                                   size_t hang_level);
LfList try_format_punctuated(const LfCtx *ctx, const LfList *old, LfNodeKind elem, LfShape shape, LfFmtFn fmt,
                             size_t hang_level);
void format_contained_punctuated_multiline(const LfCtx *ctx, const LfSpan *parens, const LfList *args,
                                           LfNodeKind elem, LfFmtFn fmt, LfShape shape, LfSpan *out_parens,
                                           LfList *out_list);

// ---- formatters (lua_format.c) ----------------------------------------------------------

LfBlock format_block(const LfCtx *ctx, const LfBlock *b, LfShape shape);
LfTokenRef hang_equal_token(const LfCtx *ctx, const LfTokenRef *eq, LfShape shape, bool indent_first_item);
void hang_at_equals_due_to_comments(const LfCtx *ctx, const LfTokenRef *eq, const LfExpr *e, LfShape shape,
                                    LfTokenRef *out_eq, const LfExpr **out_e);
LfList hang_punctuated_list(const LfCtx *ctx, const LfList *p, LfShape shape);
size_t calculate_hang_level(const LfExpr *e);
const LfExpr *remove_condition_parentheses(const LfCtx *ctx, const LfExpr *e);

// ---- formatters (lua_format_expr.c) -------------------------------------------------------

const LfExpr *format_expression(const LfCtx *ctx, const LfExpr *e, LfShape shape);
const LfExpr *hang_expression(const LfCtx *ctx, const LfExpr *e, LfShape shape, size_t hang_level);
const LfExpr *hang_expression_trailing_newline(const LfCtx *ctx, const LfExpr *e, LfShape shape, size_t hang_level);
const LfVar *format_var(const LfCtx *ctx, const LfVar *v, LfShape shape);
const LfFunctionCall *format_function_call(const LfCtx *ctx, const LfFunctionCall *c, LfShape shape);
const LfTable *format_table_constructor(const LfCtx *ctx, const LfTable *t, LfShape shape);
const LfFunctionBody *format_function_body(const LfCtx *ctx, const LfFunctionBody *b, LfShape shape);
bool can_hang_expression(const LfExpr *e);
bool is_block_empty(const LfBlock *b);
bool should_format_node_skip(const LfCtx *ctx, LfTokens leading);
LfCtx check_toggle_formatting(const LfCtx *ctx, LfTokens leading);
LfTokens indented_comments(const LfCtx *ctx, LfTokens comments, LfShape shape);

#ifdef __cplusplus
}
#endif

#endif  // MEP_LUA_FORMAT_INTERNAL_H
