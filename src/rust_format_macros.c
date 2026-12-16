// rust_format_macros.c -- rustfmt's macros.rs, plus parse/macros/mod.rs and
// parse/macros/lazy_static.rs (the macro-argument re-parsing it depends on).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// Not ported:
//  - MacroArgParser / MacroArgKind / ParsedMacroArg / wrap_macro_args /
//    delim_token_to_str / next_space / force_space_before / ident_like:
//    only reachable with format_macro_matchers = true (non-default).
//    format_macro_args returns the matcher's snippet verbatim by default.
//  - parse/macros/cfg_if.rs, cfg_match.rs: used only by modules.rs to find
//    out-of-line modules, never for formatting. asm.rs is dead code upstream.
#include <setjmp.h>
#include <string.h>

#include "rust_format_internal.h"
#include "rust_format_macro_core.h"
#include "rust_parse_internal.h"

_Static_assert((int)RF_DELIM_PARENTHESIS == RUST_MACRO_PAREN, "delimiter");
_Static_assert((int)RF_DELIM_BRACE == RUST_MACRO_BRACE, "delimiter");
_Static_assert((int)RF_DELIM_BRACKET == RUST_MACRO_BRACKET, "delimiter");
_Static_assert((int)RF_DELIM_INVISIBLE == RUST_MACRO_INVISIBLE, "delimiter");

// MacCall::span(): path.span.to(args.dspan.entire()).
static Span mac_span(const MacCall *mac) {
    Span s = delim_args_span(&mac->args);
    if (mac->path) s = span_to(mac->path->span, s);
    return s;
}

static RfResult macro_error(RfOpt o, RfMacroErrorKind kind, Span span) {
    if (o.has) return rf_ok(o.v);
    return rf_err(rf_error_macro_failure(kind, span));
}

// ===========================================================================
// parse/macros/mod.rs. rustfmt drives rustc's own Parser over the macro's
// tokens (build_stream_parser: Recovery::Forbidden); so does this port, with
// mep's rustc_parse port (rust_parse_internal.h). Cloning the parser for an
// attempt is a ParserState snapshot; `dcx().reset_err_count()` drops the
// diagnostics the attempt emitted.
//
// The C parser reports what the C++ parser threw (PErr / FatalAbort) through
// `failed` / `fatal` / `error`: every C++ catch site is a check of `failed`
// followed by catch_reset().

/// The C++ `catch (PErr) / catch (FatalAbort)`: the error is dropped.
static void catch_reset(Parser *p) {
    p->failed = false;
    p->fatal = false;
    memset(&p->error, 0, sizeof p->error);
}

/// rust_parse.c's parser_new (Parser::Parser), which is file-local there.
static void parser_init(Parser *p, ParseResult *file, uint32_t lo, uint32_t hi, const char *name) {
    *p = (Parser)INIT_Parser;
    p->file_ = file;
    p->src_ = file->source;
    p->toks_ = file->tokens.items;
    p->partner_ = file->partner.items;
    p->tok_lo_ = lo;
    p->tok_hi_ = hi;
    p->edition_ = file->edition;
    p->subparser_name_ = name;
    p->arena_ = &file->arena;
    p->max_depth_ = file->options.max_depth ? file->options.max_depth : 256;
    uint64_t n = hi >= lo ? hi - lo : 0;
    p->work_budget_ = file->options.work_budget ? file->options.work_budget : 64 * n + 1000000;
    p->st_.cursor.pos = lo;
    rp_bump(p);
    p->st_.cursor.bumps = 0;
    p->st_.prev_token = (Token)INIT_Token;
}

// build_parser / build_stream_parser
static void build_parser(Parser *p, const RfCtx *ctx, uint32_t tok_lo, uint32_t tok_hi) {
    ParseResult *pr = ctx->pr;
    if (tok_hi > pr->tokens.len - 1) tok_hi = (uint32_t)(pr->tokens.len - 1);
    parser_init(p, pr, tok_lo, tok_hi, "macro arguments");
    p->st_.recovery = Recovery_Forbidden;
}

static RustFormatMacroToken macro_token(const Token *token) {
    RustFormatMacroToken t = {(uint8_t)token->kind, (RustLexKeyword)token->kw, token->raw};
    return t;
}

static RfMacroArg *new_macro_arg(const RfCtx *ctx) {
    RfMacroArg *a = arena_calloc(rf_ctx_arena(ctx), 1, sizeof(RfMacroArg));
    a->kind = RF_MACRO_ARG_EXPR;
    return a;
}

// parse_macro_arg: try Expr, Ty, Pat, Item in order on a cloned parser; the
// first that parses without errors wins and the parser moves past it.
static RfMacroArg *parse_macro_arg(const RfCtx *ctx, Parser *parser) {
    static const uint8_t kinds[4] = {RUST_MACRO_NT_EXPR, RUST_MACRO_NT_TYPE, RUST_MACRO_NT_PATTERN,
                                     RUST_MACRO_NT_ITEM};
    Edition ed = parser->edition_;
    for (size_t k = 0; k < 4; k++) {
        uint8_t kind = kinds[k];
        ParserState snapshot = rp_create_snapshot_for_diagnostic(parser);
        size_t n_diags = parser->diags.len;
        if (!rust_format_macro_nt_start(kind, macro_token(&parser->st_.token), (RustLexEdition)ed)) continue;
        RfMacroArg *arg = new_macro_arg(ctx);
        bool none = false;
        switch (kind) {
        case RUST_MACRO_NT_EXPR:
            arg->kind = RF_MACRO_ARG_EXPR;
            arg->expr = rp_parse_expr(parser);
            break;
        case RUST_MACRO_NT_TYPE:
            arg->kind = RF_MACRO_ARG_TY;
            arg->ty = rp_parse_ty(parser);
            break;
        case RUST_MACRO_NT_PATTERN:
            arg->kind = RF_MACRO_ARG_PAT;
            arg->pat = rp_parse_pat_no_top_alt(parser, Expected_None, PatternLocation_None);
            break;
        default:
            arg->kind = RF_MACRO_ARG_ITEM;
            arg->item = rp_parse_item(parser, ForceCollect_No, AllowConstBlockItems_Yes);
            if (!parser->failed) none = arg->item == NULL;
            break;
        }
        if (parser->failed) {
            // catch (PErr / FatalAbort)
            catch_reset(parser);
            parser->diags.len = n_diags;
            rp_restore_snapshot(parser, snapshot);
        } else if (parser->diags.len > n_diags) {
            // has_errors(): reset_err_count, and the clone is dropped.
            parser->diags.len = n_diags;
            rp_restore_snapshot(parser, snapshot);
        } else {
            // Parsing succeeded. (`$then(x)?`: an Ok(None) item is None.)
            if (none) return NULL;
            return arg;
        }
    }
    return NULL;
}

