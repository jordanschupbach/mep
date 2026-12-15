// rust_format_attr.cpp -- rustfmt's attr.rs (plus rustc_ast's
// `Attribute::meta()` / `meta_item_list()`, which build MetaItems from an
// attribute's tokens).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_attr_core.h"

namespace rustfmt {

// ===========================================================================
// rustc_ast attr/mod.rs: MetaItem::from_tokens and friends, over the flat
// token vector of the file (delimiters are tokens; `partner` pairs them).

namespace {

using rust::Tok;
using rust::Token;

struct MetaParser {
    const rust::ParseResult& pr;
    rust::Arena& arena;

    const Token& tok(uint32_t i) const { return pr.tokens[i]; }
    static bool is_open(Tok k) { return rust_format_meta_open(static_cast<uint8_t>(k)); }
    // The token tree at `i`: one token, or a delimited group up to its partner.
    uint32_t tree_end(uint32_t i) const {
        if (is_open(tok(i).kind) && i < pr.partner.size() && pr.partner[i] != UINT32_MAX) return pr.partner[i] + 1;
        return i + 1;
    }
    Span tree_span(uint32_t i) const {
        if (is_open(tok(i).kind) && i < pr.partner.size() && pr.partner[i] != UINT32_MAX)
            return tok(i).span.to(tok(pr.partner[i]).span);
        return tok(i).span;
    }

    // MetaItemLit::from_token: token::Lit::from_token then LitKind::from_token_lit(..).ok().
    std::optional<rust::Lit> lit_from_token(const Token& t) const {
        rust::Lit lit;
        if (t.kind == Tok::Literal) {
            lit.kind = t.lit;
            lit.symbol = t.sym;
            lit.suffix = t.suffix;
            lit.n_hashes = t.n_hashes;
            lit.span = t.span;
        } else if (t.kind == Tok::Ident && !t.raw && (t.kw == rust::Kw::True || t.kw == rust::Kw::False)) {
            lit.kind = rust::LitKind::Bool;
            lit.symbol = t.sym;
            lit.span = t.span;
        } else {
            return std::nullopt;
        }
        if (!lit_ok(lit)) return std::nullopt;
        return lit;
    }

    static bool lit_ok(const rust::Lit& lit) {
        return rust_format_meta_literal(static_cast<uint8_t>(lit.kind),
            sv_make(lit.symbol.data(), lit.symbol.size()), sv_make(lit.suffix.data(), lit.suffix.size()));
    }

    // MetaItemKind::list_from_tokens over tokens [lo, hi).
    std::optional<std::vector<MetaItemInner>> list_from_tokens(uint32_t lo, uint32_t hi) const {
        struct Context {
            const MetaParser& parser;
            std::vector<MetaItemInner> items;
        } state{*this, {}};
        bool valid = rust_format_meta_list(lo, hi, [](const void* opaque, uint32_t index) {
            return static_cast<uint8_t>(static_cast<const Context*>(opaque)->parser.tok(index).kind);
        }, [](void* opaque, uint32_t* index, uint32_t end) {
            auto& c = *static_cast<Context*>(opaque);
            auto item = c.parser.inner_from_tokens(*index, end);
            if (!item) return false;
            c.items.push_back(std::move(*item));
            return true;
        }, &state);
        if (!valid) return std::nullopt;
        return std::move(state.items);
    }

    // MetaItemInner::from_tokens
    std::optional<MetaItemInner> inner_from_tokens(uint32_t& i, uint32_t hi) const {
        if (i < hi && !is_open(tok(i).kind)) {
            if (std::optional<rust::Lit> lit = lit_from_token(tok(i))) {
                i++;
                MetaItemInner r;
                r.is_lit = true;
                r.lit = *lit;
                r.span = lit->span;
                return r;
            }
        }
        MetaItem* mi = meta_item_from_tokens(i, hi);
        if (!mi) return std::nullopt;
        MetaItemInner r;
        r.mi = mi;
        r.span = mi->span;
        return r;
    }

    static rust::PathSegment segment(std::string_view name, Span span, bool raw) {
        rust::PathSegment seg;
        seg.ident.name = name;
        seg.ident.span = span;
        seg.ident.raw = raw;
        return seg;
    }

