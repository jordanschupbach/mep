#ifndef MEP_RUST_FORMAT_INTERNAL_H
#define MEP_RUST_FORMAT_INTERNAL_H

// rust_format_internal.h -- the shared core of mep's Rust formatter: a
// structure-for-structure port of rustfmt (rust-lang/rust 1.97.1
// src/tools/rustfmt, MIT OR Apache-2.0), in C.
//
// Every rustfmt module is one (or a few) rust_format_<module>.c files; this
// header is the cross-module surface: Config / Indent / Shape / RewriteResult
// / RewriteContext / SnippetProvider (rustfmt's config, shape.rs, rewrite.rs,
// visitor.rs's SnippetProvider), the Spanned trait, and the pub(crate)
// functions and types each module exports, under a heading per module.
//
// ===========================================================================
// CONVENTIONS (C++ port -> C)
//
// Names. Types are Rf<Name> (RfConfig, RfIndent, RfShape, RfCtx =
// RewriteContext, RfVisitor = FmtVisitor, RfListItem, RfStmtW, ...);
// functions are rf_<rustfmt_name>. Methods become rf_<type>_<method>(self,
// ...) with these type prefixes: rf_indent_, rf_shape_, rf_config_, rf_ctx_,
// rf_sp_ (SnippetProvider), rf_visitor_, rf_list_item_, rf_stmtw_,
// rf_skip_ctx_ / rf_skip_names_, rf_use_tree_, rf_use_segment_.  Overloads
// carry the type in the name: rewrite_result(ctx, const rust::Ty*, shape) ->
// rf_rewrite_ty(ctx, ty, shape); spanned(const rust::Expr*) ->
// rf_spanned_expr(e); `rewrite()` (the Option form) is rf_opt(rf_rewrite_x()).
// Enum values are RF_<ENUM>_<VALUE> (see each enum).  C++ `const T&`
// parameters are `const T *`; std::string / string_view parameters are
// StrView; `std::vector<T>` parameters are `const <T>Vec *` (AST vectors:
// AttrVec, ExprPtrVec ... from rust_ast.h; formatter vectors: RfListItemVec,
// RfRwNodeVec, StrViewVec ...), except where C++ took a slice (ptr + len).
//
// Memory. One Arena per top-level rust_format() call, owned by the RfSession
// (rf_arena() returns it). Every string the formatter makes is an immutable
// StrView in that arena (NUL-terminated when made by the rf_ helpers); views
// borrowed from the source (rf_ctx_snippet, rewrite_ident) are fine too.
// Build strings with RfBuf (rf_buf_push...; a view of an RfBuf stays valid
// after later pushes, arena memory never moves), rf_fmt (printf into the
// arena; RF_SV_FMT / RF_SV_ARG print a StrView), rf_concat/rf_concat3/
// rf_keep.  Vectors are ARRAY(T) grown with rf_push(&vec, value) (=
// arena_push into rf_arena()); never array_push / array_free them.  RF_NEW(T)
// is a zeroed arena object (use it for an env that must outlive its frame,
// e.g. an RwNode returned from a function).  Synthetic AST nodes
// (convert_try_mac, parse_meta) go into the ParseResult's arena,
// rf_ctx_arena(ctx) = &ctx->pr->arena, as the C++ did.  A C core that writes
// a heap `Str *out`: copy it with rf_take_str(&out) (frees it) before calling
// anything that can panic (a panic inside a core's callback leaks its Str;
// accepted).  A ParseResult made while formatting whose text may escape is
// handed to rf_session_own_parse() (freed when the session ends).
//
// Option / Result.  Option<String> = RfOpt {has, v}; RewriteResult = RfResult
// {ok, v, err}.  Ok(s) = rf_ok(s); Err(e) = rf_err(e); Err(RewriteError::
// unknown()) = rf_err_unknown(); `.ok()` / `.opt()` = rf_opt(r);
// `.unknown_error()` = rf_unknown_error(opt); max_width_error(opt, w, span) =
// rf_max_width_error(opt, w, span); RewriteError::exceeds(shape.exceeds(span))
// = rf_shape_exceeds(shape, span).  Other optionals are {bool has; T v;}
// (RfOptShape, RfOptSize, RfOptU32, ... or RF_OPT_TYPE(Name, T) locally);
// Expected<T> is {bool ok; T v; RfRewriteError err;} (RF_RESULT_TYPE).
// `?` is written out, or RF_TRY / RF_TRY_OPT (they `return` -- never use them
// between rf_depth_enter and rf_depth_leave).
//
// Panics.  panic!() / unreachable!() / a bad span: rf_panic(msg, pos) or
// rf_panicf(pos, fmt, ...) (noreturn; msg must outlive the call: a literal or
// an arena string).  It longjmps to the innermost RfCatch.  Catch sites (and
// only these): rust_format() and rf_format_snippet() (rust_format.c) and
// rf_rewrite_macro (macros).  Pattern:
//     RfCatch c;                      // nothing else between here and setjmp
//     rf_catch_enter(&c);
//     if (setjmp(c.jb)) { /* c already unlinked; rf_panic_message() */ }
//     else { body(); rf_catch_leave(&c); }
// setjmp rules: a local of the catching function that is assigned after the
// setjmp and read in the handler must be volatile -- simpler: assign
// everything before setjmp, keep mutable state in an RF_NEW object.  The
// handler restores what C++ destructors restored during unwinding: the depth
// (save st->depth before the setjmp, write it back), and for rewrite_macro
// the ctx flags use_block / is_if_else_block / is_loop_block /
// force_one_line_chain (scoped save/restores in C++) and inside_macro.
// Rethrow with rf_repanic().  The work-budget message
// RF_PANIC_WORK_BUDGET ("formatter work budget exceeded") and the depth
// message RF_PANIC_TOO_DEEP ("nesting too deep") are compared with strcmp.
//
// DepthGuard g(*ctx.state) -> rf_depth_enter(ctx->state) ... and
// rf_depth_leave(ctx->state) on EVERY return path.  Preferred shape:
//     RfResult rf_rewrite_ty(const RfCtx *ctx, const Ty *ty, RfShape shape) {
//         rf_depth_enter(ctx->state);
//         RfResult r = rewrite_ty_inner(ctx, ty, shape);
//         rf_depth_leave(ctx->state);
//         return r;
//     }
// InsideMacroGuard -> bool prev = rf_ctx_enter_macro(ctx); ...;
// rf_ctx_restore_macro(ctx, prev) on every return path.
// FmtVisitor destructor -> rf_visitor_drop(&v) when the C++ visitor went out
// of scope (it folds macro_rewrite_failure into the parent context).
//
// Mutability.  Functions take `const RfCtx *ctx` as the C++ took `const
// RewriteContext&`; the C++ `mutable` fields are written through
// rf_ctx_mut(ctx)->field.  shared_ptr cells (inside_macro, skipped_range) are
// pointers to arena cells shared by context copies.  Copying an RfCtx /
// RfSkipContext by value is fine (skip name lists are copy-on-write).
//
// Lambdas / std::function -> a function pointer plus `void *env` (a typed env
// struct at the call site).  usize -> size_t with wrapping arithmetic like
// rustfmt's release build; rf_sat_sub / rf_checked_sub as before.  The config
// is rustfmt's default config (non-default branches dropped), except
// style_edition 2015 vs 2024.  Behaviour is translated exactly; do not fix
// bugs: the output must stay byte-identical to the former C++ formatter's.
//
// Worked examples:
// (1) `?`, .opt(), unknown_error:
//   C++: RewriteResult r = rewrite_result(ctx, e, shape);  if (!r) return r;
//        Opt s = rewrite_result(ctx, t, *shape.sub_width(2)).opt();
//        return unknown_error(s ? std::optional(*s + ";") : std::nullopt);
//   C:   RfResult r = rf_rewrite_expr(ctx, e, shape);  if (!r.ok) return r;
//        RfOptShape sh = rf_shape_sub_width(shape, 2);
//        if (!sh.has) return rf_err(rf_shape_exceeds(shape, span));
//        RfOpt s = rf_opt(rf_rewrite_ty(ctx, t, sh.v));
//        return rf_unknown_error(s.has ? rf_some(rf_concat(s.v, SV_LIT(";"))) : rf_none());
// (2) itemize_list lambdas -> callbacks + env:
//   typedef struct { const RfCtx *ctx; const ParamPtrVec *inputs; RfShape shape; } ParamsEnv;
//   static uint32_t params_lo(void *env, size_t i) {
//       ParamsEnv *e = env; return rf_spanned_param(e->inputs->items[i]).lo; }
//   static uint32_t params_hi(void *env, size_t i) { ... .hi; }
//   static RfResult params_item(void *env, size_t i) {
//       ParamsEnv *e = env; return rf_rewrite_param(e->ctx, e->inputs->items[i], e->shape); }
//   ParamsEnv env = {ctx, &decl->inputs, list_shape};
//   RfListItemVec items = rf_itemize_list(ctx->snippet_provider, decl->inputs.len, SV_LIT(")"),
//       SV_LIT(","), params_lo, params_hi, params_item, &env, list_lo, span.hi, false);
// (3) RwNode::opaque(span, [bounds](ctx, shape) {...}) returned from a function:
//   typedef struct { const GenericBounds *bounds; } ImplBoundsEnv;
//   static RfResult impl_bounds_rw(void *env, const RfCtx *ctx, RfShape shape) { ... }
//   ImplBoundsEnv *env = RF_NEW(ImplBoundsEnv);   // outlives this frame
//   env->bounds = bounds;
//   return rf_rw_opaque((Span){0, 0}, impl_bounds_rw, env);
// (4) strings: `std::string s = prefix + std::string(name) + ": " + ty_str;`
//   StrView s = rf_fmt(RF_SV_FMT RF_SV_FMT ": " RF_SV_FMT, RF_SV_ARG(prefix),
//                      RF_SV_ARG(name), RF_SV_ARG(ty_str));
//   or RfBuf b = RF_BUF_INIT; rf_buf_push(&b, prefix); ...; StrView s = rf_buf_view(&b);
// ===========================================================================

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/arena_array.h"
#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "rust_ast.h"
#include "rust_format.h"
#include "rust_lex.h"
#include "rust_parse.h"

// ===========================================================================
// Session, arena, strings, vectors.

typedef struct RfCatch RfCatch;
struct RfCatch {
    jmp_buf jb;
    RfCatch *prev;
};

typedef ARRAY(ParseResult *) RfParseResultVec;

/// One top-level rust_format() call: the arena every formatter string and
/// vector lives in, and the stack of panic catch frames.
typedef struct RfSession RfSession;
struct RfSession {
    Arena arena;
    RfCatch *catch_top;
    const char *panic_msg;  // the last panic (valid until the session ends)
    uint32_t panic_pos;
    RfParseResultVec owned_parses;
    RfSession *prev;  // the session that was current before rf_session_begin
};

/// Makes `s` the current session (per thread). Pair with rf_session_end.
void rf_session_begin(RfSession *s);
/// Frees the arena and the owned parse results; restores the previous session.
void rf_session_end(RfSession *s);
/// The current session (aborts when there is none).
RfSession *rf_session(void);
/// The current session's arena.
Arena *rf_arena(void);
/// rust_parse_free(pr) when the session ends.
void rf_session_own_parse(ParseResult *pr);

#define RF_NEW(T) ((T *)arena_calloc(rf_arena(), 1, sizeof(T)))
#define rf_push(list, value) arena_push(rf_arena(), (list), (value))

/// printf conversions for a StrView: rf_fmt("x=" RF_SV_FMT, RF_SV_ARG(s)).
#define RF_SV_FMT "%.*s"
#define RF_SV_ARG(s) (int)(s).len, (s).ptr