typedef ARRAY(RfMacroArg *) MacroArgPtrVec;

typedef struct {
    bool vec_with_semi;
    bool trailing_comma;
    MacroArgPtrVec args;
} ParsedMacroArgs;

/// NULL also when the parser failed (the C++ threw out of here).
static RfMacroArg *check_keyword(const RfCtx *ctx, Parser *parser) {
    Tok next = rp_look_ahead_tok(parser, 1).kind;
    if ((next == RUST_TOK_Eof || next == RUST_TOK_Comma) &&
        rust_format_macro_reserved_ident(macro_token(&parser->st_.token), (RustLexEdition)parser->edition_)) {
        RfMacroArg *a = new_macro_arg(ctx);
        a->kind = RF_MACRO_ARG_KEYWORD;
        a->keyword.name = parser->st_.token.sym;
        rp_bump(parser);
        if (parser->failed) return NULL;
        a->span = parser->st_.prev_token.span;
        return a;
    }
    return NULL;
}

typedef struct {
    const RfCtx *rewrite;
    Parser *parser;
    ParsedMacroArgs parsed;
} ParseArgsEnv;

static uint8_t args_token(const void *data) { return (uint8_t)((const ParseArgsEnv *)data)->parser->st_.token.kind; }

static bool args_argument(void *data, bool allow_keyword, bool *item) {
    ParseArgsEnv *c = data;
    // A failed parser stands for the C++ exception unwinding out of the core:
    // stop it here (the result is discarded by parse_macro_args).
    if (c->parser->failed) return false;
    RfMacroArg *arg = allow_keyword ? check_keyword(c->rewrite, c->parser) : NULL;
    if (c->parser->failed) return false;
    if (!arg) arg = parse_macro_arg(c->rewrite, c->parser);
    if (!arg) return false;
    rf_push(&c->parsed.args, arg);
    *item = rf_macro_arg_is_item(arg);
    return true;
}

static void args_bump(void *data) {
    ParseArgsEnv *c = data;
    if (!c->parser->failed) rp_bump(c->parser);
}

static const RustFormatMacroArgOps ARGS_OPS = {args_token, args_argument, args_bump};

static bool parse_macro_args_inner(const RfCtx *ctx, Parser *parser, RfDelimiter style, bool forced_bracket,
                                   ParsedMacroArgs *out) {
    ParseArgsEnv state = {ctx, parser, {false, false, {NULL, 0, 0}}};
    RustFormatMacroArgs flags;
    if (!rust_format_macro_parse_args((uint8_t)style, forced_bracket, &ARGS_OPS, &state, &flags)) return false;
    state.parsed.vec_with_semi = flags.vec_semicolon;
    state.parsed.trailing_comma = flags.trailing_comma;
    *out = state.parsed;
    return true;
}

static bool parse_macro_args(const RfCtx *ctx, uint32_t tok_lo, uint32_t tok_hi, RfDelimiter style,
                             bool forced_bracket, ParsedMacroArgs *out) {
    Parser parser;
    build_parser(&parser, ctx, tok_lo, tok_hi);
    bool ok = parse_macro_args_inner(ctx, &parser, style, forced_bracket, out);
    if (parser.failed) return false;  // catch (PErr): the parser's work budget (bump)
    return ok;
}

/// parse/macros/mod.rs parse_expr: `parser.parse_expr().ok()`.
static Expr *parse_expr(const RfCtx *ctx, uint32_t tok_lo, uint32_t tok_hi) {
    Parser parser;
    build_parser(&parser, ctx, tok_lo, tok_hi);
    Expr *e = rp_parse_expr(&parser);
    if (parser.failed) return NULL;
    return e;
}

// ===========================================================================
// parse/macros/lazy_static.rs

typedef struct {
    Visibility vis;
    StrView id;
    Ty *ty;
    Expr *expr;
} LazyStaticElem;
typedef ARRAY(LazyStaticElem) LazyStaticElemVec;

/// parse_or!'s check after the parse: Ok but errors emitted, or Err: false.
static bool parse_or_check(Parser *parser, size_t n) {
    if (parser->failed) {
        catch_reset(parser);
        parser->diags.len = n;
        return false;
    }
    if (parser->diags.len > n) {
        parser->diags.len = n;
        return false;
    }
    return true;
}