    // MetaItem::from_tokens
    MetaItem* meta_item_from_tokens(uint32_t& i, uint32_t hi) const {
        if (i >= hi) return nullptr;
        const Token& first = tok(i);
        if (first.kind != Tok::Ident && first.kind != Tok::PathSep) return nullptr;
        rust::Path* path = arena.make<rust::Path>();
        struct Context {
            const MetaParser& parser;
            rust::Path& path;
        } state{*this, *path};
        if (!rust_format_meta_path(&i, hi, [](const void* opaque, uint32_t index) {
                return static_cast<uint8_t>(static_cast<const Context*>(opaque)->parser.tok(index).kind);
            }, [](void* opaque, uint32_t index, bool root) {
                auto& c = *static_cast<Context*>(opaque);
                const Token& t = c.parser.tok(index);
                c.path.segments.push_back(segment(root ? std::string_view("{{root}}") : t.sym, t.span,
                                                  !root && t.raw));
            }, &state)) {
            return nullptr;
        }
        path->span = first.span.with_hi(path->segments.back().ident.span.hi);
        std::optional<uint32_t> list_closing_paren_pos;
        if (i < hi) list_closing_paren_pos = tree_span(i).hi;
        MetaItem* mi = arena.make<MetaItem>();
        mi->path = path;
        if (!kind_from_tokens(i, hi, *mi)) return nullptr;
        uint32_t end;
        switch (mi->kind) {
        case MetaItem::NameValue: end = mi->value.span.hi; break;
        case MetaItem::List: end = list_closing_paren_pos ? *list_closing_paren_pos : path->span.hi; break;
        default: end = path->span.hi; break;
        }
        mi->span = path->span.with_hi(end);
        return mi;
    }