/// An arena-backed growable string (std::string). Always NUL-terminated once
/// it has a buffer. Views of it stay valid after later pushes (old blocks are
/// never freed or overwritten), until a truncate followed by a push.
typedef struct RfBuf {
    char *ptr;
    size_t len;
    size_t cap;  // bytes usable before the terminator
} RfBuf;
#define RF_BUF_INIT {NULL, 0, 0}
void rf_buf_reserve(RfBuf *b, size_t cap);
void rf_buf_push(RfBuf *b, StrView s);
void rf_buf_push_cstr(RfBuf *b, const char *s);
void rf_buf_push_char(RfBuf *b, char c);
void rf_buf_pushf(RfBuf *b, const char *fmt, ...) MEP_PRINTF(2, 3);
/// Shortens to `len` bytes (no-op when already no longer). std::string::resize down / pop_back.
void rf_buf_truncate(RfBuf *b, size_t len);
static inline StrView rf_buf_view(const RfBuf *b) { return sv_make(b->ptr ? b->ptr : "", b->len); }
/// An RfBuf holding a copy of `s` (to keep appending to an existing string).
RfBuf rf_buf_from(StrView s);

/// NUL-terminated arena copy.
StrView rf_keep(StrView s);
StrView rf_concat(StrView a, StrView b);
StrView rf_concat3(StrView a, StrView b, StrView c);
StrView rf_concat4(StrView a, StrView b, StrView c, StrView d);
/// printf into the arena.
StrView rf_fmt(const char *fmt, ...) MEP_PRINTF(1, 2);
/// Copies a heap Str into the arena and frees it.
StrView rf_take_str(Str *s);
/// A NUL-terminated arena copy of `s` (for printf %s / strcmp).
const char *rf_cstr(StrView s);
static inline StrView rf_sv(const char *s) { return sv_from_cstr(s); }

typedef ARRAY(size_t) RfSizeVec;
typedef struct {
    size_t first;
    size_t second;
} RfRange;  // std::pair<size_t, size_t> (skipped line ranges)
typedef ARRAY(RfRange) RfRangeVec;
typedef ARRAY(const Item *) RfConstItemVec;

// Optionals of plain values.
#define RF_OPT_TYPE(Name, T) \
    typedef struct {         \
        bool has;            \
        T v;                 \
    } Name
RF_OPT_TYPE(RfOptSize, size_t);
RF_OPT_TYPE(RfOptU32, uint32_t);
RF_OPT_TYPE(RfOptSpan, Span);
RF_OPT_TYPE(RfOptBool, bool);

// ===========================================================================
// Panics, depth cap, work budget.

#define RF_PANIC_TOO_DEEP "nesting too deep"
#define RF_PANIC_WORK_BUDGET "formatter work budget exceeded"

/// FormatPanic: longjmps to the innermost RfCatch (pops it first). `pos` is the
/// byte offset it is about, 0 = none. Aborts when no catch frame is active.
_Noreturn void rf_panic(const char *msg, uint32_t pos);
_Noreturn void rf_panicf(uint32_t pos, const char *fmt, ...) MEP_PRINTF(2, 3);
/// Rethrows the panic being handled (same message and position).
_Noreturn void rf_repanic(void);
void rf_catch_enter(RfCatch *c);
/// The protected body finished normally: unlink `c` (must be the innermost).
void rf_catch_leave(RfCatch *c);
const char *rf_panic_message(void);
uint32_t rf_panic_pos(void);

/// Shared, mutable state of one Format() call (rustfmt's ParseSess + report bits).
typedef struct RfFormatState {
    uint64_t work;         // rewrite steps so far
    uint64_t work_budget;  // panic when exceeded (0 = no budget)
    uint32_t depth;        // current rewrite nesting
    uint32_t max_depth;    // 200
    /// FormatReport: something was left unformatted / a line could not be
    /// made to fit. rustfmt reports these as errors but still emits the file.
    bool has_unformatted_code;
    bool has_macro_format_failure;
} RfFormatState;
#define RF_FORMAT_STATE_INIT {0, 0, 0, 200, false, false}

/// DepthGuard's constructor: panics RF_PANIC_TOO_DEEP past max_depth, and counts
/// one unit of work (RF_PANIC_WORK_BUDGET past the budget).
void rf_depth_enter(RfFormatState *st);
/// DepthGuard's destructor.
static inline void rf_depth_leave(RfFormatState *st) { st->depth--; }

// ===========================================================================
// Small numeric helpers (Rust usize semantics).

static inline size_t rf_sat_sub(size_t a, size_t b) { return a > b ? a - b : 0; }
static inline RfOptSize rf_checked_sub(size_t a, size_t b) {
    RfOptSize r = {false, 0};
    if (b > a) return r;
    r.has = true;
    r.v = a - b;
    return r;
}
static inline RfOptSize rf_some_size(size_t v) {
    RfOptSize r = {true, v};
    return r;
}
static inline RfOptSize rf_none_size(void) {
    RfOptSize r = {false, 0};
    return r;
}

// ===========================================================================
// Shared enums (declared early: several sections use them).

/// comment.rs FullCodeCharKind; the values equal RUST_COMMENT_* /
/// RUST_CODE_STRING* of rust_format_comment_scan.h.
typedef enum RfFullCodeCharKind {
    RF_FCCK_NORMAL,
    RF_FCCK_START_COMMENT,
    RF_FCCK_IN_COMMENT,
    RF_FCCK_END_COMMENT,
    RF_FCCK_START_STRING_COMMENTED,
    RF_FCCK_END_STRING_COMMENTED,
    RF_FCCK_IN_STRING_COMMENTED,
    RF_FCCK_IN_STRING,
    RF_FCCK_START_STRING,
    RF_FCCK_END_STRING,
} RfFullCodeCharKind;

// ===========================================================================
// config (rustfmt's Config with its defaults; the width heuristics follow
// `use_small_heuristics = "Default"`, scaled by max_width as rustfmt does).

typedef enum RfStyleEdition {
    RF_STYLE_2015,
    RF_STYLE_2018,
    RF_STYLE_2021,
    RF_STYLE_2024,
    RF_STYLE_2027,
} RfStyleEdition;
typedef enum RfIndentStyle { RF_INDENT_STYLE_VISUAL, RF_INDENT_STYLE_BLOCK } RfIndentStyle;

typedef struct RfConfig {
    size_t max_width_;   // 100
    size_t tab_spaces_;  // 4
    Edition edition_;    // RUST_EDITION_E2015
    RfStyleEdition style_edition_;
    /// true only while formatting a macro_rules! body as a snippet (lib.rs format_snippet).
    bool error_on_unformatted_;
} RfConfig;
#define RF_CONFIG_INIT {100, 4, RUST_EDITION_E2015, RF_STYLE_2015, false}

/// WidthHeuristics::scaled: unchanged up to max_width 100; above, times the
/// ratio rounded to 0.1 (f32 arithmetic, as rustfmt).
size_t rf_config_scaled(const RfConfig *c, size_t v);