/// false = None (also when the parser failed outside a parse_or!, which the
/// C++ caught in parse_lazy_static).
static bool parse_lazy_static_inner(Parser *parser, LazyStaticElemVec *out) {
    LazyStaticElemVec result = {NULL, 0, 0};
    while (parser->st_.token.kind != RUST_TOK_Eof) {
        // Parse a `lazy_static!` item.
        // FIXME: These `eat_*` calls should be converted to `parse_or` to avoid
        // silently formatting malformed lazy-statics.
        LazyStaticElem el;
        memset(&el, 0, sizeof el);
        el.vis = (Visibility)INIT_Visibility;
        size_t n = parser->diags.len;
        el.vis = rp_parse_visibility(parser, FollowedByType_No);
        if (!parse_or_check(parser, n)) return false;
        rp_eat_keyword(parser, KW(Static));
        if (parser->failed) return false;
        rp_eat_keyword(parser, KW(Ref));
        if (parser->failed) return false;
        n = parser->diags.len;
        Ident id = rp_parse_ident(parser);
        if (!parse_or_check(parser, n)) return false;
        el.id = rf_concat(id.raw ? SV_LIT("r#") : SV_LIT(""), id.name);  // Ident's Display
        rp_eat(parser, EXP(Colon));
        if (parser->failed) return false;
        n = parser->diags.len;
        el.ty = rp_parse_ty(parser);
        if (!parse_or_check(parser, n)) return false;
        rp_eat(parser, EXP(Eq));
        if (parser->failed) return false;
        n = parser->diags.len;
        el.expr = rp_parse_expr(parser);
        if (!parse_or_check(parser, n)) return false;
        rp_eat(parser, EXP(Semi));
        if (parser->failed) return false;
        rf_push(&result, el);
    }
    *out = result;
    return true;
}

static bool parse_lazy_static(const RfCtx *ctx, uint32_t tok_lo, uint32_t tok_hi, LazyStaticElemVec *out) {
    Parser parser;
    build_parser(&parser, ctx, tok_lo, tok_hi);
    return parse_lazy_static_inner(&parser, out);
}

// ===========================================================================
// macros.rs

/// Rewrite macro name without using pretty-printer if possible.
static StrView rewrite_macro_name(const RfCtx *ctx, const Path *path) {
    if (path->segments.len == 1) {
        // Avoid using pretty-printer in the common case.
        return rf_concat(rf_rewrite_ident(ctx, &path->segments.items[0].ident), SV_LIT("!"));
    }
    return rf_concat(rf_path_to_string(ctx, path), SV_LIT("!"));
}

// Use this on failing to format the macro call.
static RfResult return_macro_parse_failure_fallback(const RfCtx *ctx, RfIndent indent, RfMacroPosition position,
                                                    Span span) {
    // Mark this as a failure however we format it
    rf_ctx_mut(ctx)->macro_rewrite_failure = true;

    StrView source = rf_ctx_snippet(ctx, span);
    if (rust_format_macro_fallback_block(source)) {
        return macro_error(rf_trim_left_preserve_layout(source, indent, ctx->config), RF_MACRO_ERR_UNKNOWN, span);
    }

    RfRange range = {(size_t)rust_line_at(ctx->pr->lines, span.lo).line,
                     (size_t)rust_line_at(ctx->pr->lines, span.hi).line};
    rf_push(ctx->skipped_range, range);

    Str out = STR_INIT;
    rust_format_macro_verbatim(&out, source, position == RF_MACRO_POS_ITEM);
    return rf_ok(rf_take_str(&out));
}

static RfRwNodeVec to_items(const MacroArgPtrVec *args) {
    RfRwNodeVec v = {NULL, 0, 0};
    for (size_t i = 0; i < args->len; i++) rf_push(&v, rf_rw_macro_arg(args->items[i]));
    return v;
}

static RfResult handle_vec_semi(const RfCtx *ctx, RfShape shape, const MacroArgPtrVec *arg_vec, StrView macro_name,
                                RfDelimiter delim_token, Span span) {
    StrView left, right;
    switch (delim_token) {
    case RF_DELIM_PARENTHESIS:
        left = SV_LIT("(");
        right = SV_LIT(")");
        break;
    case RF_DELIM_BRACKET:
        left = SV_LIT("[");
        right = SV_LIT("]");
        break;
    default: rf_panic("unreachable: handle_vec_semi delimiter", span.lo);
    }

    // Should we return MaxWidthError, Or Macro failure
    RfOptShape mac_shape = rf_shape_offset_left(shape, macro_name.len);
    if (!mac_shape.has) return rf_err(rf_error_exceeds(shape.width, span));
    // 8 = `vec![]` + `; ` or `vec!()` + `; `
    size_t total_overhead = 8;
    RfShape nested_shape = rf_shape_block_indent(mac_shape.v, rf_config_tab_spaces(ctx->config));
    RfResult lhs = rf_rewrite_macro_arg(ctx, arg_vec->items[0], nested_shape);
    if (!lhs.ok) return lhs;
    RfResult rhs = rf_rewrite_macro_arg(ctx, arg_vec->items[1], nested_shape);
    if (!rhs.ok) return rhs;
    RfBuf b = RF_BUF_INIT;
    if (!rf_contains_char(lhs.v, '\n') && !rf_contains_char(rhs.v, '\n') &&
        lhs.v.len + rhs.v.len + total_overhead <= shape.width) {
        // macro_name(lhs; rhs) or macro_name[lhs; rhs]
        rf_buf_push(&b, macro_name);
        rf_buf_push(&b, left);
        rf_buf_push(&b, lhs.v);
        rf_buf_push(&b, SV_LIT("; "));
        rf_buf_push(&b, rhs.v);
        rf_buf_push(&b, right);
        return rf_ok(rf_buf_view(&b));
    }
    // macro_name(\nlhs;\nrhs\n) or macro_name[\nlhs;\nrhs\n]
    rf_buf_push(&b, macro_name);
    rf_buf_push(&b, left);
    rf_buf_push(&b, rf_indent_to_string_with_newline(nested_shape.indent, ctx->config));
    rf_buf_push(&b, lhs.v);
    rf_buf_push(&b, SV_LIT(";"));
    rf_buf_push(&b, rf_indent_to_string_with_newline(nested_shape.indent, ctx->config));
    rf_buf_push(&b, rhs.v);
    rf_buf_push(&b, rf_indent_to_string_with_newline(shape.indent, ctx->config));
    rf_buf_push(&b, right);
    return rf_ok(rf_buf_view(&b));
}

