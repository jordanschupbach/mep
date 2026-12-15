// rust_format_macros.cpp -- rustfmt's macros.rs, plus parse/macros/mod.rs and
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
#include "rust_format_internal.h"
#include "rust_format_macro_core.h"

#include <map>
#include <memory>

#include "rust_parse_internal.h"

namespace rustfmt {

namespace {

using rust::Tok;
using rust::Token;

StrView macro_text(std::string_view text) { return sv_make(text.data(), text.size()); }

std::string take_macro_text(Str& out) {
    std::string result(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return result;
}

static_assert(static_cast<uint8_t>(Delimiter::Parenthesis) == RUST_MACRO_PAREN);
static_assert(static_cast<uint8_t>(Delimiter::Brace) == RUST_MACRO_BRACE);
static_assert(static_cast<uint8_t>(Delimiter::Bracket) == RUST_MACRO_BRACKET);
static_assert(static_cast<uint8_t>(Delimiter::Invisible) == RUST_MACRO_INVISIBLE);

// MacCall::span(): path.span.to(args.dspan.entire()).
Span mac_span(const rust::MacCall* mac) {
    Span s = mac->args.span();
    if (mac->path) s = mac->path->span.to(s);
    return s;
}

RewriteResult macro_error(Opt o, MacroErrorKind kind, Span span) {
    if (o) return RewriteResult(std::move(*o));
    return Err(RewriteError::macro_failure(kind, span));
}

// ===========================================================================
// parse/macros/mod.rs. rustfmt drives rustc's own Parser over the macro's
// tokens (build_stream_parser: Recovery::Forbidden); so does this port, with
// mep's rustc_parse port (rust_parse_internal.h). Cloning the parser for an
// attempt is a ParserState snapshot; `dcx().reset_err_count()` drops the
// diagnostics the attempt emitted.

using RParser = rust::detail::Parser;

// build_parser / build_stream_parser
std::unique_ptr<RParser> build_parser(const RewriteContext& ctx, uint32_t tok_lo, uint32_t tok_hi) {
    rust::ParseResult& pr = *ctx.pr;
    if (tok_hi > pr.tokens.size() - 1) tok_hi = static_cast<uint32_t>(pr.tokens.size() - 1);
    auto p = std::make_unique<RParser>(pr, tok_lo, tok_hi, "macro arguments");
    p->st_.recovery = rust::detail::Recovery::Forbidden;
    return p;
}

RustFormatMacroToken macro_token(const Token& token) {
    return {static_cast<uint8_t>(token.kind), static_cast<RustLexKeyword>(token.kw), token.raw};
}

enum class NtKind : uint8_t {
    Expr = RUST_MACRO_NT_EXPR, Ty = RUST_MACRO_NT_TYPE, Pat = RUST_MACRO_NT_PATTERN, Item = RUST_MACRO_NT_ITEM,
};

// parse_macro_arg: try Expr, Ty, Pat, Item in order on a cloned parser; the
// first that parses without errors wins and the parser moves past it.
MacroArg* parse_macro_arg(const RewriteContext& ctx, RParser& parser) {
    rust::Edition ed = parser.edition_;
    for (NtKind kind : {NtKind::Expr, NtKind::Ty, NtKind::Pat, NtKind::Item}) {
        rust::detail::ParserState snapshot = parser.create_snapshot_for_diagnostic();
        size_t n_diags = parser.diags.size();
        if (!rust_format_macro_nt_start(static_cast<uint8_t>(kind), macro_token(parser.token),
                                        static_cast<RustLexEdition>(ed))) continue;
        MacroArg* arg = ctx.arena().make<MacroArg>();
        bool none = false;
        try {
            switch (kind) {
            case NtKind::Expr:
                arg->kind = MacroArg::Expr;
                arg->expr = parser.parse_expr();
                break;
            case NtKind::Ty:
                arg->kind = MacroArg::Ty;
                arg->ty = parser.parse_ty();
                break;
            case NtKind::Pat:
                arg->kind = MacroArg::Pat;
                arg->pat = parser.parse_pat_no_top_alt(rust::detail::Expected::None,
                                                       rust::detail::PatternLocation::None);
                break;
            case NtKind::Item:
                arg->kind = MacroArg::Item;
                arg->item = parser.parse_item(rust::detail::ForceCollect::No, rust::detail::AllowConstBlockItems::Yes);
                none = arg->item == nullptr;
                break;
            }
            if (parser.diags.size() > n_diags) {
                // has_errors(): reset_err_count, and the clone is dropped.
                parser.diags.resize(n_diags);
                parser.restore_snapshot(snapshot);
            } else {
                // Parsing succeeded. (`$then(x)?`: an Ok(None) item is None.)
                if (none) return nullptr;
                return arg;
            }
        } catch (const rust::detail::PErr&) {
            parser.diags.resize(n_diags);
            parser.restore_snapshot(snapshot);
        } catch (const rust::detail::FatalAbort&) {
            parser.diags.resize(n_diags);
            parser.restore_snapshot(snapshot);
        }
    }
    return nullptr;
}

struct ParsedMacroArgs {
    bool vec_with_semi = false;
    bool trailing_comma = false;
    std::vector<MacroArg*> args;
};

MacroArg* check_keyword(const RewriteContext& ctx, RParser& parser) {
    Tok next = parser.look_ahead_tok(1).kind;
    if ((next == Tok::Eof || next == Tok::Comma) &&
        rust_format_macro_reserved_ident(macro_token(parser.token), static_cast<RustLexEdition>(parser.edition_))) {
        MacroArg* a = ctx.arena().make<MacroArg>();
        a->kind = MacroArg::Keyword;
        a->keyword.name = parser.token.sym;
        parser.bump();
        a->span = parser.prev_token.span;
        return a;
    }
    return nullptr;
}

std::optional<ParsedMacroArgs> parse_macro_args_inner(const RewriteContext& ctx, RParser& parser, Delimiter style,
                                                      bool forced_bracket) {
    struct Context {
        const RewriteContext& rewrite;
        RParser& parser;
        ParsedMacroArgs parsed;
    } state{ctx, parser, {}};
    static constexpr RustFormatMacroArgOps ops{
        [](const void* data) { return static_cast<uint8_t>(static_cast<const Context*>(data)->parser.token.kind); },
        [](void* data, bool allow_keyword, bool* item) {
            auto& c = *static_cast<Context*>(data);
            MacroArg* arg = allow_keyword ? check_keyword(c.rewrite, c.parser) : nullptr;
            if (!arg) arg = parse_macro_arg(c.rewrite, c.parser);
            if (!arg) return false;
            c.parsed.args.push_back(arg);
            *item = arg->is_item();
            return true;
        },
        [](void* data) { static_cast<Context*>(data)->parser.bump(); },
    };
    RustFormatMacroArgs flags;
    if (!rust_format_macro_parse_args(static_cast<uint8_t>(style), forced_bracket, &ops, &state, &flags))
        return std::nullopt;
    state.parsed.vec_with_semi = flags.vec_semicolon;
    state.parsed.trailing_comma = flags.trailing_comma;
    return std::move(state.parsed);
}

std::optional<ParsedMacroArgs> parse_macro_args(const RewriteContext& ctx, uint32_t tok_lo, uint32_t tok_hi,
                                                Delimiter style, bool forced_bracket) {
    std::unique_ptr<RParser> parser = build_parser(ctx, tok_lo, tok_hi);
    try {
        return parse_macro_args_inner(ctx, *parser, style, forced_bracket);
    } catch (const rust::detail::PErr&) {  // the parser's work budget (bump)
        return std::nullopt;
    } catch (const rust::detail::FatalAbort&) {
        return std::nullopt;
    }
}

/// parse/macros/mod.rs parse_expr: `parser.parse_expr().ok()`.
rust::Expr* parse_expr(const RewriteContext& ctx, uint32_t tok_lo, uint32_t tok_hi) {
    std::unique_ptr<RParser> parser = build_parser(ctx, tok_lo, tok_hi);
    try {
        return parser->parse_expr();
    } catch (const rust::detail::PErr&) {
        return nullptr;
    } catch (const rust::detail::FatalAbort&) {
        return nullptr;
    }
}

// ===========================================================================
// parse/macros/lazy_static.rs

struct LazyStaticElem {
    rust::Visibility vis;
    std::string id;
    rust::Ty* ty = nullptr;
    rust::Expr* expr = nullptr;
};

std::optional<std::vector<LazyStaticElem>> parse_lazy_static_inner(RParser& parser) {
    std::vector<LazyStaticElem> result;
    // parse_or!: Ok but errors emitted, or Err: None.
    auto parse_or = [&](auto f) -> bool {
        size_t n = parser.diags.size();
        try {
            f();
        } catch (const rust::detail::PErr&) {
            parser.diags.resize(n);
            return false;
        } catch (const rust::detail::FatalAbort&) {
            parser.diags.resize(n);
            return false;
        }
        if (parser.diags.size() > n) {
            parser.diags.resize(n);
            return false;
        }
        return true;
    };
    while (parser.token.kind != Tok::Eof) {
        // Parse a `lazy_static!` item.
        // FIXME: These `eat_*` calls should be converted to `parse_or` to avoid
        // silently formatting malformed lazy-statics.
        LazyStaticElem el;
        if (!parse_or([&] { el.vis = parser.parse_visibility(rust::detail::FollowedByType::No); })) return std::nullopt;
        parser.eat_keyword(KW(Static));
        parser.eat_keyword(KW(Ref));
        rust::Ident id;
        if (!parse_or([&] { id = parser.parse_ident(); })) return std::nullopt;
        el.id = std::string(id.raw ? "r#" : "") + std::string(id.name);  // Ident's Display
        parser.eat(EXP(Colon));
        if (!parse_or([&] { el.ty = parser.parse_ty(); })) return std::nullopt;
        parser.eat(EXP(Eq));
        if (!parse_or([&] { el.expr = parser.parse_expr(); })) return std::nullopt;
        parser.eat(EXP(Semi));
        result.push_back(std::move(el));
    }
    return result;
}

std::optional<std::vector<LazyStaticElem>> parse_lazy_static(const RewriteContext& ctx, uint32_t tok_lo,
                                                             uint32_t tok_hi) {
    std::unique_ptr<RParser> parser = build_parser(ctx, tok_lo, tok_hi);
    try {
        return parse_lazy_static_inner(*parser);
    } catch (const rust::detail::PErr&) {
        return std::nullopt;
    } catch (const rust::detail::FatalAbort&) {
        return std::nullopt;
    }
}

// ===========================================================================
// macros.rs

/// Rewrite macro name without using pretty-printer if possible.
std::string rewrite_macro_name(const RewriteContext& ctx, const rust::Path* path) {
    if (path->segments.size() == 1) {
        // Avoid using pretty-printer in the common case.
        return std::string(rewrite_ident(ctx, path->segments[0].ident)) + "!";
    }
    return path_to_string(ctx, path) + "!";
}

// Use this on failing to format the macro call.
RewriteResult return_macro_parse_failure_fallback(const RewriteContext& ctx, Indent indent, MacroPosition position,
                                                  Span span) {
    // Mark this as a failure however we format it
    ctx.macro_rewrite_failure = true;

    std::string_view source = ctx.snippet(span);
    if (rust_format_macro_fallback_block(macro_text(source))) {
        return macro_error(trim_left_preserve_layout(source, indent, *ctx.config), MacroErrorKind::Unknown,
                           span);
    }

    ctx.skipped_range->emplace_back(static_cast<size_t>(ctx.pr->line_col(span.lo).line),
                                    static_cast<size_t>(ctx.pr->line_col(span.hi).line));

    Str out = STR_INIT;
    rust_format_macro_verbatim(&out, macro_text(source), position == MacroPosition::Item);
    return take_macro_text(out);
}

std::vector<OverflowableItem> to_items(const std::vector<MacroArg*>& args) {
    std::vector<OverflowableItem> v;
    v.reserve(args.size());
    for (const MacroArg* a : args) v.push_back(RwNode::of(a));
    return v;
}

RewriteResult handle_vec_semi(const RewriteContext& ctx, Shape shape, const std::vector<MacroArg*>& arg_vec,
                              const std::string& macro_name, Delimiter delim_token, Span span) {
    const char* left;
    const char* right;
    switch (delim_token) {
    case Delimiter::Parenthesis: left = "("; right = ")"; break;
    case Delimiter::Bracket: left = "["; right = "]"; break;
    default: panic("unreachable: handle_vec_semi delimiter", span.lo);
    }

    // Should we return MaxWidthError, Or Macro failure
    std::optional<Shape> mac_shape = shape.offset_left(macro_name.size());
    if (!mac_shape) return Err(RewriteError::exceeds(shape.width, span));
    // 8 = `vec![]` + `; ` or `vec!()` + `; `
    size_t total_overhead = 8;
    Shape nested_shape = mac_shape->block_indent(ctx.config->tab_spaces());
    RewriteResult lhs = rewrite_result(ctx, arg_vec[0], nested_shape);
    if (!lhs) return lhs;
    RewriteResult rhs = rewrite_result(ctx, arg_vec[1], nested_shape);
    if (!rhs) return rhs;
    if (!contains(*lhs, '\n') && !contains(*rhs, '\n') && lhs->size() + rhs->size() + total_overhead <= shape.width) {
        // macro_name(lhs; rhs) or macro_name[lhs; rhs]
        return macro_name + left + *lhs + "; " + *rhs + right;
    }
    // macro_name(\nlhs;\nrhs\n) or macro_name[\nlhs;\nrhs\n]
    return macro_name + left + nested_shape.indent.to_string_with_newline(*ctx.config) + *lhs + ";" +
           nested_shape.indent.to_string_with_newline(*ctx.config) + *rhs +
           shape.indent.to_string_with_newline(*ctx.config) + right;
}

/// Format `lazy_static!` and `lazy_static::lazy_static!`
/// from <https://crates.io/crates/lazy_static>.
RewriteResult format_lazy_static(const RewriteContext& ctx, Shape shape, uint32_t tok_lo, uint32_t tok_hi, Span span,
                                 const std::string& macro_name) {
    std::string result;
    result.reserve(1024);
    Shape nested_shape = shape.block_indent(ctx.config->tab_spaces()).with_max_width(*ctx.config);

    result += macro_name;
    result += " {";
    result += nested_shape.indent.to_string_with_newline(*ctx.config);

    std::optional<std::vector<LazyStaticElem>> parsed_elems = parse_lazy_static(ctx, tok_lo, tok_hi);
    if (!parsed_elems) return Err(RewriteError::macro_failure(MacroErrorKind::ParseFailure, span));
    size_t last = parsed_elems->size() - 1;
    for (size_t i = 0; i < parsed_elems->size(); i++) {
        const LazyStaticElem& el = (*parsed_elems)[i];
        // Rewrite as a static item.
        std::string vis = format_visibility(ctx, el.vis);
        RewriteResult ty = rewrite_result(ctx, el.ty, nested_shape);
        if (!ty) return ty;
        std::string stmt = vis + "static ref " + el.id + ": " + *ty + " =";
        std::optional<Shape> rhs_shape = nested_shape.sub_width(1);
        if (!rhs_shape) return Err(RewriteError::exceeds(nested_shape.width, el.expr->span));
        RewriteResult rhs =
            rewrite_assign_rhs(ctx, std::move(stmt), RwNode::of(el.expr), RhsAssignKind::of_expr(el.expr), *rhs_shape);
        if (!rhs) return rhs;
        result += *rhs;
        result.push_back(';');
        if (i != last) result += nested_shape.indent.to_string_with_newline(*ctx.config);
    }

    result += shape.indent.to_string_with_newline(*ctx.config);
    result.push_back('}');
    return result;
}

RewriteResult rewrite_macro_with_items(const RewriteContext& ctx, const std::vector<MacroArg*>& items,
                                       const std::string& macro_name, Shape shape, Delimiter style,
                                       Delimiter original_style, MacroPosition position, Span span) {
    auto style_to_delims = [](Delimiter s, const char*& open, const char*& close) {
        switch (s) {
        case Delimiter::Parenthesis: open = "("; close = ")"; return true;
        case Delimiter::Bracket: open = "["; close = "]"; return true;
        case Delimiter::Brace: open = " {"; close = "}"; return true;
        default: return false;
        }
    };

    const char* opener = "";
    const char* closer = "";
    if (!style_to_delims(style, opener, closer)) return Err(RewriteError::unknown());
    const char* original_opener = "";
    const char* original_closer = "";
    if (!style_to_delims(original_style, original_opener, original_closer)) return Err(RewriteError::unknown());
    const char* trailing_semicolon =
        ((style == Delimiter::Parenthesis || style == Delimiter::Bracket) && position == MacroPosition::Item) ? ";"
                                                                                                             : "";

    FmtVisitor visitor = FmtVisitor::from_context(ctx);
    visitor.block_indent = shape.indent.block_indent_(*ctx.config);

    // The current opener may be different from the original opener. This can happen
    // if our macro is a forced bracket macro originally written with non-bracket
    // delimiters. We need to use the original opener to locate the span after it.
    visitor.last_pos = ctx.snippet_provider->span_after(span, trim(original_opener));
    for (const MacroArg* item : items) {
        if (item->kind != MacroArg::Item) return Err(RewriteError::unknown());
        visitor.visit_item(item->item);
    }

    std::string result;
    result.reserve(256);
    result += macro_name;
    result += opener;
    result += visitor.block_indent.to_string_with_newline(*ctx.config);
    result += trim(visitor.buffer);
    result += shape.indent.to_string_with_newline(*ctx.config);
    result += closer;
    result += trailing_semicolon;
    return result;
}

RewriteResult rewrite_macro_inner(const rust::MacCall* mac, const RewriteContext& ctx, Shape shape,
                                  MacroPosition position, bool is_nested_macro) {
    // non-default config: use_try_shorthand (convert_try_mac + rewrite as `e?`)

    Span mspan = mac_span(mac);
    Delimiter original_style = macro_style(mac, ctx);

    std::string macro_name = rewrite_macro_name(ctx, mac->path);
    bool is_forced_bracket = rust_format_macro_force_brackets(macro_text(macro_name));
    Delimiter style = (is_forced_bracket && !is_nested_macro) ? Delimiter::Bracket : original_style;

    uint32_t ts_lo = mac->args.tok_lo;
    uint32_t ts_hi = mac->args.tok_hi;
    bool has_comment = contains_comment(ctx.snippet(mspan));
    if (ts_lo >= ts_hi && !has_comment) {
        Str out = STR_INIT;
        if (!rust_format_macro_empty(&out, macro_text(macro_name), static_cast<uint8_t>(style),
                                     position == MacroPosition::Item))
            panic("unreachable: macro delimiter", mspan.lo);
        return take_macro_text(out);
    }
    // Format well-known macros which cannot be parsed as a valid AST.
    // (style_edition 2027 also accepts `lazy_static::lazy_static!`: never taken.)
    if (macro_name == "lazy_static!" && !has_comment) {
        RewriteResult rw = format_lazy_static(ctx, shape, ts_lo, ts_hi, mspan, macro_name);
        if (rw) return rw;
        const RewriteError& err = rw.error();
        // We will move on to parsing macro args just like other macros
        // if we could not parse lazy_static! with known syntax
        if (!(err.kind == RewriteError::MacroFailure && err.macro_kind == MacroErrorKind::ParseFailure)) {
            // If formatting fails even though parsing succeeds, return the err early
            return rw;
        }
    }

    std::optional<ParsedMacroArgs> parsed = parse_macro_args(ctx, ts_lo, ts_hi, style, is_forced_bracket);
    if (!parsed) return return_macro_parse_failure_fallback(ctx, shape.indent, position, mspan);
    std::vector<MacroArg*>& arg_vec = parsed->args;
    bool vec_with_semi = parsed->vec_with_semi;
    bool trailing_comma = parsed->trailing_comma;

    if (!arg_vec.empty()) {
        bool all_items = true;
        for (const MacroArg* a : arg_vec)
            if (!a->is_item()) all_items = false;
        if (all_items)
            return rewrite_macro_with_items(ctx, arg_vec, macro_name, shape, style, original_style, position, mspan);
    }

    switch (style) {
    case Delimiter::Parenthesis: {
        // Handle special case: `vec!(expr; expr)`
        if (vec_with_semi) return handle_vec_semi(ctx, shape, arg_vec, macro_name, style, mspan);
        // Format macro invocation as function call, preserve the trailing
        // comma because not all macros support them.
        RewriteResult rw = rewrite_with_parens(ctx, macro_name, to_items(arg_vec), shape, mspan,
                                               ctx.config->fn_call_width(),
                                               trailing_comma ? SeparatorTactic::Always : SeparatorTactic::Never);
        if (!rw) return rw;
        if (position == MacroPosition::Item) return *rw + ";";
        return rw;
    }
    case Delimiter::Bracket: {
        // Handle special case: `vec![expr; expr]`
        if (vec_with_semi) return handle_vec_semi(ctx, shape, arg_vec, macro_name, style, mspan);
        // If we are rewriting `vec!` macro or other special macros,
        // then we can rewrite this as a usual array literal.
        // Otherwise, we must preserve the original existence of trailing comma.
        std::optional<SeparatorTactic> force_trailing_comma =
            trailing_comma ? SeparatorTactic::Always : SeparatorTactic::Never;
        if (is_forced_bracket && !is_nested_macro) {
            ctx.leave_macro();
            if (ctx.use_block_indent()) force_trailing_comma = SeparatorTactic::Vertical;
        }
        RewriteResult rewrite =
            rewrite_array(macro_name, to_items(arg_vec), mspan, ctx, shape, force_trailing_comma, original_style);
        if (!rewrite) return rewrite;
        const char* comma = position == MacroPosition::Item ? ";" : "";
        return *rewrite + comma;
    }
    case Delimiter::Brace: {
        // For macro invocations with braces, always put a space between
        // the `macro_name!` and `{ /* macro_body */ }` but skip modifying
        // anything in between the braces (for now).
        StrView body = rust_format_macro_brace_body(macro_text(ctx.snippet(mspan)));
        std::string_view snippet(body.ptr ? body.ptr : "", body.len);
        Opt macro_body = trim_left_preserve_layout(snippet, shape.indent, *ctx.config);
        Str out = STR_INIT;
        rust_format_macro_spell_brace(&out, macro_text(macro_name), macro_body ? macro_text(*macro_body) : body);
        return take_macro_text(out);
    }
    default: panic("unreachable: macro style", mspan.lo);
    }
}

RewriteResult rewrite_empty_macro_def_body(const RewriteContext& ctx, Span span, Shape shape) {
    // Create an empty, dummy `ast::Block` representing an empty macro body
    rust::Block* block = ctx.arena().make<rust::Block>();
    block->rules = rust::BlockCheckMode::Default;
    block->span = span;
    return rewrite_result(ctx, block, shape);
}

// Reparse macro bodies with temporary identifiers for metavariables.
std::optional<std::pair<std::string, std::map<std::string, std::string>>> replace_names(std::string_view input) {
    using Replacements = std::map<std::string, std::string>;
    Replacements substs;
    Str out = STR_INIT;
    uint8_t status = rust_format_macro_mask(&out, macro_text(input), [](void* data, StrView old, StrView masked) {
        auto& replacements = *static_cast<Replacements*>(data);
        replacements[std::string(old.ptr, old.len)] = std::string(masked.ptr, masked.len);
    }, &substs);
    std::string text = take_macro_text(out);
    switch (status) {
    case RUST_SCAN_DONE: return std::make_pair(std::move(text), std::move(substs));
    case RUST_MACRO_MASK_REPEAT: return std::nullopt;
    case RUST_SCAN_BAD_DEPTH: panic("comment.rs: CharClasses BlockComment(0)");
    case RUST_SCAN_BAD_OPEN: panic("comment.rs: CharClasses BlockCommentOpening");
    default: panic("comment.rs: CharClasses BlockCommentClosing");
    }
}

// A token tree of a macro body (rustc's TokenTree): one token, or a
// delimited group [open, close]. `fat_arrow` is the synthetic `=>` rustc puts
// between `macro m(..)`'s params and body.
struct MacroBranch {
    Span span;
    Delimiter args_paren_kind = Delimiter::Parenthesis;
    Span args;  // the matcher token tree's entire span (span_for_token_stream)
    Span body;
    Span whole_body;
};

std::optional<std::vector<MacroBranch>> parse_macro_branches(const rust::ParseResult& pr, const rust::Item* def) {
    struct Context {
        const rust::ParseResult& parse;
        std::vector<RustFormatMacroTree> trees;
    } state{pr, {}};
    const auto& body = def->macro_body;
    rust_format_macro_trees(body.tok_lo, body.tok_hi, pr.tokens.size(), !def->macro_rules && body.open.is_empty(),
        [](const void* data, uint32_t index) {
            const auto& parsed = static_cast<const Context*>(data)->parse;
            const auto& token = parsed.tokens[index];
            return RustFormatMacroDefToken{{token.span.lo, token.span.hi}, parsed.partner[index],
                                           static_cast<uint8_t>(token.kind)};
        },
        [](void* data, RustFormatMacroTree tree) { static_cast<Context*>(data)->trees.push_back(tree); }, &state);

    std::vector<MacroBranch> branches;
    bool valid = rust_format_macro_branches(state.trees.data(), state.trees.size(),
        [](void* data, RustFormatMacroBranch branch) {
            auto span = [](RustFormatMacroSpan range) { return Span(range.lo, range.hi); };
            static_cast<std::vector<MacroBranch>*>(data)->push_back({
                span(branch.span), static_cast<Delimiter>(branch.delimiter), span(branch.args),
                span(branch.body), span(branch.whole_body)});
        }, &branches);
    if (!valid) return std::nullopt;
    return branches;
}

// format_macro_args with format_macro_matchers = false (the default): the
// matcher as written. (The MacroArgParser path is non-default config.)
RewriteResult format_macro_args(const RewriteContext& ctx, Span args_span, Shape /*shape*/) {
    // non-default config: format_macro_matchers
    return std::string(ctx.snippet(args_span));
}

RewriteResult macro_branch_rewrite(const MacroBranch& br, const RewriteContext& ctx, Shape shape,
                                   bool multi_branch_style) {
    // Only attempt to format function-like macros.
    if (br.args_paren_kind != Delimiter::Parenthesis) {
        // FIXME(#1539): implement for non-sugared macros.
        return Err(RewriteError::macro_failure(MacroErrorKind::Unknown, br.span));
    }

    std::string_view old_body = trim(ctx.snippet(br.body));
    bool has_block_body = starts_with(old_body, "{");
    size_t prefix_width = 5;  // 5 = " => {"
    if (ctx.config->style_edition() >= StyleEdition::E2024) {
        if (has_block_body) prefix_width = 6;  // 6 = " => {{"
    }
    std::optional<Shape> args_shape = shape.sub_width(prefix_width);
    if (!args_shape) return Err(RewriteError::exceeds(shape.width, br.span));
    RewriteResult args = format_macro_args(ctx, br.args, *args_shape);
    if (!args) return args;
    // The macro body is the most interesting part. It might end up as various
    // AST nodes, but also has special variables (e.g, `$foo`) which can't be
    // parsed as regular Rust code (and note that these can be escaped using
    // `$$`). We'll try and format like an AST node, but we'll substitute
    // variables for new names with the same length first.
    auto replaced = replace_names(old_body);
    if (!replaced) return Err(RewriteError::macro_failure(MacroErrorKind::ReplaceMacroVariable, br.span));
    const std::string& body_str = replaced->first;
    const std::map<std::string, std::string>& substs = replaced->second;

    Config config = *ctx.config;
    // config.set().show_parse_errors(false): mep's format_snippet reports nothing.

    Indent body_indent = has_block_body ? shape.indent : shape.indent.block_indent_(config);
    size_t new_width = config.max_width() - body_indent.width();
    config.max_width_ = new_width;

    // First try to format as items, then as statements.
    std::optional<FormattedSnippet> new_body_snippet = format_snippet(body_str, config, true, *ctx.state);
    if (!new_body_snippet) {
        size_t new_width2 = new_width + config.tab_spaces();
        config.max_width_ = new_width2;
        new_body_snippet = format_code_block(body_str, config, true, *ctx.state);
        if (!new_body_snippet) return Err(RewriteError::macro_failure(MacroErrorKind::Unknown, br.span));
    }

    if (!filtered_str_fits(new_body_snippet->snippet, config.max_width(), shape))
        return Err(RewriteError::exceeds(shape.width, br.span));

    std::string indent_str = body_indent.to_string(config);
    const auto& skipped = new_body_snippet->non_formatted_ranges;
    Str restored = STR_INIT;
    uint8_t status = rust_format_macro_indent_body(
        &restored, macro_text(new_body_snippet->snippet), macro_text(indent_str), skipped.data(), skipped.size(),
        config.format_strings(), config.style_edition() >= StyleEdition::E2024);
    if (status != RUST_SCAN_DONE) {
        str_free(&restored);
        return Err(RewriteError::macro_failure(MacroErrorKind::Unknown, br.span));
    }
    // Restore metavariables in the same ordered sequence used for collision checks.
    for (const auto& [original, masked] : substs) {
        if (!rust_format_macro_unmask(&restored, macro_text(old_body), macro_text(original), macro_text(masked))) {
            str_free(&restored);
            return Err(RewriteError::macro_failure(MacroErrorKind::ReplaceMacroVariable, br.span));
        }
    }
    std::string outer = shape.indent.to_string(config);
    Str result = STR_INIT;
    rust_format_macro_spell_branch(&result, macro_text(*args), str_view(&restored), macro_text(outer),
                                   multi_branch_style, has_block_body);
    str_free(&restored);
    return take_macro_text(result);
}

}  // namespace

// ===========================================================================
// Exported.

Span spanned(const MacroArg* x) {
    switch (x->kind) {
    case MacroArg::Expr: return spanned(x->expr);
    case MacroArg::Ty: return spanned(x->ty);
    case MacroArg::Pat: return spanned(x->pat);
    case MacroArg::Item: return spanned(x->item);
    case MacroArg::Keyword: return x->span;
    }
    return Span();
}

// impl Rewrite for ast::Item
RewriteResult rewrite_result(const RewriteContext& ctx, const rust::Item* x, Shape shape) {
    FmtVisitor visitor = FmtVisitor::from_context(ctx);
    visitor.block_indent = shape.indent;
    visitor.last_pos = spanned(x).lo;
    visitor.visit_item(x);
    return visitor.buffer;
}

// impl Rewrite for MacroArg
RewriteResult rewrite_result(const RewriteContext& ctx, const MacroArg* x, Shape shape) {
    switch (x->kind) {
    case MacroArg::Expr: return rewrite_result(ctx, static_cast<const rust::Expr*>(x->expr), shape);
    case MacroArg::Ty: return rewrite_result(ctx, static_cast<const rust::Ty*>(x->ty), shape);
    case MacroArg::Pat: return rewrite_result(ctx, static_cast<const rust::Pat*>(x->pat), shape);
    case MacroArg::Item: return rewrite_result(ctx, static_cast<const rust::Item*>(x->item), shape);
    case MacroArg::Keyword: return std::string(x->keyword.name);
    }
    return Err(RewriteError::unknown());
}

// `span` is the enclosing node's span; rustfmt uses mac.span() (the path to
// the closing delimiter), which is what is used here.
RewriteResult rewrite_macro(const rust::MacCall* mac, const RewriteContext& ctx, Shape shape, MacroPosition position,
                            Span /*span*/) {
    bool should_skip = ctx.skip_context.macros.skip(ctx.snippet(mac->path->span));
    if (should_skip) return Err(RewriteError::skip());

    DepthGuard g(*ctx.state);
    InsideMacroGuard guard(ctx);
    try {
        RewriteResult rw = rewrite_macro_inner(mac, ctx, shape, position, guard.is_nested());
        if (!rw) ctx.macro_rewrite_failure = true;
        return rw;
    } catch (const FormatPanic& e) {
        // The depth cap and the work budget are mep's own limits: let them through.
        std::string_view what = e.what();
        if (what == "nesting too deep" || what == "formatter work budget exceeded") throw;
        // catch_unwind: a panic inside the macro rewrite.
        ctx.macro_rewrite_failure = true;
        return Err(RewriteError::macro_failure(MacroErrorKind::Unknown, mac_span(mac)));
    }
}

RewriteResult rewrite_macro_def(const RewriteContext& ctx, Shape shape, Indent indent, const rust::Item* def,
                                Span span) {
    RewriteResult snippet = remove_trailing_white_spaces(ctx.snippet(span));
    if (ends_with(*snippet, ";")) return snippet;

    std::optional<std::vector<MacroBranch>> parsed_def = parse_macro_branches(*ctx.pr, def);
    if (!parsed_def) return snippet;
    const std::vector<MacroBranch>& branches = *parsed_def;

    std::string visibility = def->macro_rules ? std::string() : format_visibility(ctx, def->vis);
    std::string_view name = rewrite_ident(ctx, def->ident);

    bool multi_branch_style = def->macro_rules || branches.size() != 1;

    Shape arm_shape =
        multi_branch_style ? shape.block_indent(ctx.config->tab_spaces()).with_max_width(*ctx.config) : shape;

    auto spell = [&](std::string_view body, bool empty) -> RewriteResult {
        std::string inner = arm_shape.indent.to_string_with_newline(*ctx.config);
        std::string outer = indent.to_string_with_newline(*ctx.config);
        Str out = STR_INIT;
        rust_format_macro_spell_definition(&out, macro_text(visibility), macro_text(name), macro_text(body),
                                            macro_text(inner), macro_text(outer), def->macro_rules, empty,
                                            multi_branch_style);
        return take_macro_text(out);
    };
    if (branches.empty()) {
        uint32_t lo = ctx.snippet_provider->span_before(span, "{");
        RewriteResult body = rewrite_empty_macro_def_body(ctx, span.with_lo(lo), shape);
        if (!body) return body;
        return spell(*body, true);
    }

    std::vector<ListItem> branch_items = itemize_list(
        *ctx.snippet_provider, branches.size(), "}", ";", [&](size_t i) { return branches[i].span.lo; },
        [&](size_t i) { return branches[i].span.hi; },
        [&](size_t i) -> RewriteResult {
            RewriteResult v = macro_branch_rewrite(branches[i], ctx, arm_shape, multi_branch_style);
            if (v) return v;
            // if the rewrite returned None because a macro could not be rewritten, then return the
            // original body
            if (ctx.macro_rewrite_failure) return std::string(trim(ctx.snippet(branches[i].body)));
            return v;
        },
        ctx.snippet_provider->span_after(span, "{"), span.hi, false);

    ListFormatting fmt(arm_shape, *ctx.config);
    fmt.separator(def->macro_rules ? ";" : "").trailing_separator(SeparatorTactic::Always).preserve_newline(true);

    RewriteResult list = write_list(branch_items, fmt);
    if (!list) return snippet;
    return spell(*list, false);
}

/// Tries to convert a macro use into a short hand try expression. Returns null
/// when the macro is not an instance of `try!` (or parsing the inner expression
/// failed).
const rust::Expr* convert_try_mac(const rust::MacCall* mac, const RewriteContext& ctx) {
    std::string path = path_to_string(ctx, mac->path);
    if (path == "try" || path == "r#try") {
        rust::Expr* inner = parse_expr(ctx, mac->args.tok_lo, mac->args.tok_hi);
        if (!inner) return nullptr;
        rust::Expr* e = ctx.arena().make<rust::Expr>();
        e->kind = rust::ExprKind::Try;
        e->lhs = inner;
        e->span = mac_span(mac);  // incorrect span, but shouldn't matter too much
        return e;
    }
    return nullptr;
}

Delimiter macro_style(const rust::MacCall* mac, const RewriteContext& ctx) {
    std::string_view snippet = ctx.snippet(mac_span(mac));
    size_t paren_pos = find_uncommented(snippet, "(").value_or(SIZE_MAX);
    size_t bracket_pos = find_uncommented(snippet, "[").value_or(SIZE_MAX);
    size_t brace_pos = find_uncommented(snippet, "{").value_or(SIZE_MAX);

    return static_cast<Delimiter>(rust_format_macro_delimiter(paren_pos, bracket_pos, brace_pos));
}

}  // namespace rustfmt