static inline size_t rf_config_max_width(const RfConfig *c) { return c->max_width_; }
static inline size_t rf_config_tab_spaces(const RfConfig *c) { return c->tab_spaces_; }
static inline bool rf_config_hard_tabs(const RfConfig *c) { (void)c; return false; }
static inline Edition rf_config_edition(const RfConfig *c) { return c->edition_; }
static inline RfStyleEdition rf_config_style_edition(const RfConfig *c) { return c->style_edition_; }
static inline RfIndentStyle rf_config_indent_style(const RfConfig *c) { (void)c; return RF_INDENT_STYLE_BLOCK; }
static inline size_t rf_config_fn_call_width(const RfConfig *c) { return rf_config_scaled(c, 60); }
static inline size_t rf_config_attr_fn_like_width(const RfConfig *c) { return rf_config_scaled(c, 70); }
static inline size_t rf_config_struct_lit_width(const RfConfig *c) { return rf_config_scaled(c, 18); }
static inline size_t rf_config_struct_variant_width(const RfConfig *c) { return rf_config_scaled(c, 35); }
static inline size_t rf_config_array_width(const RfConfig *c) { return rf_config_scaled(c, 60); }
static inline size_t rf_config_chain_width(const RfConfig *c) { return rf_config_scaled(c, 60); }
static inline size_t rf_config_single_line_if_else_max_width(const RfConfig *c) { return rf_config_scaled(c, 50); }
static inline size_t rf_config_single_line_let_else_max_width(const RfConfig *c) { return rf_config_scaled(c, 50); }
static inline size_t rf_config_short_array_element_width_threshold(const RfConfig *c) { (void)c; return 10; }
static inline size_t rf_config_comment_width(const RfConfig *c) { (void)c; return 80; }
static inline size_t rf_config_doc_comment_code_block_width(const RfConfig *c) { (void)c; return 100; }
static inline size_t rf_config_blank_lines_upper_bound(const RfConfig *c) { (void)c; return 1; }
static inline size_t rf_config_blank_lines_lower_bound(const RfConfig *c) { (void)c; return 0; }
// Boolean options at their defaults (functions so ported code reads like rustfmt).
static inline bool rf_config_wrap_comments(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_format_code_in_doc_comments(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_normalize_comments(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_normalize_doc_attributes(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_format_strings(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_format_macro_matchers(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_format_macro_bodies(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_empty_item_single_line(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_struct_lit_single_line(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_fn_single_line(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_where_single_line(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_reorder_imports(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_reorder_modules(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_reorder_impl_items(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_space_before_colon(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_space_after_colon(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_spaces_around_ranges(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_remove_nested_parens(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_combine_control_expr(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_overflow_delimited_expr(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_match_arm_blocks(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_match_arm_indent(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_force_multiline_blocks(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_trailing_semicolon(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_match_block_trailing_comma(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_merge_derives(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_use_try_shorthand(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_use_field_init_shorthand(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_force_explicit_abi(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_condense_wildcard_suffixes(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_format_generated_files(const RfConfig *c) { (void)c; return true; }
static inline bool rf_config_error_on_line_overflow(const RfConfig *c) { (void)c; return false; }
static inline bool rf_config_error_on_unformatted(const RfConfig *c) { return c->error_on_unformatted_; }
static inline size_t rf_config_struct_field_align_threshold(const RfConfig *c) { (void)c; return 0; }
static inline size_t rf_config_enum_discrim_align_threshold(const RfConfig *c) { (void)c; return 0; }
static inline size_t rf_config_inline_attribute_width(const RfConfig *c) { (void)c; return 0; }
// binop_separator = Front, imports_indent = Block, imports_layout = Mixed,
// imports_granularity = Preserve, group_imports = Preserve,
// type_punctuation_density = Wide, fn_params_layout = Tall,
// brace_style = SameLineWhere, control_brace_style = AlwaysSameLine,
// trailing_comma = Vertical, match_arm_leading_pipes = Never,
// newline_style = Auto, hex_literal_case = Preserve,
// float_literal_trailing_zero = Preserve: all fixed.

// ===========================================================================
// shape.rs

typedef struct RfIndent {
    size_t block_indent;
    size_t alignment;
} RfIndent;

static inline RfIndent rf_indent_new(size_t block_indent, size_t alignment) {
    RfIndent i = {block_indent, alignment};
    return i;
}
RfIndent rf_indent_from_width(const RfConfig *config, size_t width);
static inline RfIndent rf_indent_empty(void) { return rf_indent_new(0, 0); }
static inline RfIndent rf_indent_block_only(RfIndent i) { return rf_indent_new(i.block_indent, 0); }
/// rustfmt's Indent::block_indent(config) (the C++ block_indent_).
RfIndent rf_indent_block_indent(RfIndent i, const RfConfig *config);
RfIndent rf_indent_block_unindent(RfIndent i, const RfConfig *config);
static inline size_t rf_indent_width(RfIndent i) { return i.block_indent + i.alignment; }
StrView rf_indent_to_string(RfIndent i, const RfConfig *config);               // spaces only
StrView rf_indent_to_string_with_newline(RfIndent i, const RfConfig *config);  // "\n" + spaces
StrView rf_indent_to_string_inner(RfIndent i, const RfConfig *config, size_t offset);
/// Indent + Indent, Indent - Indent, Indent + usize, Indent - usize (wrapping).
static inline RfIndent rf_indent_add(RfIndent a, RfIndent b) {
    return rf_indent_new(a.block_indent + b.block_indent, a.alignment + b.alignment);
}
static inline RfIndent rf_indent_sub(RfIndent a, RfIndent b) {
    return rf_indent_new(a.block_indent - b.block_indent, a.alignment - b.alignment);
}
static inline RfIndent rf_indent_add_usize(RfIndent a, size_t n) { return rf_indent_new(a.block_indent, a.alignment + n); }
static inline RfIndent rf_indent_sub_usize(RfIndent a, size_t n) { return rf_indent_new(a.block_indent, a.alignment - n); }

#define RF_INFINITE_SHAPE_WIDTH ((size_t)8096)

typedef struct RfShape {
    size_t width;
    RfIndent indent;
    size_t offset;
} RfShape;
RF_OPT_TYPE(RfOptShape, RfShape);

static inline RfOptShape rf_some_shape(RfShape s) {
    RfOptShape r = {true, s};
    return r;
}
static inline RfOptShape rf_none_shape(void) {
    RfOptShape r;
    r.has = false;
    r.v.width = 0;
    r.v.indent = rf_indent_empty();
    r.v.offset = 0;
    return r;
}
static inline RfShape rf_shape_legacy(size_t width, RfIndent indent) {
    RfShape s = {width, indent, indent.alignment};
    return s;
}
static inline RfShape rf_shape_indented(RfIndent indent, const RfConfig *config) {
    RfShape s = {rf_sat_sub(rf_config_max_width(config), rf_indent_width(indent)), indent, indent.alignment};
    return s;
}
static inline RfShape rf_shape_with_max_width(RfShape s, const RfConfig *config) {
    s.width = rf_sat_sub(rf_config_max_width(config), rf_indent_width(s.indent));
    return s;
}
RfShape rf_shape_visual_indent(RfShape s, size_t delta);
RfShape rf_shape_block_indent(RfShape s, size_t delta);
static inline RfShape rf_shape_add_offset(RfShape s, size_t delta) {
    s.offset += delta;
    return s;
}
static inline RfShape rf_shape_block(RfShape s) {
    s.indent = rf_indent_block_only(s.indent);
    return s;
}
static inline RfShape rf_shape_saturating_sub_width(RfShape s, size_t delta) {
    s.width = rf_sat_sub(s.width, delta);
    return s;
}
/// sub_width / shrink_left / offset_left (the C++ _opt and non-_opt forms are
/// the same function; a caller that needs the error uses rf_shape_exceeds).
RfOptShape rf_shape_sub_width(RfShape s, size_t delta);
RfOptShape rf_shape_shrink_left(RfShape s, size_t delta);
static inline RfOptShape rf_shape_offset_left(RfShape s, size_t delta) {
    return rf_shape_sub_width(rf_shape_add_offset(s, delta), delta);
}
static inline RfOptShape rf_shape_block_left(RfShape s, size_t delta) {
    return rf_shape_sub_width(rf_shape_block_indent(s, delta), delta);
}
static inline size_t rf_shape_used_width(RfShape s) { return s.indent.block_indent + s.offset; }
static inline size_t rf_shape_rhs_overhead(RfShape s, const RfConfig *config) {
    return rf_sat_sub(rf_config_max_width(config), rf_shape_used_width(s) + s.width);
}
RfShape rf_shape_comment(RfShape s, const RfConfig *config);
StrView rf_shape_to_string_with_newline(RfShape s, const RfConfig *config);
static inline RfShape rf_shape_infinite_width(RfShape s) {
    s.width = RF_INFINITE_SHAPE_WIDTH;
    return s;
}

// ===========================================================================
// rewrite.rs

typedef enum RfMacroErrorKind {
    RF_MACRO_ERR_PARSE_FAILURE,
    RF_MACRO_ERR_REPLACE_MACRO_VARIABLE,
    RF_MACRO_ERR_UNKNOWN,
} RfMacroErrorKind;

typedef enum RfRewriteErrorKind {
    RF_ERR_NOT_IMPLEMENTED_MACRO,
    RF_ERR_MACRO_FAILURE,
    RF_ERR_EXCEEDS_MAX_WIDTH,
    RF_ERR_SKIP_FORMATTING,
    RF_ERR_UNKNOWN,
} RfRewriteErrorKind;

typedef struct RfRewriteError {
    RfRewriteErrorKind kind;
    RfMacroErrorKind macro_kind;
    size_t configured_width;
    Span span;
} RfRewriteError;

static inline RfRewriteError rf_error_make(RfRewriteErrorKind kind, RfMacroErrorKind macro_kind, size_t width,
                                           Span span) {
    RfRewriteError e;
    e.kind = kind;
    e.macro_kind = macro_kind;
    e.configured_width = width;
    e.span = span;
    return e;
}
/// RewriteError::Unknown (default-constructed: Unknown, Span 0..0).
static inline RfRewriteError rf_error_unknown(void) {
    Span sp = {0, 0};
    return rf_error_make(RF_ERR_UNKNOWN, RF_MACRO_ERR_UNKNOWN, 0, sp);
}
static inline RfRewriteError rf_error_skip(void) {
    Span sp = {0, 0};
    return rf_error_make(RF_ERR_SKIP_FORMATTING, RF_MACRO_ERR_UNKNOWN, 0, sp);
}
static inline RfRewriteError rf_error_exceeds(size_t width, Span span) {
    return rf_error_make(RF_ERR_EXCEEDS_MAX_WIDTH, RF_MACRO_ERR_UNKNOWN, width, span);
}
static inline RfRewriteError rf_error_macro_failure(RfMacroErrorKind k, Span span) {
    return rf_error_make(RF_ERR_MACRO_FAILURE, k, 0, span);
}
/// RewriteError::exceeds(shape.exceeds(span)).
static inline RfRewriteError rf_shape_exceeds(RfShape s, Span span) { return rf_error_exceeds(s.width, span); }

/// Option<String> (also used for Option<&str>).
typedef struct RfOpt {
    bool has;
    StrView v;
} RfOpt;

/// RewriteResult = Result<String, RewriteError>.
typedef struct RfResult {
    bool ok;
    StrView v;
    RfRewriteError err;
} RfResult;

/// Expected<T> for other T: typedef struct {bool ok; T v; RfRewriteError err;} Name.
#define RF_RESULT_TYPE(Name, T) \
    typedef struct {            \
        bool ok;                \
        T v;                    \
        RfRewriteError err;     \
    } Name
RF_RESULT_TYPE(RfShapeResult, RfShape);

static inline RfOpt rf_some(StrView s) {
    RfOpt o = {true, s};
    return o;
}
static inline RfOpt rf_none(void) {
    RfOpt o = {false, {"", 0}};
    return o;
}
static inline RfResult rf_ok(StrView s) {
    RfResult r;
    r.ok = true;
    r.v = s;
    r.err = rf_error_unknown();
    return r;
}
static inline RfResult rf_err(RfRewriteError e) {
    RfResult r;
    r.ok = false;
    r.v = sv_make("", 0);
    r.err = e;
    return r;
}
static inline RfResult rf_err_unknown(void) { return rf_err(rf_error_unknown()); }
static inline RfOpt rf_opt(RfResult r) { return r.ok ? rf_some(r.v) : rf_none(); }
static inline RfResult rf_unknown_error(RfOpt o) { return o.has ? rf_ok(o.v) : rf_err_unknown(); }
static inline RfResult rf_max_width_error(RfOpt o, size_t width, Span span) {
    return o.has ? rf_ok(o.v) : rf_err(rf_error_exceeds(width, span));
}
static inline RfShapeResult rf_shape_ok(RfShape s) {
    RfShapeResult r;
    r.ok = true;
    r.v = s;
    r.err = rf_error_unknown();
    return r;
}
static inline RfShapeResult rf_shape_err(RfRewriteError e) {
    RfShapeResult r;
    r.ok = false;
    r.v = rf_none_shape().v;
    r.err = e;
    return r;
}

/// `let dst = expr?;` in a function returning RfResult.
#define RF_TRY(dst, expr)                  \
    do {                                   \
        RfResult rf_try_ = (expr);         \
        if (!rf_try_.ok) return rf_try_;   \
        (dst) = rf_try_.v;                 \
    } while (0)
/// `let dst = expr?;` for an RfOpt in a function returning RfOpt.
#define RF_TRY_OPT(dst, expr)               \
    do {                                    \
        RfOpt rf_try_ = (expr);             \
        if (!rf_try_.has) return rf_none(); \
        (dst) = rf_try_.v;                  \
    } while (0)

/// skip.rs: SkipNameContext. `values` is copy-on-write: extend/update build a
/// new array, so struct copies never share a growing buffer.
typedef struct RfSkipNameContext {
    bool all;
    StrViewVec values;
} RfSkipNameContext;
void rf_skip_names_extend(RfSkipNameContext *s, const StrViewVec *names);
void rf_skip_names_update(RfSkipNameContext *s, const RfSkipNameContext *other);
bool rf_skip_names_skip(const RfSkipNameContext *s, StrView name);
void rf_skip_names_skip_all(RfSkipNameContext *s);

typedef struct RfSkipContext {
    RfSkipNameContext macros;
    RfSkipNameContext attributes;
} RfSkipContext;
/// get_skip_names reads `#[rustfmt::skip::macros(..)]` argument tokens from pr->tokens.
void rf_skip_ctx_update_with_attrs(RfSkipContext *s, const ParseResult *pr, const AttrVec *attrs);
void rf_skip_ctx_update(RfSkipContext *s, const RfSkipContext *other);
bool rf_is_skip_attr(const PathSegmentVec *segments);

/// visitor.rs: SnippetProvider over the text being formatted (spans are byte
/// offsets into it).
typedef struct RfSnippetProvider {
    StrView text;
} RfSnippetProvider;
static inline RfSnippetProvider rf_sp_new(StrView text) {
    RfSnippetProvider sp = {text};
    return sp;
}
static inline RfOpt rf_sp_span_to_snippet(const RfSnippetProvider *sp, Span span) {
    if (span.lo > span.hi || span.hi > sp->text.len) return rf_none();
    return rf_some(sv_make(sp->text.ptr + span.lo, span.hi - span.lo));
}
static inline StrView rf_sp_entire_snippet(const RfSnippetProvider *sp) { return sp->text; }
static inline uint32_t rf_sp_start_pos(const RfSnippetProvider *sp) { (void)sp; return 0; }
static inline uint32_t rf_sp_end_pos(const RfSnippetProvider *sp) { return (uint32_t)sp->text.len; }
// source_map.rs SpanUtils (searches skip comments and string literals: find_uncommented).
uint32_t rf_sp_span_after(const RfSnippetProvider *sp, Span original, StrView needle);  // panics if absent
uint32_t rf_sp_span_after_last(const RfSnippetProvider *sp, Span original, StrView needle);
uint32_t rf_sp_span_before(const RfSnippetProvider *sp, Span original, StrView needle);  // panics if absent
uint32_t rf_sp_span_before_last(const RfSnippetProvider *sp, Span original, StrView needle);
RfOptU32 rf_sp_opt_span_after(const RfSnippetProvider *sp, Span original, StrView needle);
RfOptU32 rf_sp_opt_span_before(const RfSnippetProvider *sp, Span original, StrView needle);

/// RewriteContext.
typedef struct RfCtx {
    ParseResult *pr;  // the file being formatted (arena for synthetic nodes)
    const RfConfig *config;
    const RfSnippetProvider *snippet_provider;
    RfFormatState *state;
    bool *inside_macro;  // shared cell (shared_ptr<bool>)
    // `mutable` in C++: write through rf_ctx_mut(ctx)->...
    bool use_block;
    bool is_if_else_block;
    bool is_loop_block;
    bool force_one_line_chain;
    bool macro_rewrite_failure;
    bool is_macro_def;
    RfSkipContext skip_context;
    RfRangeVec *skipped_range;  // shared cell (shared_ptr<vector<pair>>)
} RfCtx;

/// A context as `RewriteContext ctx;` + the four pointers: fresh inside_macro
/// and skipped_range cells, flags false.
void rf_ctx_init(RfCtx *ctx, ParseResult *pr, const RfConfig *config, const RfSnippetProvider *sp,
                 RfFormatState *state);
static inline RfCtx *rf_ctx_mut(const RfCtx *ctx) { return (RfCtx *)(uintptr_t)ctx; }
static inline StrView rf_ctx_src(const RfCtx *ctx) { return rf_sp_entire_snippet(ctx->snippet_provider); }
/// context.snippet(span): panics on a span outside the text.
StrView rf_ctx_snippet(const RfCtx *ctx, Span span);
static inline bool rf_ctx_use_block_indent(const RfCtx *ctx) { (void)ctx; return true; }
static inline size_t rf_ctx_budget(const RfCtx *ctx, size_t used_width) {
    return rf_sat_sub(rf_config_max_width(ctx->config), used_width);
}
static inline bool rf_ctx_inside_macro(const RfCtx *ctx) { return *ctx->inside_macro; }
/// enter_macro(): sets inside_macro, returns the previous value
/// (InsideMacroGuard::is_nested); restore with rf_ctx_restore_macro(ctx, prev).
static inline bool rf_ctx_enter_macro(const RfCtx *ctx) {
    bool prev = *ctx->inside_macro;
    *ctx->inside_macro = true;
    return prev;
}
static inline void rf_ctx_restore_macro(const RfCtx *ctx, bool prev) { *ctx->inside_macro = prev; }
static inline void rf_ctx_leave_macro(const RfCtx *ctx) { *ctx->inside_macro = false; }
static inline bool rf_ctx_is_if_else_block(const RfCtx *ctx) { return ctx->is_if_else_block; }
static inline bool rf_ctx_is_loop_block(const RfCtx *ctx) { return ctx->is_loop_block; }
static inline Arena *rf_ctx_arena(const RfCtx *ctx) { return &ctx->pr->arena; }
static inline Edition rf_ctx_edition(const RfCtx *ctx) { return rf_config_edition(ctx->config); }

// ===========================================================================
// spanned.rs: Spanned, with rustfmt's attribute-inclusive spans.

/// rustc's Span::new: swaps lo and hi when lo > hi.
static inline Span rf_mk_sp(uint32_t lo, uint32_t hi) {
    Span s;
    s.lo = lo <= hi ? lo : hi;
    s.hi = lo <= hi ? hi : lo;
    return s;
}
static inline Span rf_mk_sp_lo_plus_one(uint32_t lo) {
    Span s = {lo, lo + 1};
    return s;
}

Span rf_spanned_item(const Item *x);
Span rf_spanned_expr(const Expr *x);
Span rf_spanned_expr_field(const ExprField *x);
Span rf_spanned_local(const Local *x);
Span rf_spanned_where_predicate(const WherePredicate *x);
Span rf_spanned_stmt(const Stmt *x);
Span rf_spanned_pat(const Pat *x);
Span rf_spanned_ty(const Ty *x);
Span rf_spanned_arm(const Arm *x);
Span rf_spanned_param(const Param *x);
Span rf_spanned_generic_param(const GenericParam *x);
Span rf_spanned_field_def(const FieldDef *x);
Span rf_spanned_fn_ret_ty(const FnRetTy *x);
Span rf_spanned_generic_arg(const GenericArg *x);
Span rf_spanned_generic_bound(const GenericBound *x);
Span rf_spanned_precise_capturing_arg(const PreciseCapturingArg *x);

// ===========================================================================
// utils.rs (rust_format_utils.c)

StrView rf_rewrite_ident(const RfCtx *ctx, const Ident *ident);
size_t rf_extra_offset(StrView text, RfShape shape);
bool rf_is_same_visibility(const RfCtx *ctx, const Visibility *a, const Visibility *b);
StrView rf_format_visibility(const RfCtx *ctx, const Visibility *vis);
StrView rf_format_impl_restriction(const RfCtx *ctx, const ImplRestriction *r);
StrView rf_format_coro(const CoroutineKind *k);  // "" for None
StrView rf_format_constness(const Constness *c);
StrView rf_format_constness_right(const Constness *c);
StrView rf_format_defaultness(const Defaultness *d);
StrView rf_format_safety(const Safety *s);
StrView rf_format_auto(bool is_auto);
StrView rf_format_mutability(Mutability m);
typedef struct {
    StrView pinnedness;
    StrView mutability;
} RfPinMut;
RfPinMut rf_format_pinnedness_and_mutability(Pinnedness p, Mutability m);
StrView rf_format_extern(const RfCtx *ctx, const Extern *ext, bool explicit_abi);
/// New arena vectors (the attributes are copied by value, as the C++ did).
AttrVec rf_filter_attributes(const AttrVec *attrs, AttrStyle style);
AttrVec rf_inner_attributes(const AttrVec *attrs);
AttrVec rf_outer_attributes(const AttrVec *attrs);
bool rf_is_single_line(StrView s);
bool rf_first_line_contains_single_line_comment(StrView s);
bool rf_last_line_contains_single_line_comment(StrView s);
bool rf_is_attributes_extendable(StrView attrs_str);
size_t rf_first_line_width(StrView s);
size_t rf_last_line_width(StrView s);
size_t rf_last_line_used_width(StrView s, size_t offset);
size_t rf_trimmed_last_line_width(StrView s);
bool rf_last_line_extendable(StrView s);
bool rf_contains_skip(const RfCtx *ctx, const AttrVec *attrs);
bool rf_semicolon_for_expr(const RfCtx *ctx, const Expr *expr);
const Expr *rf_stmt_expr(const Stmt *stmt);
typedef struct {
    size_t lf;
    size_t crlf;
} RfLfCrlf;
RfLfCrlf rf_count_lf_crlf(StrView input);
size_t rf_count_newlines(StrView input);
RfOpt rf_wrap_str(StrView s, size_t max_width, RfShape shape);
StrView rf_colon_spaces(const RfConfig *config);
const Expr *rf_left_most_sub_expr(const Expr *e);
bool rf_starts_with_newline(StrView s);
bool rf_first_line_ends_with(StrView s, char c);
bool rf_is_block_expr(const RfCtx *ctx, const Expr *expr, StrView repr);
StrView rf_remove_trailing_white_spaces(StrView text);
RfOpt rf_trim_left_preserve_layout(StrView orig, RfIndent indent, const RfConfig *config);
bool rf_is_empty_line(StrView s);
bool rf_indent_next_line(RfFullCodeCharKind kind, StrView line, const RfConfig *config);
size_t rf_unicode_str_width(StrView s);
// String helpers mirroring Rust's str methods.
StrView rf_trim(StrView s);        // str::trim (Unicode White_Space)
StrView rf_trim_start(StrView s);  // str::trim_start
StrView rf_trim_end(StrView s);    // str::trim_end
bool rf_starts_with(StrView s, StrView p);
bool rf_ends_with(StrView s, StrView p);
bool rf_contains(StrView s, StrView p);
bool rf_contains_char(StrView s, char c);
StrViewVec rf_lines(StrView s);  // str::lines (drops one trailing "\n", strips "\r")
StrView rf_join(const StrViewVec *parts, StrView sep);
StrView rf_repeat(StrView s, size_t n);
/// pprust::path_to_string (segments joined by "::", generic args included as written).
StrView rf_path_to_string(const RfCtx *ctx, const Path *path);
bool rf_path_is_global(const Path *path);  // first segment is `{{root}}`

// ===========================================================================
// comment.rs, string.rs (rust_format_comment.c)

typedef enum RfCommentStyleKind {
    RF_CS_DOUBLE_SLASH,
    RF_CS_TRIPLE_SLASH,
    RF_CS_DOC,
    RF_CS_SINGLE_BULLET,
    RF_CS_DOUBLE_BULLET,
    RF_CS_EXCLAMATION,
    RF_CS_CUSTOM,
} RfCommentStyleKind;
typedef struct RfCommentStyle {
    RfCommentStyleKind kind;
    StrView custom;  // Custom: the opener
} RfCommentStyle;
bool rf_comment_style_is_line_comment(RfCommentStyle cs);
bool rf_comment_style_is_block_comment(RfCommentStyle cs);
bool rf_comment_style_is_doc_comment(RfCommentStyle cs);
StrView rf_comment_style_opener(RfCommentStyle cs);
StrView rf_comment_style_closer(RfCommentStyle cs);
StrView rf_comment_style_line_start(RfCommentStyle cs);
RfCommentStyle rf_comment_style(StrView orig, bool normalize_comments);

typedef enum RfCodeCharKind { RF_CCK_NORMAL, RF_CCK_COMMENT } RfCodeCharKind;
bool rf_fcck_is_comment(RfFullCodeCharKind k);
bool rf_fcck_inside_comment(RfFullCodeCharKind k);
bool rf_fcck_is_string(RfFullCodeCharKind k);
bool rf_fcck_is_commented_string(RfFullCodeCharKind k);
RfCodeCharKind rf_fcck_to_codecharkind(RfFullCodeCharKind k);

/// CharClasses over a string: (kind, byte offset, char) per character.
typedef struct RfClassifiedChar {
    RfFullCodeCharKind kind;
    size_t pos;   // byte offset of the char
    uint32_t ch;  // the code point
    size_t len;   // its UTF-8 length
} RfClassifiedChar;
typedef ARRAY(RfClassifiedChar) RfClassifiedCharVec;
RfClassifiedCharVec rf_char_classes(StrView s);
/// LineClasses: (kind, line) per line ("\n" stripped).
typedef struct RfLineClass {
    RfFullCodeCharKind kind;
    StrView line;
} RfLineClass;
typedef ARRAY(RfLineClass) RfLineClassVec;
RfLineClassVec rf_line_classes(StrView s);
/// CommentCodeSlices: (kind, start offset, slice).
typedef struct RfCodeSlice {
    RfCodeCharKind kind;
    size_t start;
    StrView text;
} RfCodeSlice;
typedef ARRAY(RfCodeSlice) RfCodeSliceVec;
RfCodeSliceVec rf_comment_code_slices(StrView s);
/// UngroupedCommentCodeSlices (used by missed_spans).
RfCodeSliceVec rf_ungrouped_comment_code_slices(StrView s);

/// FindUncommented::find_uncommented.
RfOptSize rf_find_uncommented(StrView s, StrView pat);
/// FindUncommented::find_last_uncommented.
RfOptSize rf_find_last_uncommented(StrView s, StrView pat);
bool rf_is_last_comment_block(StrView s);
RfResult rf_combine_strs_with_missing_comments(const RfCtx *ctx, StrView prev_str, StrView next_str, Span span,
                                               RfShape shape, bool allow_extend);
RfResult rf_rewrite_doc_comment(StrView orig, RfShape shape, const RfConfig *config);
RfResult rf_rewrite_comment(StrView orig, bool block_style, RfShape shape, const RfConfig *config);
RfResult rf_rewrite_missing_comment(Span span, RfShape shape, const RfCtx *ctx);
RfResult rf_recover_missing_comment_in_span(Span span, RfShape shape, const RfCtx *ctx, size_t used_width);
RfOptSize rf_find_comment_end(StrView s);
bool rf_contains_comment(StrView text);
StrView rf_recover_comment_removed(StrView new_, Span span, const RfCtx *ctx);
bool rf_filtered_str_fits(StrView snippet, size_t max_width, RfShape shape);

typedef struct RfStringFormat {
    StrView opener;      // "\""
    StrView closer;      // "\""
    StrView line_start;  // " "
    StrView line_end;    // "\\"
    RfShape shape;
    bool trim_end;  // false
    const RfConfig *config;
} RfStringFormat;
static inline RfStringFormat rf_string_format_new(RfShape shape, const RfConfig *config) {
    RfStringFormat f;
    f.opener = SV_LIT("\"");
    f.closer = SV_LIT("\"");
    f.line_start = SV_LIT(" ");
    f.line_end = SV_LIT("\\");
    f.shape = shape;
    f.trim_end = false;
    f.config = config;
    return f;
}
RfOpt rf_rewrite_string(StrView orig, const RfStringFormat *fmt, size_t newline_max_chars);

// ===========================================================================
// attr.rs (rust_format_attr.c)

/// rustc_ast's MetaItem / MetaItemInner, built from an attribute's tokens by
/// parse_meta() (rustc's `Attribute::meta()`: NULL when the args are not a
/// meta-item grammar, e.g. `#[doc = include_str!(..)]` or `#[attr(a b)]`).
typedef struct RfMetaItem RfMetaItem;
typedef struct RfMetaItemInner {
    bool is_lit;
    Lit lit;         // is_lit
    RfMetaItem *mi;  // !is_lit
    Span span;
} RfMetaItemInner;
typedef ARRAY(RfMetaItemInner) RfMetaItemInnerVec;
typedef enum RfMetaItemKind { RF_META_WORD, RF_META_LIST, RF_META_NAME_VALUE } RfMetaItemKind;
struct RfMetaItem {
    RfMetaItemKind kind;
    Safety unsafety;
    Path *path;
    RfMetaItemInnerVec list;  // List (arena_push into rf_ctx_arena)
    Lit value;                // NameValue
    Span list_span;           // List: the parenthesised part
    Span span;
};
/// Attribute::meta(); nodes are allocated in rf_ctx_arena(ctx). NULL when not a meta item.
RfMetaItem *rf_parse_meta(const RfCtx *ctx, const Attribute *attr);
Span rf_spanned_meta_item_inner(const RfMetaItemInner *x);

const AttrVec *rf_get_attrs_from_stmt(const Stmt *stmt);  // never NULL (an empty vector for Empty)
Span rf_get_span_without_attrs(const Stmt *stmt);
AttrVec rf_filter_inline_attrs(const AttrVec *attrs, Span outer_span);
RfResult rf_rewrite_meta_item_inner(const RfCtx *ctx, const RfMetaItemInner *x, RfShape shape);
RfResult rf_rewrite_meta_item(const RfCtx *ctx, const RfMetaItem *x, RfShape shape);
RfResult rf_rewrite_attribute(const RfCtx *ctx, const Attribute *x, RfShape shape);
/// impl Rewrite for [ast::Attribute]
RfResult rf_rewrite_attrs(const RfCtx *ctx, const AttrVec *attrs, RfShape shape);
RfResult rf_rewrite_attr_slice(const RfCtx *ctx, const Attribute *attrs, size_t n, RfShape shape);

// ===========================================================================
// lists.rs (rust_format_lists.c)

typedef enum RfDefinitiveListTacticKind {
    RF_DLT_VERTICAL,
    RF_DLT_HORIZONTAL,
    RF_DLT_MIXED,
    RF_DLT_SPECIAL_MACRO,
} RfDefinitiveListTacticKind;
typedef struct RfDefinitiveListTactic {
    RfDefinitiveListTacticKind kind;
    size_t special;  // SpecialMacro(n)
} RfDefinitiveListTactic;
static inline RfDefinitiveListTactic rf_dlt(RfDefinitiveListTacticKind kind) {
    RfDefinitiveListTactic t = {kind, 0};
    return t;
}
static inline RfDefinitiveListTactic rf_dlt_special_macro(size_t n) {
    RfDefinitiveListTactic t = {RF_DLT_SPECIAL_MACRO, n};
    return t;
}
static inline bool rf_dlt_eq(RfDefinitiveListTactic a, RfDefinitiveListTactic b) {
    return a.kind == b.kind && a.special == b.special;
}
static inline bool rf_dlt_ends_with_newline(RfDefinitiveListTactic t, RfIndentStyle style) {
    (void)style;
    return t.kind != RF_DLT_HORIZONTAL;
}

typedef enum RfListTacticKind {
    RF_LT_VERTICAL,
    RF_LT_HORIZONTAL,
    RF_LT_HORIZONTAL_VERTICAL,
    RF_LT_LIMITED_HORIZONTAL_VERTICAL,
    RF_LT_MIXED,
} RfListTacticKind;
typedef struct RfListTactic {
    RfListTacticKind kind;
    size_t limit;  // LimitedHorizontalVertical(n)
} RfListTactic;
static inline RfListTactic rf_lt(RfListTacticKind kind) {
    RfListTactic t = {kind, 0};
    return t;
}
static inline RfListTactic rf_lt_limited_horizontal_vertical(size_t n) {
    RfListTactic t = {RF_LT_LIMITED_HORIZONTAL_VERTICAL, n};
    return t;
}

typedef enum RfSeparatorTactic { RF_SEP_TACTIC_ALWAYS, RF_SEP_TACTIC_NEVER, RF_SEP_TACTIC_VERTICAL } RfSeparatorTactic;
RF_OPT_TYPE(RfOptSeparatorTactic, RfSeparatorTactic);
static inline RfSeparatorTactic rf_separator_tactic_from_bool(bool b) {
    return b ? RF_SEP_TACTIC_ALWAYS : RF_SEP_TACTIC_NEVER;
}
typedef enum RfSeparatorPlace { RF_SEP_PLACE_FRONT, RF_SEP_PLACE_BACK } RfSeparatorPlace;
RfSeparatorPlace rf_separator_place_from_tactic(RfSeparatorPlace def, RfDefinitiveListTactic tactic, StrView sep);
typedef enum RfSeparator { RF_SEPARATOR_COMMA, RF_SEPARATOR_VERTICAL_BAR } RfSeparator;
static inline size_t rf_separator_len(RfSeparator s) { return s == RF_SEPARATOR_COMMA ? 2 : 3; }

/// ListFormatting: set the fields directly after rf_list_formatting_new
/// (the C++ builder methods tactic(..), separator(..) ... are field writes).
typedef struct RfListFormatting {
    RfDefinitiveListTactic tactic;  // Vertical
    StrView separator;              // ","
    RfSeparatorTactic trailing_separator;  // Never
    RfSeparatorPlace separator_place;      // Back
    RfShape shape;
    bool ends_with_newline;  // true
    bool preserve_newline;   // false
    bool nested;             // false
    bool align_comments;     // true
    const RfConfig *config;
} RfListFormatting;
static inline RfListFormatting rf_list_formatting_new(RfShape shape, const RfConfig *config) {
    RfListFormatting f;
    f.tactic = rf_dlt(RF_DLT_VERTICAL);
    f.separator = SV_LIT(",");
    f.trailing_separator = RF_SEP_TACTIC_NEVER;
    f.separator_place = RF_SEP_PLACE_BACK;
    f.shape = shape;
    f.ends_with_newline = true;
    f.preserve_newline = false;
    f.nested = false;
    f.align_comments = true;
    f.config = config;
    return f;
}
bool rf_list_formatting_needs_trailing_separator(const RfListFormatting *f);

typedef enum RfListItemCommentStyle {
    RF_LICS_SAME_LINE,
    RF_LICS_DIFFERENT_LINE,
    RF_LICS_NONE,
} RfListItemCommentStyle;
typedef struct RfListItem {
    RfOpt pre_comment;
    RfListItemCommentStyle pre_comment_style;  // None
    RfResult item;                             // Ok("")
    RfOpt post_comment;
    bool new_lines;
} RfListItem;
typedef ARRAY(RfListItem) RfListItemVec;
RF_OPT_TYPE(RfOptListItem, RfListItem);

/// ListItem{} (the C++ default: item = Ok(""), no comments).
static inline RfListItem rf_list_item_empty(void) {
    RfListItem it;
    it.pre_comment = rf_none();
    it.pre_comment_style = RF_LICS_NONE;
    it.item = rf_ok(sv_make("", 0));
    it.post_comment = rf_none();
    it.new_lines = false;
    return it;
}
RfListItem rf_list_item_from_item(RfResult item);
RfListItem rf_list_item_from_str(StrView s);
static inline StrView rf_list_item_inner_as_ref(const RfListItem *it) {
    return it->item.ok ? it->item.v : sv_make("", 0);
}
bool rf_list_item_is_different_group(const RfListItem *it);
bool rf_list_item_is_multiline(const RfListItem *it);
bool rf_list_item_has_single_line_comment(const RfListItem *it);
bool rf_list_item_has_comment(const RfListItem *it);
bool rf_list_item_is_substantial(const RfListItem *it);

/// definitive_tactic over items[0..len) (both C++ overloads; pass v.items, v.len for a vector).
RfDefinitiveListTactic rf_definitive_tactic(const RfListItem *items, size_t len, RfListTactic tactic,
                                            RfSeparator sep, size_t width);
RfResult rf_write_list(const RfListItemVec *items, const RfListFormatting *formatting);
typedef struct {
    RfOpt comment;
    RfListItemCommentStyle style;
} RfPreComment;
RfPreComment rf_extract_pre_comment(StrView pre_snippet);
RfOpt rf_extract_post_comment(StrView post_snippet, size_t comment_end, StrView separator, bool is_last);
size_t rf_get_comment_end(StrView post_snippet, StrView separator, StrView terminator, bool is_last);
bool rf_has_extra_newline(StrView post_snippet, size_t comment_end);

/// itemize_list over `n` elements, eagerly: get_lo / get_hi / get_item_string
/// are called with `env` and the element index (rustfmt's ListItems
/// iterator; the items come out in order, all of them).
typedef uint32_t (*RfSpanPosFn)(void *env, size_t index);
typedef RfResult (*RfItemStringFn)(void *env, size_t index);
RfListItemVec rf_itemize_list(const RfSnippetProvider *sp, size_t n, StrView terminator, StrView separator,
                              RfSpanPosFn get_lo, RfSpanPosFn get_hi, RfItemStringFn get_item_string, void *env,
                              uint32_t prev_span_end, uint32_t next_span_start, bool leave_last);
size_t rf_total_item_width(const RfListItem *item);
/// struct_lit_shape: has == false is the ExceedsMaxWidthError.
typedef struct {
    bool has;
    RfOptShape h_shape;
    RfShape v_shape;
} RfStructLitShape;
RfStructLitShape rf_struct_lit_shape(RfShape shape, const RfCtx *ctx, size_t prefix_width, size_t suffix_width);
RfDefinitiveListTactic rf_struct_lit_tactic(RfOptShape h_shape, const RfCtx *ctx, const RfListItemVec *items);
RfShape rf_shape_for_tactic(RfDefinitiveListTactic tactic, RfOptShape h_shape, RfShape v_shape);
RfListFormatting rf_struct_lit_formatting(RfShape shape, RfDefinitiveListTactic tactic, const RfCtx *ctx,
                                          bool force_no_trailing_comma);

// ===========================================================================
// RwNode: a tagged pointer to anything rewritable (rustfmt's generic
// `R: Rewrite + Spanned` parameters and overflow.rs's OverflowableItem).

typedef struct RfMacroArg RfMacroArg;
typedef struct RfSegmentParam RfSegmentParam;
typedef struct RfTuplePatField RfTuplePatField;
typedef struct RfRangeOperand RfRangeOperand;

typedef enum RfRwKind {
    RF_RW_NONE,
    RF_RW_EXPR,
    RF_RW_GENERIC_PARAM,
    RF_RW_MACRO_ARG,
    RF_RW_META_ITEM_INNER,
    RF_RW_SEGMENT_PARAM,
    RF_RW_FIELD_DEF,
    RF_RW_TUPLE_PAT_FIELD,
    RF_RW_TY,
    RF_RW_PAT,
    RF_RW_PRECISE_CAPTURING_ARG,
    // Not overflowable, but rewritable + spanned (rewrite_pair / rewrite_assign_rhs operands ...):
    RF_RW_GENERIC_BOUNDS,
    RF_RW_GENERIC_BOUND,
    RF_RW_LIFETIME,
    RF_RW_ANON_CONST,
    RF_RW_PATH,
    RF_RW_USE_TREE,
    RF_RW_RANGE_OPERAND,
    RF_RW_FN_RET_TY,
    RF_RW_TY_PAT,
    RF_RW_TRAIT_REF,
    RF_RW_POLY_TRAIT_REF,
    RF_RW_OPAQUE,
} RfRwKind;

/// RwNode::opaque's closure: `env` is whatever the creator passed.
typedef RfResult (*RfOpaqueRewriteFn)(void *env, const RfCtx *ctx, RfShape shape);

typedef struct RfRwNode {
    RfRwKind kind;
    const void *p;  // the node; cast back with (const T *)n.p (C++ as<T>())
    /// GenericBounds (a list has no span of its own) and Opaque: the span to use.
    Span span_override;
    /// Opaque: any other rewritable thing.
    RfOpaqueRewriteFn opaque_rewrite;
    void *opaque_env;
} RfRwNode;
typedef ARRAY(RfRwNode) RfRwNodeVec;
RF_OPT_TYPE(RfOptRwNode, RfRwNode);

static inline RfRwNode rf_rw(RfRwKind kind, const void *p) {
    RfRwNode n;
    n.kind = kind;
    n.p = p;
    n.span_override.lo = 0;
    n.span_override.hi = 0;
    n.opaque_rewrite = NULL;
    n.opaque_env = NULL;
    return n;
}
static inline RfRwNode rf_rw_none(void) { return rf_rw(RF_RW_NONE, NULL); }
static inline RfRwNode rf_rw_expr(const Expr *x) { return rf_rw(RF_RW_EXPR, x); }
static inline RfRwNode rf_rw_ty(const Ty *x) { return rf_rw(RF_RW_TY, x); }
static inline RfRwNode rf_rw_pat(const Pat *x) { return rf_rw(RF_RW_PAT, x); }
static inline RfRwNode rf_rw_generic_param(const GenericParam *x) { return rf_rw(RF_RW_GENERIC_PARAM, x); }
static inline RfRwNode rf_rw_field_def(const FieldDef *x) { return rf_rw(RF_RW_FIELD_DEF, x); }
static inline RfRwNode rf_rw_precise_capturing_arg(const PreciseCapturingArg *x) {
    return rf_rw(RF_RW_PRECISE_CAPTURING_ARG, x);
}
static inline RfRwNode rf_rw_meta_item_inner(const RfMetaItemInner *x) { return rf_rw(RF_RW_META_ITEM_INNER, x); }
static inline RfRwNode rf_rw_macro_arg(const RfMacroArg *x) { return rf_rw(RF_RW_MACRO_ARG, x); }
static inline RfRwNode rf_rw_segment_param(const RfSegmentParam *x) { return rf_rw(RF_RW_SEGMENT_PARAM, x); }
static inline RfRwNode rf_rw_tuple_pat_field(const RfTuplePatField *x) { return rf_rw(RF_RW_TUPLE_PAT_FIELD, x); }
static inline RfRwNode rf_rw_generic_bound(const GenericBound *x) { return rf_rw(RF_RW_GENERIC_BOUND, x); }
static inline RfRwNode rf_rw_lifetime(const Lifetime *x) { return rf_rw(RF_RW_LIFETIME, x); }
static inline RfRwNode rf_rw_anon_const(const AnonConst *x) { return rf_rw(RF_RW_ANON_CONST, x); }
static inline RfRwNode rf_rw_fn_ret_ty(const FnRetTy *x) { return rf_rw(RF_RW_FN_RET_TY, x); }
static inline RfRwNode rf_rw_ty_pat(const TyPat *x) { return rf_rw(RF_RW_TY_PAT, x); }
static inline RfRwNode rf_rw_poly_trait_ref(const PolyTraitRef *x) { return rf_rw(RF_RW_POLY_TRAIT_REF, x); }
static inline RfRwNode rf_rw_range_operand(const RfRangeOperand *x) { return rf_rw(RF_RW_RANGE_OPERAND, x); }
static inline RfRwNode rf_rw_bounds(const GenericBounds *b, Span span) {
    RfRwNode n = rf_rw(RF_RW_GENERIC_BOUNDS, b);
    n.span_override = span;
    return n;
}
static inline RfRwNode rf_rw_opaque(Span span, RfOpaqueRewriteFn f, void *env) {
    RfRwNode n = rf_rw(RF_RW_OPAQUE, NULL);
    n.span_override = span;
    n.opaque_rewrite = f;
    n.opaque_env = env;
    return n;
}
RfResult rf_rewrite_rw(const RfCtx *ctx, const RfRwNode *n, RfShape shape);
static inline RfOpt rf_rewrite_opt_rw(const RfCtx *ctx, const RfRwNode *n, RfShape shape) {
    return rf_opt(rf_rewrite_rw(ctx, n, shape));
}
Span rf_spanned_rw(const RfRwNode *n);

// ===========================================================================
// overflow.rs (rust_format_overflow.c)

typedef RfRwNode RfOverflowableItem;  // restricted to the first block of RfRwKind
bool rf_overflowable_is_simple(const RfOverflowableItem *it);
bool rf_overflowable_is_expr(const RfOverflowableItem *it);
bool rf_overflowable_is_nested_call(const RfOverflowableItem *it);
const Expr *rf_overflowable_to_expr(const RfOverflowableItem *it);
bool rf_overflowable_can_be_overflowed(const RfOverflowableItem *it, const RfCtx *ctx, size_t len);

/// Delimiter for rewrite_with_square_brackets' delim_token.
typedef enum RfDelimiter {
    RF_DELIM_PARENTHESIS,
    RF_DELIM_BRACE,
    RF_DELIM_BRACKET,
    RF_DELIM_INVISIBLE,
} RfDelimiter;
RF_OPT_TYPE(RfOptDelimiter, RfDelimiter);

RfResult rf_rewrite_with_parens(const RfCtx *ctx, StrView ident, const RfRwNodeVec *items, RfShape shape, Span span,
                                size_t item_max_width, RfOptSeparatorTactic force_separator_tactic);
RfResult rf_rewrite_with_angle_brackets(const RfCtx *ctx, StrView ident, const RfRwNodeVec *items, RfShape shape,
                                        Span span);
RfResult rf_rewrite_with_square_brackets(const RfCtx *ctx, StrView name, const RfRwNodeVec *items, RfShape shape,
                                         Span span, RfOptSeparatorTactic force_separator_tactic,
                                         RfOptDelimiter delim_token);
/// Option<(bool, usize)>: (all_simple, num_args_before).
typedef struct {
    bool has;
    bool all_simple;
    size_t num_args_before;
} RfArgsOffset;
RfArgsOffset rf_maybe_get_args_offset(StrView callee_str, const RfRwNodeVec *args, const RfConfig *config);

// ===========================================================================
// pairs.rs (rust_format_pairs.c)

typedef struct RfPairParts {
    StrView prefix;
    StrView infix;
    StrView suffix;
} RfPairParts;
static inline RfPairParts rf_pair_parts(StrView prefix, StrView infix, StrView suffix) {
    RfPairParts p = {prefix, infix, suffix};
    return p;
}
static inline RfPairParts rf_pair_parts_infix(StrView infix) {
    return rf_pair_parts(sv_make("", 0), infix, sv_make("", 0));
}
RfResult rf_rewrite_all_pairs(const Expr *expr, RfShape shape, const RfCtx *ctx);
RfResult rf_rewrite_pair(const RfRwNode *lhs, const RfRwNode *rhs, RfPairParts pp, const RfCtx *ctx, RfShape shape,
                         RfSeparatorPlace separator_place);

// ===========================================================================
// vertical.rs -- only reachable with struct_field_align_threshold > 0, which
// is not the default; not ported.

// ===========================================================================
// expr.rs (rust_format_expr.c)

typedef enum RfExprType { RF_EXPR_TYPE_STATEMENT, RF_EXPR_TYPE_SUB_EXPRESSION } RfExprType;
typedef enum RfRhsAssignKindKind { RF_RHS_EXPR, RF_RHS_BOUNDS, RF_RHS_TY } RfRhsAssignKindKind;
typedef struct RfRhsAssignKind {
    RfRhsAssignKindKind kind;  // Ty
    const Expr *expr;          // Expr: the expression (rustfmt keeps its ExprKind)
} RfRhsAssignKind;
static inline RfRhsAssignKind rf_rhs_of_expr(const Expr *e) {
    RfRhsAssignKind k = {RF_RHS_EXPR, e};
    return k;
}
static inline RfRhsAssignKind rf_rhs_bounds(void) {
    RfRhsAssignKind k = {RF_RHS_BOUNDS, NULL};
    return k;
}
static inline RfRhsAssignKind rf_rhs_ty(void) {
    RfRhsAssignKind k = {RF_RHS_TY, NULL};
    return k;
}
typedef enum RfRhsTactics {
    RF_RHS_TACTICS_DEFAULT,
    RF_RHS_TACTICS_FORCE_NEXT_LINE_WITHOUT_INDENT,
    RF_RHS_TACTICS_ALLOW_OVERFLOW,
} RfRhsTactics;

bool rf_lit_ends_in_dot(const Lit *lit, const RfCtx *ctx);
bool rf_float_lit_ends_in_dot(StrView symbol, StrView suffix);
RfResult rf_format_expr(const Expr *expr, RfExprType expr_type, const RfCtx *ctx, RfShape shape);
RfResult rf_rewrite_array(StrView name, const RfRwNodeVec *exprs, Span span, const RfCtx *ctx, RfShape shape,
                          RfOptSeparatorTactic force_separator_tactic, RfOptDelimiter delim_token);
/// attrs and label may be NULL (None).
RfResult rf_rewrite_block_with_visitor(const RfCtx *ctx, StrView prefix, const Block *block, const AttrVec *attrs,
                                       const Label *label, RfShape shape, bool has_braces);
RfResult rf_rewrite_let_else_block(const Block *block, bool allow_single_line, const RfCtx *ctx, RfShape shape);
RfOpt rf_rewrite_cond(const RfCtx *ctx, const Expr *expr, RfShape shape);
StrView rf_rewrite_else_kw_with_comments(bool force_newline_else, bool is_last, const RfCtx *ctx, Span span,
                                         RfShape shape);
bool rf_block_contains_comment(const RfCtx *ctx, const Block *block);
bool rf_is_simple_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs);
bool rf_is_simple_block_stmt(const RfCtx *ctx, const Block *block, const AttrVec *attrs);
bool rf_is_empty_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs);
bool rf_stmt_is_expr(const Stmt *stmt);
bool rf_is_unsafe_block(const Block *block);
RfResult rf_rewrite_literal(const RfCtx *ctx, const Lit *lit, Span span, RfShape shape);
RfResult rf_rewrite_call(const RfCtx *ctx, StrView callee, const ExprPtrVec *args, Span span, RfShape shape);
bool rf_is_simple_expr(const Expr *expr);
bool rf_is_every_expr_simple(const RfRwNodeVec *lists);
bool rf_can_be_overflowed_expr(const RfCtx *ctx, const Expr *expr, size_t args_len);
bool rf_is_nested_call(const Expr *expr);
bool rf_span_ends_with_comma(const RfCtx *ctx, Span span);
RfResult rf_rewrite_paren(const RfCtx *ctx, const Expr *subexpr, RfShape shape, Span span);
RfResult rf_wrap_struct_field(const RfCtx *ctx, const AttrVec *attrs, StrView fields_str, RfShape shape,
                              RfShape nested_shape, size_t one_line_width);
StrView rf_struct_lit_field_separator(const RfConfig *config);
RfResult rf_rewrite_field(const RfCtx *ctx, const ExprField *field, RfShape shape, size_t prefix_max_width);
RfResult rf_rewrite_tuple(const RfCtx *ctx, const RfRwNodeVec *items, Span span, RfShape shape,
                          bool is_singleton_tuple);
RfResult rf_rewrite_unary_prefix(const RfCtx *ctx, StrView prefix, const RfRwNode *rewrite, RfShape shape);
RfResult rf_rewrite_unary_suffix(const RfCtx *ctx, StrView suffix, const RfRwNode *rewrite, RfShape shape);
RfResult rf_rewrite_assign_rhs(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, const RfRhsAssignKind *rhs_kind,
                               RfShape shape);
RfResult rf_rewrite_assign_rhs_expr(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, RfShape shape,
                                    const RfRhsAssignKind *rhs_kind, RfRhsTactics rhs_tactics);
RfResult rf_rewrite_assign_rhs_with(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, RfShape shape,
                                    const RfRhsAssignKind *rhs_kind, RfRhsTactics rhs_tactics);
RfResult rf_rewrite_assign_rhs_with_comments(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, RfShape shape,
                                             const RfRhsAssignKind *rhs_kind, RfRhsTactics rhs_tactics,
                                             Span between_span, bool allow_extend);
bool rf_prefer_next_line(StrView orig_rhs, StrView next_line_rhs, RfRhsTactics rhs_tactics);
bool rf_is_method_call(const Expr *expr);
RfResult rf_rewrite_expr(const RfCtx *ctx, const Expr *x, RfShape shape);
RfResult rf_rewrite_block(const RfCtx *ctx, const Block *x, RfShape shape);
RfResult rf_rewrite_expr_field(const RfCtx *ctx, const ExprField *x, RfShape shape);

// ===========================================================================
// stmt.rs (rust_format_stmt.c)

/// rustfmt's stmt::Stmt wrapper.
typedef struct RfStmtW {
    const Stmt *inner;
    bool is_last;
} RfStmtW;
typedef ARRAY(RfStmtW) RfStmtWVec;
RF_OPT_TYPE(RfOptStmtW, RfStmtW);
static inline const Stmt *rf_stmtw_as_ast_node(const RfStmtW *s) { return s->inner; }
const Item *rf_stmtw_to_item(const RfStmtW *s);
bool rf_stmtw_is_empty(const RfStmtW *s);
bool rf_stmtw_is_last_expr(const RfStmtW *s);
RfOptStmtW rf_stmtw_from_simple_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs);
static inline RfStmtW rf_stmtw_from_ast_node(const Stmt *inner, bool is_last) {
    RfStmtW s = {inner, is_last};
    return s;
}
RfStmtWVec rf_stmtw_from_ast_nodes(const StmtPtrVec *stmts);
Span rf_spanned_stmtw(const RfStmtW *s);
RfResult rf_rewrite_stmtw(const RfCtx *ctx, const RfStmtW *s, RfShape shape);
RfResult rf_rewrite_local(const RfCtx *ctx, const Local *x, RfShape shape);  // items.rs

// ===========================================================================
// closures.rs (rust_format_closures.c)

RfResult rf_rewrite_closure(const Closure *closure, Span span, const RfCtx *ctx, RfShape shape);
RfResult rf_rewrite_last_closure(const RfCtx *ctx, const Expr *expr, RfShape shape);
bool rf_args_have_many_closure(const RfRwNodeVec *args);

// ===========================================================================
// matches.rs (rust_format_matches.c)

RfResult rf_rewrite_match(const RfCtx *ctx, const Expr *cond, const ArmVec *arms, RfShape shape, Span span,
                          const AttrVec *attrs, MatchKind match_kind);

// ===========================================================================
// chains.rs (rust_format_chains.c)

RfResult rf_rewrite_chain(const Expr *expr, const RfCtx *ctx, RfShape shape);

// ===========================================================================
// patterns.rs (rust_format_patterns.c)

struct RfTuplePatField {
    const Pat *pat;  // Pat
    bool dotdot;     // Dotdot(span)
    Span span;
};
Span rf_spanned_tuple_pat_field(const RfTuplePatField *x);
/// patterns.rs's RangeOperand<'a, T>: an optional range bound.
struct RfRangeOperand {
    const Expr *operand;  // NULL = none
    Span span;
};
Span rf_spanned_range_operand(const RfRangeOperand *x);
bool rf_is_short_pattern(const RfCtx *ctx, const Pat *pat, StrView pat_str);
RfResult rf_rewrite_range_pat(const RfCtx *ctx, RfShape shape, const Expr *lhs, const Expr *rhs, RangeEndKind end_kind,
                              Span end_span, Span span);
bool rf_can_be_overflowed_pat(const RfCtx *ctx, const RfTuplePatField *pat, size_t len);
RfResult rf_rewrite_pat(const RfCtx *ctx, const Pat *x, RfShape shape);
RfResult rf_rewrite_pat_field(const RfCtx *ctx, const PatField *x, RfShape shape);
RfResult rf_rewrite_tuple_pat_field(const RfCtx *ctx, const RfTuplePatField *x, RfShape shape);
RfResult rf_rewrite_range_operand(const RfCtx *ctx, const RfRangeOperand *x, RfShape shape);

// ===========================================================================
// types.rs (rust_format_types.c)

typedef enum RfPathContext { RF_PATH_CTX_EXPR, RF_PATH_CTX_TYPE, RF_PATH_CTX_IMPORT } RfPathContext;
/// types.rs's SegmentParam.
typedef enum RfSegmentParamKind {
    RF_SEGMENT_PARAM_CONST,
    RF_SEGMENT_PARAM_LIFETIME,
    RF_SEGMENT_PARAM_TYPE,
    RF_SEGMENT_PARAM_BINDING,
} RfSegmentParamKind;
struct RfSegmentParam {
    RfSegmentParamKind kind;  // Type
    const AnonConst *konst;
    const Lifetime *lifetime;
    const Ty *ty;
    const AssocItemConstraint *binding;
};
RfSegmentParam rf_segment_param_from_generic_arg(const AngleBracketedArg *arg);
Span rf_spanned_segment_param(const RfSegmentParam *x);
RfResult rf_rewrite_path(const RfCtx *ctx, RfPathContext path_context, const QSelf *qself, const Path *path,
                         RfShape shape);
const GenericBounds *rf_opaque_ty(const Ty *ty);  // ty may be NULL
bool rf_can_be_overflowed_type(const RfCtx *ctx, const Ty *ty, size_t len);
RfOpt rf_rewrite_bound_params(const RfCtx *ctx, RfShape shape, const GenericParamPtrVec *params);
RfResult rf_rewrite_segment_param(const RfCtx *ctx, const RfSegmentParam *x, RfShape shape);
RfResult rf_rewrite_precise_capturing_arg(const RfCtx *ctx, const PreciseCapturingArg *x, RfShape shape);
RfResult rf_rewrite_assoc_item_constraint(const RfCtx *ctx, const AssocItemConstraint *x, RfShape shape);
RfResult rf_rewrite_where_predicate(const RfCtx *ctx, const WherePredicate *x, RfShape shape);
RfResult rf_rewrite_generic_arg(const RfCtx *ctx, const GenericArg *x, RfShape shape);
RfResult rf_rewrite_anon_const(const RfCtx *ctx, const AnonConst *x, RfShape shape);
RfResult rf_rewrite_lifetime(const RfCtx *ctx, const Lifetime *x, RfShape shape);
RfResult rf_rewrite_generic_bound(const RfCtx *ctx, const GenericBound *x, RfShape shape);
RfResult rf_rewrite_generic_bounds(const RfCtx *ctx, const GenericBounds *x, RfShape shape);
RfResult rf_rewrite_generic_param(const RfCtx *ctx, const GenericParam *x, RfShape shape);
RfResult rf_rewrite_poly_trait_ref(const RfCtx *ctx, const PolyTraitRef *x, RfShape shape);
/// impl Rewrite for ast::TraitRef (a path)
RfResult rf_rewrite_trait_ref(const RfCtx *ctx, const Path *trait_ref, RfShape shape);
RfResult rf_rewrite_ty(const RfCtx *ctx, const Ty *x, RfShape shape);
RfResult rf_rewrite_ty_pat(const RfCtx *ctx, const TyPat *x, RfShape shape);

// ===========================================================================
// items.rs (rust_format_items.c)

typedef enum RfItemVisitorKind {
    RF_IVK_ITEM,
    RF_IVK_ASSOC_TRAIT_ITEM,
    RF_IVK_ASSOC_IMPL_ITEM,
    RF_IVK_FOREIGN_ITEM,
} RfItemVisitorKind;
typedef enum RfFnBraceStyle { RF_FN_BRACE_SAME_LINE, RF_FN_BRACE_NEXT_LINE, RF_FN_BRACE_NONE } RfFnBraceStyle;

typedef struct RfVisitor RfVisitor;

RfResult rf_format_impl(const RfCtx *ctx, const Item *item, RfIndent offset);
RfResult rf_format_trait(const RfCtx *ctx, const Item *item, RfIndent offset);
RfResult rf_format_trait_alias(const RfCtx *ctx, const Item *item, RfShape shape);
RfResult rf_rewrite_type_alias(const Item *item, const RfCtx *ctx, RfIndent indent, RfItemVisitorKind visitor_kind,
                               Span span);
RfResult rf_rewrite_struct_field_prefix(const RfCtx *ctx, const FieldDef *field);
RfResult rf_rewrite_struct_field(const RfCtx *ctx, const FieldDef *field, RfShape shape, size_t lhs_max_width);
uint32_t rf_span_lo_for_param(const Param *param);
uint32_t rf_span_hi_for_param(const RfCtx *ctx, const Param *param);
bool rf_is_named_param(const Param *param);
RfResult rf_rewrite_mod(const RfCtx *ctx, const Item *item, RfShape attrs_shape);
RfResult rf_rewrite_extern_crate(const RfCtx *ctx, const Item *item, RfShape attrs_shape);
bool rf_is_mod_decl(const Item *item);
bool rf_is_use_item(const Item *item);
bool rf_is_extern_crate(const Item *item);
RfResult rf_rewrite_field_def(const RfCtx *ctx, const FieldDef *x, RfShape shape);
RfResult rf_rewrite_fn_ret_ty(const RfCtx *ctx, const FnRetTy *x, RfShape shape);
RfResult rf_rewrite_param(const RfCtx *ctx, const Param *x, RfShape shape);
// FmtVisitor methods that live in items.rs, as free functions:
void rf_visit_static(RfVisitor *v, const Item *item);  // Static / Const items
void rf_visit_struct(RfVisitor *v, const Item *item);  // Struct / Union items
void rf_visit_enum(RfVisitor *v, const Item *item);
void rf_format_foreign_mod(RfVisitor *v, const Item *item);
/// rewrite_fn_before_block for a fn item (any context); has == false = failure.
typedef struct {
    bool has;
    StrView s;
    RfFnBraceStyle brace_style;
} RfFnBeforeBlock;
RfFnBeforeBlock rf_rewrite_fn_before_block(RfVisitor *v, RfIndent indent, const Item *fn_item, Span span);
/// A closure-style fn signature without a body (trait methods `fn f();`).
RfResult rf_rewrite_required_fn(RfVisitor *v, RfIndent indent, const Item *fn_item, Span span);
RfOpt rf_single_line_fn(const RfVisitor *v, StrView fn_str, const Block *block, const AttrVec *inner_attrs);

// ===========================================================================
// imports.rs, reorder.rs, sort.rs (rust_format_imports.c, rust_format_reorder.c)

void rf_format_import(RfVisitor *v, const Item *item);
/// reorder.rs: FmtVisitor::visit_items_with_reordering over items[0..len).
void rf_visit_items_with_reordering(RfVisitor *v, const Item *const *items, size_t len);
/// sort.rs
int rf_version_sort(StrView a, StrView b);  // <0, 0, >0

// imports.rs's own UseTree / UseSegment model (was rust_format_imports.h),
// shared by imports and reorder.

/// imports.rs UseSegmentKind; the variant order is the declaration order.
typedef enum RfUseSegmentKindTag {
    RF_USE_SEG_IDENT,
    RF_USE_SEG_SLF,
    RF_USE_SEG_SUPER,
    RF_USE_SEG_CRATE,
    RF_USE_SEG_GLOB,
    RF_USE_SEG_LIST,
} RfUseSegmentKindTag;

typedef struct RfUseTree RfUseTree;
typedef ARRAY(RfUseTree) RfUseTreeVec;

/// imports.rs UseSegment { kind: UseSegmentKind, style_edition }.
typedef struct RfUseSegment {
    RfUseSegmentKindTag tag;  // Glob
    StrView ident;            // Ident(ident, _)
    RfOpt alias;              // Ident(_, alias), Slf(alias), Super(alias), Crate(alias)
    RfUseTreeVec list;        // List(list)
    RfStyleEdition style_edition;
} RfUseSegment;
typedef ARRAY(RfUseSegment) RfUseSegmentVec;
StrView rf_use_segment_to_string(const RfUseSegment *s);  // impl Display for UseSegmentKind
int rf_use_segment_cmp(const RfUseSegment *a, const RfUseSegment *b);  // impl Ord: <0, 0, >0
bool rf_use_segment_eq(const RfUseSegment *a, const RfUseSegment *b);  // #[derive(PartialEq)]

/// imports.rs UseTree.
struct RfUseTree {
    RfUseSegmentVec path;
    Span span;
    RfOptListItem list_item;  // comment information within nested use tree
    // Additional fields for top level use items (None = NULL).
    const Visibility *visibility;
    const AttrVec *attrs;
};
RF_OPT_TYPE(RfOptUseTree, RfUseTree);
Span rf_use_tree_span(const RfUseTree *t);            // impl Spanned for UseTree (C++ span_())
StrView rf_use_tree_to_string(const RfUseTree *t);    // impl Display
int rf_use_tree_cmp(const RfUseTree *a, const RfUseTree *b);  // impl Ord: <0, 0, >0
bool rf_use_tree_eq(const RfUseTree *a, const RfUseTree *b);  // impl PartialEq: the paths only
RfResult rf_use_tree_rewrite_top_level(const RfUseTree *t, const RfCtx *ctx, RfShape shape);
/// impl Rewrite for UseTree (no attributes, visibility or trailing `;`).
RfResult rf_rewrite_use_tree(const RfCtx *ctx, const RfUseTree *t, RfShape shape);
RfUseTree rf_use_tree_from_path(RfUseSegmentVec path, Span span);
RfOptUseTree rf_use_tree_from_ast_with_normalization(const RfCtx *ctx, const Item *item);
/// opt_lo: has == false = None.
RfUseTree rf_use_tree_from_ast(const RfCtx *ctx, const UseTree *a, RfOptListItem list_item,
                               const Visibility *visibility, RfOptU32 opt_lo, const AttrVec *attrs);
/// UseTree::normalize (consumes `t` in Rust; returns the normalized tree).
RfUseTree rf_use_tree_normalize(RfUseTree t);
bool rf_use_tree_has_comment(const RfUseTree *t);
/// slice::sort() over UseTree's Ord (stable).
void rf_sort_use_trees(RfUseTreeVec *v);
/// Vec::dedup() over UseTree's PartialEq.
void rf_dedup_use_trees(RfUseTreeVec *v);

// ===========================================================================
// macros.rs (rust_format_macros.c)

typedef enum RfMacroPosition {
    RF_MACRO_POS_ITEM,
    RF_MACRO_POS_STATEMENT,
    RF_MACRO_POS_EXPRESSION,
    RF_MACRO_POS_PAT,
} RfMacroPosition;
typedef enum RfMacroArgKind {
    RF_MACRO_ARG_EXPR,
    RF_MACRO_ARG_TY,
    RF_MACRO_ARG_PAT,
    RF_MACRO_ARG_ITEM,
    RF_MACRO_ARG_KEYWORD,
} RfMacroArgKind;
struct RfMacroArg {
    RfMacroArgKind kind;  // Expr
    Expr *expr;
    Ty *ty;
    Pat *pat;
    Item *item;
    Ident keyword;  // Keyword(ident, span)
    Span span;      // Keyword
};
static inline bool rf_macro_arg_is_item(const RfMacroArg *a) { return a->kind == RF_MACRO_ARG_ITEM; }
Span rf_spanned_macro_arg(const RfMacroArg *x);
RfResult rf_rewrite_macro_arg(const RfCtx *ctx, const RfMacroArg *x, RfShape shape);
RfResult rf_rewrite_macro(const MacCall *mac, const RfCtx *ctx, RfShape shape, RfMacroPosition position, Span span);
RfResult rf_rewrite_macro_def(const RfCtx *ctx, RfShape shape, RfIndent indent, const Item *def, Span span);
/// convert_try_mac: `try!(e)` as an `e?` expression (allocated in rf_ctx_arena), or NULL.
const Expr *rf_convert_try_mac(const MacCall *mac, const RfCtx *ctx);
RfDelimiter rf_macro_style(const MacCall *mac, const RfCtx *ctx);
/// impl Rewrite for ast::Item (macros.rs: items inside macro arguments).
RfResult rf_rewrite_item(const RfCtx *ctx, const Item *x, RfShape shape);

// ===========================================================================
// visitor.rs, missed_spans.rs (rust_format_visitor.c, rust_format_missed_spans.c)

struct RfVisitor {
    const RfCtx *parent_context;
    ParseResult *pr;
    RfBuf buffer;
    uint32_t last_pos;
    RfIndent block_indent;
    const RfConfig *config;
    bool is_if_else_block;
    bool is_loop_block;
    const RfSnippetProvider *snippet_provider;
    size_t line_number;
    RfRangeVec *skipped_range;  // shared cell
    bool macro_rewrite_failure;
    RfFormatState *state;
    RfSkipContext skip_context;
    bool is_macro_def;
};

RfVisitor rf_visitor_from_context(const RfCtx *ctx);
RfVisitor rf_visitor_from_parse(ParseResult *pr, const RfConfig *config, const RfSnippetProvider *sp,
                                RfFormatState *state);
/// ~FmtVisitor: propagates macro_rewrite_failure to parent_context. Call it
/// where the C++ visitor went out of scope.
void rf_visitor_drop(RfVisitor *v);

static inline RfShape rf_visitor_shape(const RfVisitor *v) { return rf_shape_indented(v->block_indent, v->config); }
static inline RfOpt rf_visitor_opt_snippet(const RfVisitor *v, Span span) {
    return rf_sp_span_to_snippet(v->snippet_provider, span);
}
StrView rf_visitor_snippet(const RfVisitor *v, Span span);
RfCtx rf_visitor_get_context(const RfVisitor *v);

// visitor.rs
void rf_visitor_visit_block(RfVisitor *v, const Block *b, const AttrVec *inner_attrs, bool has_braces);
/// visit_fn for a fn item with a body.
void rf_visitor_visit_fn(RfVisitor *v, const Item *fn_item, Span s, const AttrVec *inner_attrs);
void rf_visitor_visit_item(RfVisitor *v, const Item *item);
void rf_visitor_visit_trait_item(RfVisitor *v, const Item *ti);
void rf_visitor_visit_impl_item(RfVisitor *v, const Item *ii);
void rf_visitor_visit_foreign_item(RfVisitor *v, const Item *fi);  // items.rs format_foreign_item
void rf_visitor_push_str(RfVisitor *v, StrView s);
void rf_visitor_push_rewrite(RfVisitor *v, Span span, RfOpt rewrite);
void rf_visitor_push_skipped_with_span(RfVisitor *v, const AttrVec *attrs, Span item_span, Span main_span);
/// true when the attributes say skip (the caller then pushes the item verbatim).
bool rf_visitor_visit_attrs(RfVisitor *v, const AttrVec *attrs, AttrStyle style);
void rf_visitor_skip_empty_lines(RfVisitor *v, uint32_t end_pos);
void rf_visitor_walk_mod_items(RfVisitor *v, const ItemPtrVec *items);
void rf_visitor_format_separate_mod(RfVisitor *v, const Crate *crate, uint32_t end_pos);  // the whole file

// missed_spans.rs
void rf_visitor_format_missing(RfVisitor *v, uint32_t end);
void rf_visitor_format_missing_with_indent(RfVisitor *v, uint32_t end);
void rf_visitor_format_missing_no_indent(RfVisitor *v, uint32_t end);

// ===========================================================================
// lib.rs / formatting.rs (rust_format.c), and the token self-check
// (rust_format_check.c).

/// format_snippet: format `snippet` as a whole file (a macro def body, a
/// code block); has == false when it cannot be parsed or formatted cleanly.
/// A panic inside is caught (the work budget panic is rethrown).
typedef struct RfFormattedSnippet {
    StrView snippet;  // in the session arena
    RfSizeVec non_formatted_ranges;
} RfFormattedSnippet;
RF_OPT_TYPE(RfOptFormattedSnippet, RfFormattedSnippet);
RfOptFormattedSnippet rf_format_snippet(StrView snippet, const RfConfig *config, bool is_macro_def,
                                        RfFormatState *state);
/// format_code_block: wraps `code_snippet` in `fn main() {` .. `}` and formats it.
RfOptFormattedSnippet rf_format_code_block(StrView code_snippet, const RfConfig *config, bool is_macro_def,
                                           RfFormatState *state);

/// CheckTokens: re-parses `out_text` and compares its comments and canonical
/// tokens with `in`'s. has == false when they match; otherwise `msg` (in the
/// session arena) and the input byte offset it is about (`pos`, 0 = none).
/// Called inside the session but outside any catch frame.
typedef struct RfCheckFailure {
    bool has;
    StrView msg;
    uint32_t pos;
} RfCheckFailure;
RfCheckFailure rf_check_tokens(const ParseResult *in, StrView out_text, Edition edition);

#endif  // MEP_RUST_FORMAT_INTERNAL_H