/// Format `lazy_static!` and `lazy_static::lazy_static!`
/// from <https://crates.io/crates/lazy_static>.
static RfResult format_lazy_static(const RfCtx *ctx, RfShape shape, uint32_t tok_lo, uint32_t tok_hi, Span span,
                                   StrView macro_name) {
    RfBuf result = RF_BUF_INIT;
    rf_buf_reserve(&result, 1024);
    RfShape nested_shape =
        rf_shape_with_max_width(rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config)), ctx->config);

    rf_buf_push(&result, macro_name);
    rf_buf_push(&result, SV_LIT(" {"));
    rf_buf_push(&result, rf_indent_to_string_with_newline(nested_shape.indent, ctx->config));

    LazyStaticElemVec parsed_elems;
    if (!parse_lazy_static(ctx, tok_lo, tok_hi, &parsed_elems))
        return rf_err(rf_error_macro_failure(RF_MACRO_ERR_PARSE_FAILURE, span));
    size_t last = parsed_elems.len - 1;
    for (size_t i = 0; i < parsed_elems.len; i++) {
        const LazyStaticElem *el = &parsed_elems.items[i];
        // Rewrite as a static item.
        StrView vis = rf_format_visibility(ctx, &el->vis);
        RfResult ty = rf_rewrite_ty(ctx, el->ty, nested_shape);
        if (!ty.ok) return ty;
        StrView stmt = rf_fmt(RF_SV_FMT "static ref " RF_SV_FMT ": " RF_SV_FMT " =", RF_SV_ARG(vis), RF_SV_ARG(el->id),
                              RF_SV_ARG(ty.v));
        RfOptShape rhs_shape = rf_shape_sub_width(nested_shape, 1);
        if (!rhs_shape.has) return rf_err(rf_error_exceeds(nested_shape.width, el->expr->span));
        RfRwNode node = rf_rw_expr(el->expr);
        RfRhsAssignKind kind = rf_rhs_of_expr(el->expr);
        RfResult rhs = rf_rewrite_assign_rhs(ctx, stmt, &node, &kind, rhs_shape.v);
        if (!rhs.ok) return rhs;
        rf_buf_push(&result, rhs.v);
        rf_buf_push_char(&result, ';');
        if (i != last) rf_buf_push(&result, rf_indent_to_string_with_newline(nested_shape.indent, ctx->config));
    }

    rf_buf_push(&result, rf_indent_to_string_with_newline(shape.indent, ctx->config));
    rf_buf_push_char(&result, '}');
    return rf_ok(rf_buf_view(&result));
}

static bool style_to_delims(RfDelimiter s, StrView *open, StrView *close) {
    switch (s) {
    case RF_DELIM_PARENTHESIS:
        *open = SV_LIT("(");
        *close = SV_LIT(")");
        return true;
    case RF_DELIM_BRACKET:
        *open = SV_LIT("[");
        *close = SV_LIT("]");
        return true;
    case RF_DELIM_BRACE:
        *open = SV_LIT(" {");
        *close = SV_LIT("}");
        return true;
    default: return false;
    }
}

static RfResult rewrite_macro_with_items(const RfCtx *ctx, const MacroArgPtrVec *items, StrView macro_name,
                                         RfShape shape, RfDelimiter style, RfDelimiter original_style,
                                         RfMacroPosition position, Span span) {
    StrView opener = SV_LIT(""), closer = SV_LIT("");
    if (!style_to_delims(style, &opener, &closer)) return rf_err_unknown();
    StrView original_opener = SV_LIT(""), original_closer = SV_LIT("");
    if (!style_to_delims(original_style, &original_opener, &original_closer)) return rf_err_unknown();
    StrView trailing_semicolon =
        ((style == RF_DELIM_PARENTHESIS || style == RF_DELIM_BRACKET) && position == RF_MACRO_POS_ITEM)
            ? SV_LIT(";")
            : SV_LIT("");

    RfVisitor visitor = rf_visitor_from_context(ctx);
    visitor.block_indent = rf_indent_block_indent(shape.indent, ctx->config);

    // The current opener may be different from the original opener. This can happen
    // if our macro is a forced bracket macro originally written with non-bracket
    // delimiters. We need to use the original opener to locate the span after it.
    visitor.last_pos = rf_sp_span_after(ctx->snippet_provider, span, rf_trim(original_opener));
    for (size_t i = 0; i < items->len; i++) {
        const RfMacroArg *item = items->items[i];
        if (item->kind != RF_MACRO_ARG_ITEM) {
            rf_visitor_drop(&visitor);
            return rf_err_unknown();
        }
        rf_visitor_visit_item(&visitor, item->item);
    }

    RfBuf result = RF_BUF_INIT;
    rf_buf_reserve(&result, 256);
    rf_buf_push(&result, macro_name);
    rf_buf_push(&result, opener);
    rf_buf_push(&result, rf_indent_to_string_with_newline(visitor.block_indent, ctx->config));
    rf_buf_push(&result, rf_trim(rf_buf_view(&visitor.buffer)));
    rf_buf_push(&result, rf_indent_to_string_with_newline(shape.indent, ctx->config));
    rf_buf_push(&result, closer);
    rf_buf_push(&result, trailing_semicolon);
    rf_visitor_drop(&visitor);
    return rf_ok(rf_buf_view(&result));
}