    // MetaItemKind::from_tokens
    bool kind_from_tokens(uint32_t& i, uint32_t hi, MetaItem& mi) const {
        struct Context {
            const MetaParser& parser;
            MetaItem& meta;
        } state{*this, mi};
        static constexpr RustFormatMetaValueOps ops{
            [](const void* opaque, uint32_t index) {
                return static_cast<uint8_t>(static_cast<const Context*>(opaque)->parser.tok(index).kind);
            },
            [](void* opaque, uint32_t index) { return static_cast<const Context*>(opaque)->parser.tree_end(index); },
            [](void* opaque, uint32_t open, uint32_t end) {
                auto& c = *static_cast<Context*>(opaque);
                Span span = c.parser.tree_span(open);
                auto list = c.parser.list_from_tokens(open + 1, end - 1);
                if (!list) return false;
                c.meta.list = std::move(*list);
                c.meta.list_span = span;
                return true;
            },
            [](void* opaque, uint32_t index) {
                auto& c = *static_cast<Context*>(opaque);
                auto lit = c.parser.lit_from_token(c.parser.tok(index));
                if (!lit) return false;
                c.meta.value = *lit;
                return true;
            },
        };
        switch (rust_format_meta_value(&i, hi, &ops, &state)) {
        case RUST_META_WORD: mi.kind = MetaItem::Word; return true;
        case RUST_META_LIST: mi.kind = MetaItem::List; return true;
        case RUST_META_VALUE: mi.kind = MetaItem::NameValue; return true;
        default: return false;
        }
    }
};

}  // namespace

MetaItem* parse_meta(const RewriteContext& ctx, const rust::Attribute& attr) {
    if (attr.is_doc_comment || attr.path == nullptr) return nullptr;
    MetaParser p{*ctx.pr, ctx.arena()};
    // AttrItem::meta_kind -> MetaItemKind::from_attr_args
    MetaItem* mi = ctx.arena().make<MetaItem>();
    switch (attr.args.kind) {
    case rust::AttrArgs::Empty: mi->kind = MetaItem::Word; break;
    case rust::AttrArgs::Delimited: {
        if (attr.args.delim.delim != rust::DelimKind::Paren) return nullptr;
        std::optional<std::vector<MetaItemInner>> list = p.list_from_tokens(attr.args.delim.tok_lo, attr.args.delim.tok_hi);
        if (!list) return nullptr;
        mi->kind = MetaItem::List;
        mi->list = std::move(*list);
        mi->list_span = attr.args.delim.span();
        break;
    }
    case rust::AttrArgs::Eq: {
        const rust::Expr* e = attr.args.expr;
        if (e == nullptr || e->kind != rust::ExprKind::Lit) return nullptr;
        rust::Lit lit = e->lit;
        lit.span = e->span;
        if (!MetaParser::lit_ok(lit)) return nullptr;
        mi->kind = MetaItem::NameValue;
        mi->value = lit;
        break;
    }
    }
    // AttrItem::meta: unsafety is Default, the path is the attribute's, the span the attribute's.
    mi->path = attr.path;
    mi->span = attr.span;
    return mi;
}

namespace {

// Attribute::meta_item_list(): a parenthesised meta-item list, else None.
std::optional<std::vector<MetaItemInner>> meta_item_list(const RewriteContext& ctx, const rust::Attribute& attr) {
    if (attr.is_doc_comment || attr.path == nullptr) return std::nullopt;
    if (attr.args.kind != rust::AttrArgs::Delimited || attr.args.delim.delim != rust::DelimKind::Paren)
        return std::nullopt;
    MetaParser p{*ctx.pr, ctx.arena()};
    return p.list_from_tokens(attr.args.delim.tok_lo, attr.args.delim.tok_hi);
}

// Attribute::name(): the name of a one-segment path (Symbol: without `r#`).
std::optional<std::string_view> attr_name(const rust::Attribute& attr) {
    if (attr.is_doc_comment || attr.path == nullptr || attr.path->segments.size() != 1) return std::nullopt;
    return attr.path->segments[0].ident.name;
}

}  // namespace

Span spanned(const MetaItemInner* x) { return x->is_lit ? x->lit.span : x->mi->span; }

// ===========================================================================
// attr.rs

/// Returns attributes on the given statement.
const rust::AttrVec* get_attrs_from_stmt(const rust::Stmt* stmt) {
    static const rust::AttrVec kEmpty;
    switch (stmt->kind) {
    case rust::StmtKind::Let: return &stmt->local->attrs;
    case rust::StmtKind::Item: return &stmt->item->attrs;
    case rust::StmtKind::Expr:
    case rust::StmtKind::Semi: return &stmt->expr->attrs;
    case rust::StmtKind::MacCall: return &stmt->mac->attrs;
    case rust::StmtKind::Empty: return &kEmpty;
    }
    return &kEmpty;
}

Span get_span_without_attrs(const rust::Stmt* stmt) {
    switch (stmt->kind) {
    case rust::StmtKind::Let: return stmt->local->span;
    case rust::StmtKind::Item: return stmt->item->span;
    case rust::StmtKind::Expr:
    case rust::StmtKind::Semi: return stmt->expr->span;
    case rust::StmtKind::MacCall: {
        const rust::MacCall* m = stmt->mac->mac;
        return m->path->span.to(m->args.span());  // MacCall::span()
    }
    case rust::StmtKind::Empty: return stmt->span;
    }
    return stmt->span;
}

/// Returns attributes that are within `outer_span`.
rust::AttrVec filter_inline_attrs(const rust::AttrVec& attrs, Span outer_span) {
    rust::AttrVec out;
    for (const rust::Attribute& a : attrs)
        if (outer_span.lo <= a.span.lo && a.span.hi <= outer_span.hi) out.push_back(a);
    return out;
}

namespace {

// attr.has_name(sym::derive): a one-segment, arg-free path `derive`.
bool is_derive(const rust::Attribute& attr) {
    return !attr.is_doc_comment && attr.path != nullptr && attr.path->segments.size() == 1 &&
           attr.path->segments[0].args == nullptr && attr.path->segments[0].ident.name == "derive";
}

const char* attr_prefix(const rust::Attribute& attr) { return attr.style == rust::AttrStyle::Inner ? "#!" : "#"; }

// The shape of the arguments to a function-like attribute.
std::optional<Shape> argument_shape(size_t left, size_t /*right*/, bool combine, Shape shape,
                                    const RewriteContext& ctx) {
    // IndentStyle::Block (non-default config: indent_style = Visual)
    if (combine) return shape.offset_left_opt(left);
    return shape.block_indent(ctx.config->tab_spaces()).with_max_width(*ctx.config);
}

Opt format_derive(const rust::Attribute* derives, size_t n, Shape shape, const RewriteContext& ctx) {
    // Collect all items from all attributes
    std::vector<ListItem> all_items;
    for (size_t k = 0; k < n; k++) {
        const rust::Attribute& attr = derives[k];
        // Parse the derive items and extract the span for each item; if any
        // attribute is not parseable, none of the attributes will be
        // reformatted.
        std::optional<std::vector<MetaItemInner>> list = meta_item_list(ctx, attr);
        if (!list) return std::nullopt;
        std::vector<Span> item_spans;
        for (const MetaItemInner& m : *list) item_spans.push_back(spanned(&m));
        std::vector<ListItem> items = itemize_list(
            *ctx.snippet_provider, item_spans.size(), ")", ",",
            [&](size_t i) { return item_spans[i].lo; }, [&](size_t i) { return item_spans[i].hi; },
            [&](size_t i) { return RewriteResult(std::string(ctx.snippet(item_spans[i]))); },
            // We update derive attribute spans to start after the opening '('
            // This helps us focus parsing to just what's inside #[derive(...)]
            ctx.snippet_provider->span_after(attr.span, "("), attr.span.hi, false);
        for (ListItem& it : items) all_items.push_back(std::move(it));
    }

    // Collect formatting parameters.
    std::string_view prefix = attr_prefix(derives[0]);
    std::optional<Shape> arg_shape = argument_shape(std::string_view("[derive()]").size() + prefix.size(),
                                                    std::string_view(")]").size(), false, shape, ctx);
    if (!arg_shape) return std::nullopt;
    std::optional<Shape> ols = shape.offset_left_opt(std::string_view("[derive()]").size() + prefix.size());
    if (!ols) return std::nullopt;
    ols = ols->sub_width_opt(std::string_view("()]").size());
    if (!ols) return std::nullopt;
    size_t one_line_budget = ols->width;

    DefinitiveListTactic tactic =
        definitive_tactic(all_items, ListTactic::HorizontalVertical(), Separator::Comma, arg_shape->width);
    // IndentStyle::Block: we always add the trailing comma and remove it if it is not needed.
    SeparatorTactic trailing_separator = SeparatorTactic::Always;

    // Format the collection of items.
    ListFormatting fmt(*arg_shape, *ctx.config);
    fmt.tactic(tactic).trailing_separator(trailing_separator).ends_with_newline(false);
    RewriteResult item_rw = write_list(all_items, fmt);
    if (!item_rw) return std::nullopt;
    const std::string& item_str = *item_rw;

    auto view = [](std::string_view text) { return sv_make(text.data(), text.size()); };
    std::string inner = arg_shape->indent.to_string_with_newline(*ctx.config);
    std::string outer = shape.indent.to_string_with_newline(*ctx.config);
    Str out = STR_INIT;
    rust_format_spell_derive(&out, view(prefix), view(item_str), view(inner), view(outer), one_line_budget);
    std::string result(out.ptr, out.len);
    str_free(&out);
    return result;
}

}  // namespace

RewriteResult rewrite_result(const RewriteContext& ctx, const MetaItemInner* x, Shape shape) {
    if (!x->is_lit) return rewrite_result(ctx, x->mi, shape);
    return rewrite_literal(ctx, x->lit, x->lit.span, shape);
}

RewriteResult rewrite_result(const RewriteContext& ctx, const MetaItem* x, Shape shape) {
    switch (x->kind) {
    case MetaItem::Word: return rewrite_path(ctx, PathContext::Type, nullptr, x->path, shape);
    case MetaItem::List: {
        RewriteResult path = rewrite_path(ctx, PathContext::Type, nullptr, x->path, shape);
        if (!path) return path;
        bool has_trailing_comma = span_ends_with_comma(ctx, x->span);
        std::vector<OverflowableItem> items;
        for (const MetaItemInner& m : x->list) items.push_back(RwNode::of(&m));
        // 1 = "]"
        std::optional<Shape> sh = shape.sub_width(1);
        if (!sh) return Err(RewriteError::exceeds(shape.exceeds(x->span)));
        return rewrite_with_parens(ctx, *path, items, *sh, x->span, ctx.config->attr_fn_like_width(),
                                   has_trailing_comma ? SeparatorTactic::Always : SeparatorTactic::Never);
    }
    case MetaItem::NameValue: {
        RewriteResult path = rewrite_path(ctx, PathContext::Type, nullptr, x->path, shape);
        if (!path) return path;
        // 3 = ` = `
        std::optional<Shape> lit_shape = shape.shrink_left(path->size() + 3);
        if (!lit_shape) return Err(RewriteError::exceeds(shape.exceeds(x->span)));
        // `rewrite_literal` returns `None` when `lit` exceeds max
        // width. Since a literal is basically unformattable unless it
        // is a string literal (and only if `format_strings` is set),
        // we might be better off ignoring the fact that the attribute
        // is longer than the max width and continue on formatting.
        // See #2479 for example.
        RewriteResult value = rewrite_literal(ctx, x->value, x->value.span, *lit_shape);
        std::string v = value ? *value : std::string(ctx.snippet(x->value.span));
        return *path + " = " + v;
    }
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_result(const RewriteContext& ctx, const rust::Attribute* x, Shape shape) {
    std::string_view snippet = ctx.snippet(x->span);
    if (x->is_doc_comment) return rewrite_doc_comment(snippet, shape.comment(*ctx.config), *ctx.config);
    std::optional<std::string_view> name = attr_name(*x);
    bool should_skip = name ? ctx.skip_context.attributes.skip(*name) : false;
    std::string_view prefix = attr_prefix(*x);

    if (should_skip || contains_comment(snippet)) return std::string(snippet);

    if (const MetaItem* meta = parse_meta(ctx, *x)) {
        // non-default config: normalize_doc_attributes
        // 1 = `[`
        std::optional<Shape> sh = shape.offset_left(prefix.size() + 1);
        if (!sh) return Err(RewriteError::exceeds(shape.exceeds(x->span)));
        RewriteResult rw = rewrite_result(ctx, meta, *sh);
        if (!rw) return std::string(snippet);
        if (x->unsafety.kind == rust::Safety::Unsafe) return std::string(prefix) + "[unsafe(" + *rw + ")]";
        return std::string(prefix) + "[" + *rw + "]";
    }
    return std::string(snippet);
}

RewriteResult rewrite_attrs(const RewriteContext& ctx, const rust::AttrVec& attrs, Shape shape) {
    return rewrite_attrs(ctx, attrs.data(), attrs.size(), shape);
}

// impl Rewrite for [ast::Attribute]
RewriteResult rewrite_attrs(const RewriteContext& ctx, const rust::Attribute* attrs, size_t n, Shape shape) {
    if (n == 0) return std::string();

    struct Context {
        const RewriteContext& rewrite;
        const rust::Attribute* attrs;
        Shape shape;
        RewriteResult result;

        Span gap(size_t after) const { return mk_sp(attrs[after].span.hi, attrs[after + 1].span.lo); }
    } state{ctx, attrs, shape, Err(RewriteError::unknown())};
    static constexpr RustFormatAttrRewriteOps ops{
        [](void* data, size_t index) -> uint8_t {
            const auto& attr = static_cast<const Context*>(data)->attrs[index];
            if (attr.is_doc_comment) return RUST_ATTR_DOC;
            return is_derive(attr) ? RUST_ATTR_DERIVE : RUST_ATTR_REGULAR;
        },
        [](void* data, size_t after) {
            const auto& c = *static_cast<const Context*>(data);
            std::string_view text = c.rewrite.snippet(c.gap(after));
            return sv_make(text.data(), text.size());
        },
        [](void* data, size_t start, size_t count, uint8_t kind, Str* out) {
            auto& c = *static_cast<Context*>(data);
            if (kind == RUST_ATTR_DOC) {
                std::string snippet;
                for (size_t i = 0; i < count; ++i) {
                    if (i) snippet.push_back('\n');
                    snippet += c.rewrite.snippet(c.attrs[start + i].span);
                }
                c.result = rewrite_doc_comment(snippet, c.shape.comment(*c.rewrite.config), *c.rewrite.config);
            } else if (kind == RUST_ATTR_DERIVE) {
                c.result = unknown_error(format_derive(c.attrs + start, count, c.shape, c.rewrite));
            } else {
                c.result = rewrite_result(c.rewrite, c.attrs + start, c.shape);
            }
            if (!c.result) return false;
            str_append(out, sv_make(c.result->data(), c.result->size()));
            return true;
        },
        [](void* data, size_t after, StrView* comment) {
            auto& c = *static_cast<Context*>(data);
            c.result = recover_missing_comment_in_span(c.gap(after), c.shape.with_max_width(*c.rewrite.config),
                                                        c.rewrite, 0);
            if (!c.result) return false;
            *comment = sv_make(c.result->data(), c.result->size());
            return true;
        },
    };
    bool merge_derives = !ctx.skip_context.attributes.skip("derive") && ctx.config->merge_derives();
    std::string indent = shape.indent.to_string(*ctx.config);
    Str out = STR_INIT;
    bool ok = rust_format_rewrite_attrs(&out, n, merge_derives, sv_make(indent.data(), indent.size()), &ops, &state);
    std::string text(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return ok ? RewriteResult(std::move(text)) : std::move(state.result);
}

}  // namespace rustfmt