static RfResult rewrite_macro_inner(const MacCall *mac, const RfCtx *ctx, RfShape shape, RfMacroPosition position,
                                    bool is_nested_macro) {
    // non-default config: use_try_shorthand (convert_try_mac + rewrite as `e?`)

    Span mspan = mac_span(mac);
    RfDelimiter original_style = rf_macro_style(mac, ctx);

    StrView macro_name = rewrite_macro_name(ctx, mac->path);
    bool is_forced_bracket = rust_format_macro_force_brackets(macro_name);
    RfDelimiter style = (is_forced_bracket && !is_nested_macro) ? RF_DELIM_BRACKET : original_style;

    uint32_t ts_lo = mac->args.tok_lo;
    uint32_t ts_hi = mac->args.tok_hi;
    bool has_comment = rf_contains_comment(rf_ctx_snippet(ctx, mspan));
    if (ts_lo >= ts_hi && !has_comment) {
        Str out = STR_INIT;
        if (!rust_format_macro_empty(&out, macro_name, (uint8_t)style, position == RF_MACRO_POS_ITEM)) {
            str_free(&out);
            rf_panic("unreachable: macro delimiter", mspan.lo);
        }
        return rf_ok(rf_take_str(&out));
    }
    // Format well-known macros which cannot be parsed as a valid AST.
    // (style_edition 2027 also accepts `lazy_static::lazy_static!`: never taken.)
    if (sv_eq_cstr(macro_name, "lazy_static!") && !has_comment) {
        RfResult rw = format_lazy_static(ctx, shape, ts_lo, ts_hi, mspan, macro_name);
        if (rw.ok) return rw;
        RfRewriteError err = rw.err;
        // We will move on to parsing macro args just like other macros
        // if we could not parse lazy_static! with known syntax
        if (!(err.kind == RF_ERR_MACRO_FAILURE && err.macro_kind == RF_MACRO_ERR_PARSE_FAILURE)) {
            // If formatting fails even though parsing succeeds, return the err early
            return rw;
        }
    }

    ParsedMacroArgs parsed;
    if (!parse_macro_args(ctx, ts_lo, ts_hi, style, is_forced_bracket, &parsed))
        return return_macro_parse_failure_fallback(ctx, shape.indent, position, mspan);
    const MacroArgPtrVec *arg_vec = &parsed.args;
    bool vec_with_semi = parsed.vec_with_semi;
    bool trailing_comma = parsed.trailing_comma;

    if (arg_vec->len != 0) {
        bool all_items = true;
        for (size_t i = 0; i < arg_vec->len; i++)
            if (!rf_macro_arg_is_item(arg_vec->items[i])) all_items = false;
        if (all_items)
            return rewrite_macro_with_items(ctx, arg_vec, macro_name, shape, style, original_style, position, mspan);
    }

    switch (style) {
    case RF_DELIM_PARENTHESIS: {
        // Handle special case: `vec!(expr; expr)`
        if (vec_with_semi) return handle_vec_semi(ctx, shape, arg_vec, macro_name, style, mspan);
        // Format macro invocation as function call, preserve the trailing
        // comma because not all macros support them.
        RfRwNodeVec items = to_items(arg_vec);
        RfOptSeparatorTactic force = {true, trailing_comma ? RF_SEP_TACTIC_ALWAYS : RF_SEP_TACTIC_NEVER};
        RfResult rw = rf_rewrite_with_parens(ctx, macro_name, &items, shape, mspan,
                                             rf_config_fn_call_width(ctx->config), force);
        if (!rw.ok) return rw;
        if (position == RF_MACRO_POS_ITEM) return rf_ok(rf_concat(rw.v, SV_LIT(";")));
        return rw;
    }
    case RF_DELIM_BRACKET: {
        // Handle special case: `vec![expr; expr]`
        if (vec_with_semi) return handle_vec_semi(ctx, shape, arg_vec, macro_name, style, mspan);
        // If we are rewriting `vec!` macro or other special macros,
        // then we can rewrite this as a usual array literal.
        // Otherwise, we must preserve the original existence of trailing comma.
        RfOptSeparatorTactic force_trailing_comma = {true,
                                                     trailing_comma ? RF_SEP_TACTIC_ALWAYS : RF_SEP_TACTIC_NEVER};
        if (is_forced_bracket && !is_nested_macro) {
            rf_ctx_leave_macro(ctx);
            if (rf_ctx_use_block_indent(ctx)) force_trailing_comma.v = RF_SEP_TACTIC_VERTICAL;
        }
        RfRwNodeVec items = to_items(arg_vec);
        RfOptDelimiter delim = {true, original_style};
        RfResult rewrite = rf_rewrite_array(macro_name, &items, mspan, ctx, shape, force_trailing_comma, delim);
        if (!rewrite.ok) return rewrite;
        StrView comma = position == RF_MACRO_POS_ITEM ? SV_LIT(";") : SV_LIT("");
        return rf_ok(rf_concat(rewrite.v, comma));
    }
    case RF_DELIM_BRACE: {
        // For macro invocations with braces, always put a space between
        // the `macro_name!` and `{ /* macro_body */ }` but skip modifying
        // anything in between the braces (for now).
        StrView body = rust_format_macro_brace_body(rf_ctx_snippet(ctx, mspan));
        StrView snippet = body.ptr ? body : sv_make("", 0);
        RfOpt macro_body = rf_trim_left_preserve_layout(snippet, shape.indent, ctx->config);
        Str out = STR_INIT;
        rust_format_macro_spell_brace(&out, macro_name, macro_body.has ? macro_body.v : body);
        return rf_ok(rf_take_str(&out));
    }
    default: rf_panic("unreachable: macro style", mspan.lo);
    }
}

static RfResult rewrite_empty_macro_def_body(const RfCtx *ctx, Span span, RfShape shape) {
    // Create an empty, dummy `ast::Block` representing an empty macro body
    Block *block = arena_calloc(rf_ctx_arena(ctx), 1, sizeof(Block));
    block->rules = BlockCheckMode_Default;
    block->span = span;
    return rf_rewrite_block(ctx, block, shape);
}

/// One entry of the C++ std::map<std::string, std::string> (sorted by `original`).
typedef struct {
    StrView original;
    StrView masked;
} MacroSubst;
typedef ARRAY(MacroSubst) MacroSubstVec;

static void register_subst(void *data, StrView old, StrView masked) {
    MacroSubstVec *replacements = data;
    StrView key = rf_keep(old);
    StrView value = rf_keep(masked);
    size_t lo = 0, hi = replacements->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(replacements->items[mid].original, key) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < replacements->len && sv_cmp(replacements->items[lo].original, key) == 0) {
        replacements->items[lo].masked = value;  // replacements[old] = masked
        return;
    }
    MacroSubst entry = {key, value};
    rf_push(replacements, entry);
    memmove(&replacements->items[lo + 1], &replacements->items[lo],
            (replacements->len - 1 - lo) * sizeof(MacroSubst));
    replacements->items[lo] = entry;
}

// Reparse macro bodies with temporary identifiers for metavariables.
// false = None.
static bool replace_names(StrView input, StrView *text_out, MacroSubstVec *substs_out) {
    MacroSubstVec substs = {NULL, 0, 0};
    Str out = STR_INIT;
    uint8_t status = rust_format_macro_mask(&out, input, register_subst, &substs);
    StrView text = rf_take_str(&out);
    switch (status) {
    case RUST_SCAN_DONE:
        *text_out = text;
        *substs_out = substs;
        return true;
    case RUST_MACRO_MASK_REPEAT: return false;
    case RUST_SCAN_BAD_DEPTH: rf_panic("comment.rs: CharClasses BlockComment(0)", 0);
    case RUST_SCAN_BAD_OPEN: rf_panic("comment.rs: CharClasses BlockCommentOpening", 0);
    default: rf_panic("comment.rs: CharClasses BlockCommentClosing", 0);
    }
}

// A token tree of a macro body (rustc's TokenTree): one token, or a
// delimited group [open, close]. `fat_arrow` is the synthetic `=>` rustc puts
// between `macro m(..)`'s params and body.
typedef struct {
    Span span;
    RfDelimiter args_paren_kind;
    Span args;  // the matcher token tree's entire span (span_for_token_stream)
    Span body;
    Span whole_body;
} MacroBranch;
typedef ARRAY(MacroBranch) MacroBranchVec;
typedef ARRAY(RustFormatMacroTree) MacroTreeVec;

typedef struct {
    const ParseResult *parse;
    MacroTreeVec trees;
} TreesEnv;

static RustFormatMacroDefToken tree_token_at(const void *data, uint32_t index) {
    const ParseResult *parsed = ((const TreesEnv *)data)->parse;
    const Token *token = &parsed->tokens.items[index];
    RustFormatMacroDefToken t = {{token->span.lo, token->span.hi}, parsed->partner.items[index],
                                 (uint8_t)token->kind};
    return t;
}

static void tree_emit(void *data, RustFormatMacroTree tree) { rf_push(&((TreesEnv *)data)->trees, tree); }

static Span branch_span(RustFormatMacroSpan range) {
    Span s = {range.lo, range.hi};
    return s;
}

static void branch_emit(void *data, RustFormatMacroBranch branch) {
    MacroBranch b = {branch_span(branch.span), (RfDelimiter)branch.delimiter, branch_span(branch.args),
                     branch_span(branch.body), branch_span(branch.whole_body)};
    rf_push((MacroBranchVec *)data, b);
}

static bool parse_macro_branches(const ParseResult *pr, const Item *def, MacroBranchVec *out) {
    TreesEnv state = {pr, {NULL, 0, 0}};
    const DelimArgs *body = &def->macro_body;
    rust_format_macro_trees(body->tok_lo, body->tok_hi, pr->tokens.len, !def->macro_rules && span_is_empty(body->open),
                            tree_token_at, tree_emit, &state);

    MacroBranchVec branches = {NULL, 0, 0};
    bool valid = rust_format_macro_branches(state.trees.items, state.trees.len, branch_emit, &branches);
    if (!valid) return false;
    *out = branches;
    return true;
}

// format_macro_args with format_macro_matchers = false (the default): the
// matcher as written. (The MacroArgParser path is non-default config.)
static RfResult format_macro_args(const RfCtx *ctx, Span args_span, RfShape shape) {
    (void)shape;
    // non-default config: format_macro_matchers
    return rf_ok(rf_ctx_snippet(ctx, args_span));
}

static RfResult macro_branch_rewrite(const MacroBranch *br, const RfCtx *ctx, RfShape shape,
                                     bool multi_branch_style) {
    // Only attempt to format function-like macros.
    if (br->args_paren_kind != RF_DELIM_PARENTHESIS) {
        // FIXME(#1539): implement for non-sugared macros.
        return rf_err(rf_error_macro_failure(RF_MACRO_ERR_UNKNOWN, br->span));
    }

    StrView old_body = rf_trim(rf_ctx_snippet(ctx, br->body));
    bool has_block_body = rf_starts_with(old_body, SV_LIT("{"));
    size_t prefix_width = 5;  // 5 = " => {"
    if (rf_config_style_edition(ctx->config) >= RF_STYLE_2024) {
        if (has_block_body) prefix_width = 6;  // 6 = " => {{"
    }
    RfOptShape args_shape = rf_shape_sub_width(shape, prefix_width);
    if (!args_shape.has) return rf_err(rf_error_exceeds(shape.width, br->span));
    RfResult args = format_macro_args(ctx, br->args, args_shape.v);
    if (!args.ok) return args;
    // The macro body is the most interesting part. It might end up as various
    // AST nodes, but also has special variables (e.g, `$foo`) which can't be
    // parsed as regular Rust code (and note that these can be escaped using
    // `$$`). We'll try and format like an AST node, but we'll substitute
    // variables for new names with the same length first.
    StrView body_str;
    MacroSubstVec substs;
    if (!replace_names(old_body, &body_str, &substs))
        return rf_err(rf_error_macro_failure(RF_MACRO_ERR_REPLACE_MACRO_VARIABLE, br->span));

    RfConfig config = *ctx->config;
    // config.set().show_parse_errors(false): mep's format_snippet reports nothing.

    RfIndent body_indent = has_block_body ? shape.indent : rf_indent_block_indent(shape.indent, &config);
    size_t new_width = rf_config_max_width(&config) - rf_indent_width(body_indent);
    config.max_width_ = new_width;

    // First try to format as items, then as statements.
    RfOptFormattedSnippet new_body_snippet = rf_format_snippet(body_str, &config, true, ctx->state);
    if (!new_body_snippet.has) {
        size_t new_width2 = new_width + rf_config_tab_spaces(&config);
        config.max_width_ = new_width2;
        new_body_snippet = rf_format_code_block(body_str, &config, true, ctx->state);
        if (!new_body_snippet.has) return rf_err(rf_error_macro_failure(RF_MACRO_ERR_UNKNOWN, br->span));
    }

    if (!rf_filtered_str_fits(new_body_snippet.v.snippet, rf_config_max_width(&config), shape))
        return rf_err(rf_error_exceeds(shape.width, br->span));

    StrView indent_str = rf_indent_to_string(body_indent, &config);
    const RfSizeVec *skipped = &new_body_snippet.v.non_formatted_ranges;
    Str restored = STR_INIT;
    uint8_t status = rust_format_macro_indent_body(&restored, new_body_snippet.v.snippet, indent_str, skipped->items,
                                                   skipped->len, rf_config_format_strings(&config),
                                                   rf_config_style_edition(&config) >= RF_STYLE_2024);
    if (status != RUST_SCAN_DONE) {
        str_free(&restored);
        return rf_err(rf_error_macro_failure(RF_MACRO_ERR_UNKNOWN, br->span));
    }
    // Restore metavariables in the same ordered sequence used for collision checks.
    for (size_t i = 0; i < substs.len; i++) {
        if (!rust_format_macro_unmask(&restored, old_body, substs.items[i].original, substs.items[i].masked)) {
            str_free(&restored);
            return rf_err(rf_error_macro_failure(RF_MACRO_ERR_REPLACE_MACRO_VARIABLE, br->span));
        }
    }
    StrView outer = rf_indent_to_string(shape.indent, &config);
    Str result = STR_INIT;
    rust_format_macro_spell_branch(&result, args.v, str_view(&restored), outer, multi_branch_style, has_block_body);
    str_free(&restored);
    return rf_ok(rf_take_str(&result));
}

// ===========================================================================
// Exported.

Span rf_spanned_macro_arg(const RfMacroArg *x) {
    switch (x->kind) {
    case RF_MACRO_ARG_EXPR: return rf_spanned_expr(x->expr);
    case RF_MACRO_ARG_TY: return rf_spanned_ty(x->ty);
    case RF_MACRO_ARG_PAT: return rf_spanned_pat(x->pat);
    case RF_MACRO_ARG_ITEM: return rf_spanned_item(x->item);
    case RF_MACRO_ARG_KEYWORD: return x->span;
    }
    Span none = {0, 0};
    return none;
}

// impl Rewrite for ast::Item
RfResult rf_rewrite_item(const RfCtx *ctx, const Item *x, RfShape shape) {
    RfVisitor visitor = rf_visitor_from_context(ctx);
    visitor.block_indent = shape.indent;
    visitor.last_pos = rf_spanned_item(x).lo;
    rf_visitor_visit_item(&visitor, x);
    StrView buffer = rf_buf_view(&visitor.buffer);
    rf_visitor_drop(&visitor);
    return rf_ok(buffer);
}

// impl Rewrite for MacroArg
RfResult rf_rewrite_macro_arg(const RfCtx *ctx, const RfMacroArg *x, RfShape shape) {
    switch (x->kind) {
    case RF_MACRO_ARG_EXPR: return rf_rewrite_expr(ctx, x->expr, shape);
    case RF_MACRO_ARG_TY: return rf_rewrite_ty(ctx, x->ty, shape);
    case RF_MACRO_ARG_PAT: return rf_rewrite_pat(ctx, x->pat, shape);
    case RF_MACRO_ARG_ITEM: return rf_rewrite_item(ctx, x->item, shape);
    case RF_MACRO_ARG_KEYWORD: return rf_ok(x->keyword.name);
    }
    return rf_err_unknown();
}

// `span` is the enclosing node's span; rustfmt uses mac.span() (the path to
// the closing delimiter), which is what is used here.
RfResult rf_rewrite_macro(const MacCall *mac, const RfCtx *ctx, RfShape shape, RfMacroPosition position, Span span) {
    (void)span;
    bool should_skip = rf_skip_names_skip(&ctx->skip_context.macros, rf_ctx_snippet(ctx, mac->path->span));
    if (should_skip) return rf_err(rf_error_skip());

    RfFormatState *st = ctx->state;
    rf_depth_enter(st);                          // DepthGuard g(*ctx.state)
    const bool is_nested = rf_ctx_enter_macro(ctx);  // InsideMacroGuard guard(ctx)
    // What the C++ destructors restored while unwinding to the catch below
    // (all assigned before the setjmp and never changed after it).
    const uint32_t saved_depth = st->depth;
    const bool saved_use_block = ctx->use_block;
    const bool saved_is_if_else_block = ctx->is_if_else_block;
    const bool saved_is_loop_block = ctx->is_loop_block;
    const bool saved_force_one_line_chain = ctx->force_one_line_chain;

    RfCatch c;
    rf_catch_enter(&c);
    if (setjmp(c.jb)) {
        RfCtx *m = rf_ctx_mut(ctx);
        st->depth = saved_depth;
        m->use_block = saved_use_block;
        m->is_if_else_block = saved_is_if_else_block;
        m->is_loop_block = saved_is_loop_block;
        m->force_one_line_chain = saved_force_one_line_chain;
        // The depth cap and the work budget are mep's own limits: let them through.
        const char *what = rf_panic_message();
        if (strcmp(what, RF_PANIC_TOO_DEEP) == 0 || strcmp(what, RF_PANIC_WORK_BUDGET) == 0) {
            rf_ctx_restore_macro(ctx, is_nested);
            rf_depth_leave(st);
            rf_repanic();
        }
        // catch_unwind: a panic inside the macro rewrite.
        m->macro_rewrite_failure = true;
        rf_ctx_restore_macro(ctx, is_nested);
        rf_depth_leave(st);
        return rf_err(rf_error_macro_failure(RF_MACRO_ERR_UNKNOWN, mac_span(mac)));
    }
    RfResult rw = rewrite_macro_inner(mac, ctx, shape, position, is_nested);
    if (!rw.ok) rf_ctx_mut(ctx)->macro_rewrite_failure = true;
    rf_catch_leave(&c);
    rf_ctx_restore_macro(ctx, is_nested);
    rf_depth_leave(st);
    return rw;
}

typedef struct {
    StrView visibility;
    StrView name;
    RfShape arm_shape;
    RfIndent indent;
    bool macro_rules;
    bool multi_branch_style;
} SpellEnv;

static RfResult spell_definition(const RfCtx *ctx, const SpellEnv *e, StrView body, bool empty) {
    StrView inner = rf_indent_to_string_with_newline(e->arm_shape.indent, ctx->config);
    StrView outer = rf_indent_to_string_with_newline(e->indent, ctx->config);
    Str out = STR_INIT;
    rust_format_macro_spell_definition(&out, e->visibility, e->name, body, inner, outer, e->macro_rules, empty,
                                       e->multi_branch_style);
    return rf_ok(rf_take_str(&out));
}

typedef struct {
    const RfCtx *ctx;
    const MacroBranchVec *branches;
    RfShape arm_shape;
    bool multi_branch_style;
} BranchesEnv;

static uint32_t branch_lo(void *env, size_t i) { return ((BranchesEnv *)env)->branches->items[i].span.lo; }
static uint32_t branch_hi(void *env, size_t i) { return ((BranchesEnv *)env)->branches->items[i].span.hi; }
static RfResult branch_item(void *env, size_t i) {
    BranchesEnv *e = env;
    const MacroBranch *br = &e->branches->items[i];
    RfResult v = macro_branch_rewrite(br, e->ctx, e->arm_shape, e->multi_branch_style);
    if (v.ok) return v;
    // if the rewrite returned None because a macro could not be rewritten, then return the
    // original body
    if (e->ctx->macro_rewrite_failure) return rf_ok(rf_trim(rf_ctx_snippet(e->ctx, br->body)));
    return v;
}

RfResult rf_rewrite_macro_def(const RfCtx *ctx, RfShape shape, RfIndent indent, const Item *def, Span span) {
    RfResult snippet = rf_ok(rf_remove_trailing_white_spaces(rf_ctx_snippet(ctx, span)));
    if (rf_ends_with(snippet.v, SV_LIT(";"))) return snippet;

    MacroBranchVec branches;
    if (!parse_macro_branches(ctx->pr, def, &branches)) return snippet;

    SpellEnv spell;
    spell.visibility = def->macro_rules ? SV_LIT("") : rf_format_visibility(ctx, &def->vis);
    spell.name = rf_rewrite_ident(ctx, &def->ident);
    spell.multi_branch_style = def->macro_rules || branches.len != 1;
    spell.arm_shape = spell.multi_branch_style
                          ? rf_shape_with_max_width(rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config)),
                                                    ctx->config)
                          : shape;
    spell.indent = indent;
    spell.macro_rules = def->macro_rules;

    if (branches.len == 0) {
        uint32_t lo = rf_sp_span_before(ctx->snippet_provider, span, SV_LIT("{"));
        RfResult body = rewrite_empty_macro_def_body(ctx, span_with_lo(span, lo), shape);
        if (!body.ok) return body;
        return spell_definition(ctx, &spell, body.v, true);
    }

    BranchesEnv env = {ctx, &branches, spell.arm_shape, spell.multi_branch_style};
    RfListItemVec branch_items =
        rf_itemize_list(ctx->snippet_provider, branches.len, SV_LIT("}"), SV_LIT(";"), branch_lo, branch_hi,
                        branch_item, &env, rf_sp_span_after(ctx->snippet_provider, span, SV_LIT("{")), span.hi, false);

    RfListFormatting fmt = rf_list_formatting_new(spell.arm_shape, ctx->config);
    fmt.separator = def->macro_rules ? SV_LIT(";") : SV_LIT("");
    fmt.trailing_separator = RF_SEP_TACTIC_ALWAYS;
    fmt.preserve_newline = true;

    RfResult list = rf_write_list(&branch_items, &fmt);
    if (!list.ok) return snippet;
    return spell_definition(ctx, &spell, list.v, false);
}

/// Tries to convert a macro use into a short hand try expression. Returns null
/// when the macro is not an instance of `try!` (or parsing the inner expression
/// failed).
const Expr *rf_convert_try_mac(const MacCall *mac, const RfCtx *ctx) {
    StrView path = rf_path_to_string(ctx, mac->path);
    if (sv_eq_cstr(path, "try") || sv_eq_cstr(path, "r#try")) {
        Expr *inner = parse_expr(ctx, mac->args.tok_lo, mac->args.tok_hi);
        if (!inner) return NULL;
        Expr *e = arena_calloc(rf_ctx_arena(ctx), 1, sizeof(Expr));
        *e = (Expr)INIT_Expr;
        e->kind = RUST_AST_EXPR_Try;
        e->lhs = inner;
        e->span = mac_span(mac);  // incorrect span, but shouldn't matter too much
        return e;
    }
    return NULL;
}

RfDelimiter rf_macro_style(const MacCall *mac, const RfCtx *ctx) {
    StrView snippet = rf_ctx_snippet(ctx, mac_span(mac));
    RfOptSize paren = rf_find_uncommented(snippet, SV_LIT("("));
    RfOptSize bracket = rf_find_uncommented(snippet, SV_LIT("["));
    RfOptSize brace = rf_find_uncommented(snippet, SV_LIT("{"));
    size_t paren_pos = paren.has ? paren.v : SIZE_MAX;
    size_t bracket_pos = bracket.has ? bracket.v : SIZE_MAX;
    size_t brace_pos = brace.has ? brace.v : SIZE_MAX;

    return (RfDelimiter)rust_format_macro_delimiter(paren_pos, bracket_pos, brace_pos);
}
