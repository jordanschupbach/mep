// rust_format_utils.cpp -- rustfmt's utils.rs, shape.rs, spanned.rs,
// source_map.rs and skip.rs, plus the Rust `str` helpers the port leans on.
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include <algorithm>

#include "rust_format_internal.h"
#include "rust_format_text.h"
#include "rust_format_shape.h"
#include "rust_format_spelling.h"

namespace rustfmt {

namespace {
StrView text_view(std::string_view text) { return sv_make(text.data(), text.size()); }
}  // namespace

[[noreturn]] void panic(const std::string& what, uint32_t at) { throw FormatPanic(what, at); }

DepthGuard::DepthGuard(FormatState& st) : st_(st) {
    st_.depth++;
    if (st_.depth > st_.max_depth) {
        st_.depth--;
        panic("nesting too deep");
    }
    if (st_.work_budget != 0 && ++st_.work > st_.work_budget) {
        st_.depth--;
        panic("formatter work budget exceeded");
    }
}

// ---------------------------------------------------------------------------
// String helpers.

std::string_view trim_start(std::string_view s) {
    StrView trimmed = rust_format_trim_start(sv_make(s.data(), s.size()));
    return s.substr(s.size() - trimmed.len);
}

std::string_view trim_end(std::string_view s) {
    StrView trimmed = rust_format_trim_end(sv_make(s.data(), s.size()));
    return s.substr(0, trimmed.len);
}

std::string_view trim(std::string_view s) { return trim_end(trim_start(s)); }
bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}
bool contains(std::string_view s, std::string_view p) { return s.find(p) != std::string_view::npos; }
bool contains(std::string_view s, char c) { return s.find(c) != std::string_view::npos; }

std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> out;
    StrView remaining = text_view(s);
    StrView line;
    while (rust_format_next_line(&remaining, &line)) out.emplace_back(line.ptr, line.len);
    return out;
}

std::string join(const std::vector<std::string>& parts, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

std::string repeat(std::string_view s, size_t n) {
    std::string out;
    out.reserve(s.size() * n);
    for (size_t i = 0; i < n; i++) out += s;
    return out;
}

size_t unicode_str_width(std::string_view s) {
    return rust_format_display_width(sv_make(s.data(), s.size()));
}

// ---------------------------------------------------------------------------
// shape.rs

Indent Indent::from_width(const Config& /*config*/, size_t width) { return Indent(width, 0); }

namespace {
RustFormatIndent c_indent(Indent indent) { return {indent.block_indent, indent.alignment}; }
Indent cpp_indent(RustFormatIndent indent) { return Indent(indent.block, indent.alignment); }
RustFormatShape c_shape(Shape shape) { return {shape.width, c_indent(shape.indent), shape.offset}; }
Shape cpp_shape(RustFormatShape shape) { return {shape.width, cpp_indent(shape.indent), shape.offset}; }
}

Indent Indent::block_indent_(const Config& config) const {
    return cpp_indent(rust_format_block_indent(c_indent(*this), config.tab_spaces()));
}

Indent Indent::block_unindent(const Config& config) const {
    return cpp_indent(rust_format_block_unindent(c_indent(*this), config.tab_spaces()));
}

std::string Indent::to_string_inner(const Config& /*config*/, size_t offset) const {
    RustFormatIndent indent = c_indent(*this);
    bool newline = offset == 0;
    std::string text(rust_format_indent_text(indent, newline, nullptr), '\0');
    rust_format_indent_text(indent, newline, text.data());
    return text;
}

std::string Indent::to_string(const Config& config) const { return to_string_inner(config, 1); }
std::string Indent::to_string_with_newline(const Config& config) const { return to_string_inner(config, 0); }

Shape Shape::visual_indent(size_t delta) const {
    return cpp_shape(rust_format_visual_shape(c_shape(*this), delta));
}

Shape Shape::block_indent(size_t delta) const {
    return cpp_shape(rust_format_block_shape(c_shape(*this), delta));
}

Shape Shape::comment(const Config& config) const {
    return cpp_shape(rust_format_comment_shape(c_shape(*this), config.comment_width()));
}

std::optional<Shape> Shape::sub_width_opt(size_t delta) const {
    RustFormatShape shape = c_shape(*this);
    if (!rust_format_sub_shape(&shape, delta, false)) return std::nullopt;
    return cpp_shape(shape);
}

std::optional<Shape> Shape::shrink_left_opt(size_t delta) const {
    RustFormatShape shape = c_shape(*this);
    if (!rust_format_sub_shape(&shape, delta, true)) return std::nullopt;
    return cpp_shape(shape);
}

std::string Shape::to_string_with_newline(const Config& config) const {
    Indent offset_indent = indent;
    offset_indent.alignment = offset;
    return offset_indent.to_string_inner(config, 0);
}

// ---------------------------------------------------------------------------
// rewrite.rs / visitor.rs SnippetProvider / source_map.rs

std::string_view RewriteContext::snippet(Span span) const {
    auto s = snippet_provider->span_to_snippet(span);
    if (!s) panic("bad span", span.lo);
    return *s;
}

namespace {
size_t search_span(StrView source, StrView needle) {
    return find_uncommented({source.ptr, source.len}, {needle.ptr, needle.len}).value_or(SV_NPOS);
}

std::optional<uint32_t> source_position(std::string_view snippet, std::string_view needle,
                                        uint32_t base, bool last, bool after) {
    size_t offset;
    if (!rust_format_source_offset(text_view(snippet), text_view(needle), last, after, search_span, &offset))
        return std::nullopt;
    return base + static_cast<uint32_t>(offset);
}
}  // namespace

std::optional<uint32_t> SnippetProvider::opt_span_before(Span original, std::string_view needle) const {
    auto snippet = span_to_snippet(original);
    if (!snippet) return std::nullopt;
    return source_position(*snippet, needle, original.lo, false, false);
}

std::optional<uint32_t> SnippetProvider::opt_span_after(Span original, std::string_view needle) const {
    auto snippet = span_to_snippet(original);
    if (!snippet) return std::nullopt;
    return source_position(*snippet, needle, original.lo, false, true);
}

uint32_t SnippetProvider::span_after(Span original, std::string_view needle) const {
    auto pos = opt_span_after(original, needle);
    if (!pos) panic("bad span: `" + std::string(needle) + "`", original.lo);
    return *pos;
}

uint32_t SnippetProvider::span_before(Span original, std::string_view needle) const {
    auto pos = opt_span_before(original, needle);
    if (!pos) panic("bad span: `" + std::string(needle) + "`", original.lo);
    return *pos;
}

uint32_t SnippetProvider::span_after_last(Span original, std::string_view needle) const {
    auto snippet = span_to_snippet(original);
    if (!snippet) panic("bad span", original.lo);
    return *source_position(*snippet, needle, original.lo, true, true);
}

uint32_t SnippetProvider::span_before_last(Span original, std::string_view needle) const {
    auto snippet = span_to_snippet(original);
    if (!snippet) panic("bad span", original.lo);
    return *source_position(*snippet, needle, original.lo, true, false);
}

// ---------------------------------------------------------------------------
// skip.rs

void SkipNameContext::update(const SkipNameContext& other) {
    switch (rust_format_merge_skip_names(all, other.all)) {
    case RUST_FORMAT_SKIP_SET_ALL: skip_all(); break;
    case RUST_FORMAT_SKIP_MERGE_NAMES:
        if (this != &other) values.insert(other.values.begin(), other.values.end());
        break;
    default: break;
    }
}

namespace {
uint8_t skip_attribute(const std::vector<rust::PathSegment>& segments) {
    if (segments.size() < 2 || segments.size() > 3) return RUST_FORMAT_SKIP_NONE;
    const auto* third = segments.size() == 3 ? &segments[2] : nullptr;
    return rust_format_skip_attribute(segments.size(), text_view(segments[0].ident.name),
                                      text_view(segments[1].ident.name),
                                      third ? text_view(third->ident.name) : StrView{}, third && third->args);
}
}  // namespace

void SkipContext::update_with_attrs(const rust::ParseResult& pr, const rust::AttrVec& attrs) {
    for (const rust::Attribute& attr : attrs) {
        if (attr.is_doc_comment || !attr.path || attr.args.kind != rust::AttrArgs::Delimited ||
            attr.args.delim.delim != rust::DelimKind::Paren) continue;
        uint8_t category = skip_attribute(attr.path->segments);
        if (category != RUST_FORMAT_SKIP_MACROS && category != RUST_FORMAT_SKIP_ATTRIBUTES) continue;
        auto& target = category == RUST_FORMAT_SKIP_MACROS ? macros : attributes;
        if (target.all) continue;

        struct Context {
            const rust::ParseResult& parsed;
            std::vector<std::string> names;
        } context{pr, {}};
        bool valid = rust_format_skip_names(attr.args.delim.tok_lo, attr.args.delim.tok_hi,
            [](void* data, size_t index) -> uint8_t {
                switch (static_cast<Context*>(data)->parsed.tokens[index].kind) {
                case rust::Tok::Ident: return RUST_FORMAT_SKIP_IDENT;
                case rust::Tok::PathSep: return RUST_FORMAT_SKIP_PATH_SEP;
                case rust::Tok::Literal: return RUST_FORMAT_SKIP_LITERAL;
                case rust::Tok::Comma: return RUST_FORMAT_SKIP_COMMA;
                default: return RUST_FORMAT_SKIP_OTHER;
                }
            },
            [](void* data, size_t index) {
                auto& ctx = *static_cast<Context*>(data);
                const auto& token = ctx.parsed.tokens[index];
                ctx.names.push_back(token.raw ? "r#" + std::string(token.sym) : std::string(token.sym));
            }, &context);
        if (valid) target.extend(context.names);
    }
}

bool is_skip_attr(const std::vector<rust::PathSegment>& segments) {
    return skip_attribute(segments) != RUST_FORMAT_SKIP_NONE;
}

// ---------------------------------------------------------------------------
// spanned.rs

namespace {
Span with_attrs_lo_hi(const rust::AttrVec& attrs, uint32_t lo, uint32_t hi) {
    uint32_t start = rust_format_outer_attr_start(lo, attrs.size(), [](const void* data, size_t index,
                                                                     uint32_t* offset) {
        const auto& attr = (*static_cast<const rust::AttrVec*>(data))[index];
        *offset = attr.span.lo;
        return attr.style == rust::AttrStyle::Outer;
    }, &attrs);
    return mk_sp(start, hi);
}
}  // namespace

Span spanned(const rust::Item* x) { return with_attrs_lo_hi(x->attrs, x->span.lo, x->span.hi); }
Span spanned(const rust::Expr* x) { return with_attrs_lo_hi(x->attrs, x->span.lo, x->span.hi); }
Span spanned(const rust::ExprField* x) { return with_attrs_lo_hi(x->attrs, x->span.lo, x->span.hi); }
Span spanned(const rust::Local* x) { return with_attrs_lo_hi(x->attrs, x->span.lo, x->span.hi); }
Span spanned(const rust::WherePredicate* x) { return with_attrs_lo_hi(x->attrs, x->span.lo, x->span.hi); }

Span spanned(const rust::Stmt* x) {
    RustFormatSourceRange range = rust_format_stmt_range({x->span.lo, x->span.hi},
        static_cast<uint8_t>(x->kind), [](const void* opaque, uint8_t kind, uint32_t* lo) {
            const auto& stmt = *static_cast<const rust::Stmt*>(opaque);
            switch (kind) {
            case RUST_AST_STMT_Let: *lo = spanned(stmt.local).lo; return true;
            case RUST_AST_STMT_Item: *lo = spanned(stmt.item).lo; return true;
            case RUST_AST_STMT_Expr:
            case RUST_AST_STMT_Semi: *lo = spanned(stmt.expr).lo; return true;
            case RUST_AST_STMT_MacCall:
                if (stmt.mac->attrs.empty()) return false;
                *lo = stmt.mac->attrs[0].span.lo;
                return true;
            default:
                return false;
            }
        }, x);
    return {range.lo, range.hi};
}

Span spanned(const rust::Pat* x) { return x->span; }
Span spanned(const rust::Ty* x) { return x->span; }

Span spanned(const rust::Arm* x) {
    uint32_t lo = x->attrs.empty() ? x->pat->span.lo : x->attrs[0].span.lo;
    uint32_t hi = x->body ? x->body->span.hi : x->pat->span.hi;
    return with_attrs_lo_hi(x->attrs, lo, hi);
}

Span spanned(const rust::Param* x) {
    if (is_named_param(x)) return mk_sp(span_lo_for_param(x), x->ty->span.hi);
    return x->ty->span;
}

Span spanned(const rust::GenericParam* x) {
    const uint32_t* attribute_lo = x->attrs.empty() ? nullptr : &x->attrs[0].span.lo;
    const uint32_t* const_lo = x->kind == rust::GenericParam::Const ? &x->const_span.lo : nullptr;
    Span bound = x->bounds.empty() ? Span{} : x->bounds.back().span();
    const rust::Ty* type = x->kind == rust::GenericParam::Type ? x->default_ty :
                           x->kind == rust::GenericParam::Const ? x->const_ty : nullptr;
    Span type_span = type ? spanned(type) : Span{};
    RustFormatSourceRange range = rust_format_generic_param_range(
        {x->ident.span.lo, x->ident.span.hi}, attribute_lo, const_lo,
        x->bounds.empty() ? nullptr : &bound.hi, type ? &type_span.hi : nullptr);
    return {range.lo, range.hi};
}

Span spanned(const rust::FieldDef* x) { return with_attrs_lo_hi(x->attrs, x->span.lo, x->ty->span.hi); }

Span spanned(const rust::FnRetTy* x) { return x->ty ? x->ty->span : x->span; }

Span spanned(const rust::GenericArg* x) {
    switch (x->kind) {
    case rust::GenericArg::Lifetime: return x->lifetime.ident.span;
    case rust::GenericArg::Type: return spanned(x->ty);
    case rust::GenericArg::Const: return spanned(x->konst.value);
    }
    return Span();
}

Span spanned(const rust::GenericBound* x) { return x->span(); }

Span spanned(const rust::PreciseCapturingArg* x) { return x->is_lifetime ? x->lifetime.ident.span : x->path->span; }

// ---------------------------------------------------------------------------
// utils.rs

std::string_view rewrite_ident(const RewriteContext& ctx, const rust::Ident& ident) { return ctx.snippet(ident.span); }

size_t extra_offset(std::string_view text, Shape shape) {
    return rust_format_extra_offset(text_view(text), shape.used_width());
}

bool path_is_global(const rust::Path* path) {
    return path && !path->segments.empty() && path->segments[0].ident.name == "{{root}}";
}

namespace {
std::string take_text(Str& text) {
    std::string result(text.ptr ? text.ptr : "", text.len);
    str_free(&text);
    return result;
}

std::string spell_path(const RewriteContext& ctx, const rust::Path* path, bool source) {
    struct Context {
        const RewriteContext& rewrite;
        const rust::Path& path;
        bool source;
    } context{ctx, *path, source};
    Str out = STR_INIT;
    rust_format_path_spell(&out, path->segments.size(), [](const void* opaque, size_t index) {
        const auto& c = *static_cast<const Context*>(opaque);
        const rust::PathSegment& seg = c.path.segments[index];
        bool root = seg.ident.name == "{{root}}";
        return RustFormatPathSegment{
            text_view(seg.ident.name), c.source && !(index == 0 && root) ?
                text_view(rewrite_ident(c.rewrite, seg.ident)) : StrView{},
            !c.source && !root && seg.args ? text_view(c.rewrite.snippet(seg.args->span)) : StrView{}, seg.ident.raw,
        };
    }, &context, source);
    return take_text(out);
}
}  // namespace

std::string path_to_string(const RewriteContext& ctx, const rust::Path* path) {
    return spell_path(ctx, path, false);
}

bool is_same_visibility(const RewriteContext& ctx, const rust::Visibility& a, const rust::Visibility& b) {
    using K = rust::Visibility::Kind;
    if (a.kind == K::Restricted && b.kind == K::Restricted)
        return path_to_string(ctx, a.path) == path_to_string(ctx, b.path);
    return (a.kind == K::Public && b.kind == K::Public) || (a.kind == K::Inherited && b.kind == K::Inherited);
}

std::string format_visibility(const RewriteContext& ctx, const rust::Visibility& vis) {
    Str out = STR_INIT;
    switch (vis.kind) {
    case rust::Visibility::Public:
        rust_format_visibility_spell(&out, RUST_FORMAT_VIS_PUBLIC, {});
        break;
    case rust::Visibility::Restricted: {
        std::string path = spell_path(ctx, vis.path, true);
        rust_format_visibility_spell(&out, RUST_FORMAT_VIS_RESTRICTED, text_view(path));
        break;
    }
    case rust::Visibility::Inherited:
        break;
    }
    return take_text(out);
}

std::string format_impl_restriction(const RewriteContext& ctx, const rust::ImplRestriction& r) {
    if (!r.restricted) return "";
    std::string path = spell_path(ctx, r.path, true);
    Str out = STR_INIT;
    rust_format_impl_spell(&out, text_view(path), r.shorthand);
    return take_text(out);
}

static_assert(static_cast<uint8_t>(rust::CoroutineKind::None) == RUST_FORMAT_CORO_NONE);
static_assert(static_cast<uint8_t>(rust::CoroutineKind::Async) == RUST_FORMAT_CORO_ASYNC);
static_assert(static_cast<uint8_t>(rust::CoroutineKind::Gen) == RUST_FORMAT_CORO_GEN);
static_assert(static_cast<uint8_t>(rust::CoroutineKind::AsyncGen) == RUST_FORMAT_CORO_ASYNC_GEN);
static_assert(static_cast<uint8_t>(rust::Defaultness::Implicit) == RUST_FORMAT_DEFAULT_IMPLICIT);
static_assert(static_cast<uint8_t>(rust::Defaultness::Default) == RUST_FORMAT_DEFAULT_DEFAULT);
static_assert(static_cast<uint8_t>(rust::Defaultness::Final) == RUST_FORMAT_DEFAULT_FINAL);
static_assert(static_cast<uint8_t>(rust::Safety::Default) == RUST_FORMAT_SAFETY_DEFAULT);
static_assert(static_cast<uint8_t>(rust::Safety::Unsafe) == RUST_FORMAT_SAFETY_UNSAFE);
static_assert(static_cast<uint8_t>(rust::Safety::Safe) == RUST_FORMAT_SAFETY_SAFE);

const char* format_coro(const rust::CoroutineKind& k) { return rust_format_coro_word(k.kind); }
const char* format_constness(const rust::Constness& c) { return rust_format_const_word(c.yes, false); }
const char* format_constness_right(const rust::Constness& c) { return rust_format_const_word(c.yes, true); }
const char* format_defaultness(const rust::Defaultness& d) { return rust_format_default_word(d.kind); }
const char* format_safety(const rust::Safety& s) { return rust_format_safety_word(s.kind); }
const char* format_auto(bool is_auto) { return rust_format_auto_word(is_auto); }
const char* format_mutability(rust::Mutability m) {
    return rust_format_mutability_word(false, m == rust::Mutability::Mut);
}

std::pair<const char*, const char*> format_pinnedness_and_mutability(rust::Pinnedness p, rust::Mutability m) {
    bool pinned = p == rust::Pinnedness::Pinned;
    return {rust_format_pin_word(pinned), rust_format_mutability_word(pinned, m == rust::Mutability::Mut)};
}

std::string format_extern(const RewriteContext&, const rust::Extern& ext, bool explicit_abi) {
    Str out = STR_INIT;
    switch (ext.kind) {
    case rust::Extern::None:
        break;
    case rust::Extern::Implicit:
        rust_format_extern_spell(&out, RUST_FORMAT_ABI_IMPLICIT, {}, explicit_abi);
        break;
    case rust::Extern::Explicit:
        rust_format_extern_spell(&out, RUST_FORMAT_ABI_EXPLICIT, text_view(ext.abi.symbol), explicit_abi);
        break;
    }
    return take_text(out);
}

rust::AttrVec filter_attributes(const rust::AttrVec& attrs, rust::AttrStyle style) {
    struct Context {
        const rust::AttrVec& attrs;
        rust::AttrVec selected;
    } context{attrs, {}};
    rust_format_filter_attributes(attrs.size(), static_cast<uint8_t>(style),
        [](void* data, size_t index) {
            return static_cast<uint8_t>(static_cast<Context*>(data)->attrs[index].style);
        },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.selected.push_back(ctx.attrs[index]);
        }, &context);
    return std::move(context.selected);
}
rust::AttrVec inner_attributes(const rust::AttrVec& attrs) { return filter_attributes(attrs, rust::AttrStyle::Inner); }
rust::AttrVec outer_attributes(const rust::AttrVec& attrs) { return filter_attributes(attrs, rust::AttrStyle::Outer); }

bool is_single_line(std::string_view s) { return !contains(s, '\n'); }

bool first_line_contains_single_line_comment(std::string_view s) {
    return sv_find(rust_format_first_line(text_view(s)), SV_LIT("//"), 0) != SV_NPOS;
}

bool last_line_contains_single_line_comment(std::string_view s) {
    return sv_find(rust_format_last_content_line(text_view(s)), SV_LIT("//"), 0) != SV_NPOS;
}

bool is_attributes_extendable(std::string_view attrs_str) {
    return !contains(attrs_str, '\n') && !last_line_contains_single_line_comment(attrs_str);
}

size_t first_line_width(std::string_view s) { return rust_format_first_line_width(text_view(s)); }

size_t last_line_width(std::string_view s) { return rust_format_last_line_width(text_view(s)); }

size_t last_line_used_width(std::string_view s, size_t offset) {
    StrView line = rust_format_last_line(text_view(s));
    return rust_format_display_width(line) + (line.len == s.size() ? offset : 0);
}

size_t trimmed_last_line_width(std::string_view s) {
    StrView line = rust_format_last_line(text_view(s));
    return rust_format_display_width(rust_format_trim_end(rust_format_trim_start(line)));
}

bool last_line_extendable(std::string_view s) { return rust_format_last_line_extendable(text_view(s)); }

bool contains_skip(const RewriteContext& ctx, const rust::AttrVec& attrs) {
    struct Context {
        const RewriteContext& rewrite;
        std::string word;
    } context{ctx, {}};
    for (const rust::Attribute& attr : attrs) {
        if (attr.is_doc_comment) continue;
        if (rust_format_skip_meta(parse_meta(ctx, attr), [](void* data, const void* opaque) -> RustFormatSkipMeta {
            auto& c = *static_cast<Context*>(data);
            const auto& item = *static_cast<const MetaItem*>(opaque);
            if (item.kind == MetaItem::Word) {
                c.word = path_to_string(c.rewrite, item.path);
                return {text_view(c.word), nullptr};
            }
            if (item.kind == MetaItem::List && item.path->segments.size() == 1 &&
                item.path->segments[0].ident.name == "cfg_attr" && item.list.size() == 2 &&
                !item.list[1].is_lit) {
                return {{}, item.list[1].mi};
            }
            return {};
        }, &context)) return true;
    }
    return false;
}

bool semicolon_for_expr(const RewriteContext& ctx, const rust::Expr* expr) {
    return rust_format_trailing_semicolon(static_cast<RustAstExprKind>(expr->kind), ctx.is_macro_def,
                                          ctx.config->trailing_semicolon());
}

const rust::Expr* stmt_expr(const rust::Stmt* stmt) {
    return stmt->kind == rust::StmtKind::Expr ? stmt->expr : nullptr;
}

std::pair<size_t, size_t> count_lf_crlf(std::string_view input) {
    RustFormatNewlines counts = rust_format_count_lf_crlf(sv_make(input.data(), input.size()));
    return {counts.lf, counts.crlf};
}

size_t count_newlines(std::string_view input) {
    RustFormatNewlines counts = rust_format_count_lf_crlf(sv_make(input.data(), input.size()));
    return counts.lf + counts.crlf;
}

Opt wrap_str(std::string s, size_t max_width, Shape shape) {
    if (filtered_str_fits(s, max_width, shape)) return s;
    return std::nullopt;
}

const char* colon_spaces(const Config& /*config*/) { return ": "; }

namespace {
RustFormatExprView expression_view(const void* opaque) {
    const auto& node = *static_cast<const rust::Expr*>(opaque);
    return {node.lhs, node.rhs, node.kind == rust::ExprKind::Closure && node.closure ? node.closure->body : nullptr,
            static_cast<RustAstExprKind>(node.kind), node.yield_kind == rust::YieldKind::Prefix};
}
}  // namespace

const rust::Expr* left_most_sub_expr(const rust::Expr* e) {
    return static_cast<const rust::Expr*>(rust_format_leftmost_expr(e, expression_view));
}

bool starts_with_newline(std::string_view s) { return starts_with(s, "\n") || starts_with(s, "\r\n"); }

bool first_line_ends_with(std::string_view s, char c) {
    StrView line = rust_format_first_line(text_view(s));
    if (line.len < s.size() && line.len && line.ptr[line.len - 1] == '\r') --line.len;
    return line.len && line.ptr[line.len - 1] == c;
}

bool is_block_expr(const RewriteContext& ctx, const rust::Expr* expr, std::string_view repr) {
    return rust_format_is_block_expr(expr, text_view(repr), ctx.config->tab_spaces(), expression_view);
}

std::string remove_trailing_white_spaces(std::string_view text) {
    struct Context {
        std::string_view text;
        std::vector<ClassifiedChar> classes;
    } context{text, char_classes(text)};
    Str out = STR_INIT;
    str_reserve(&out, text.size());
    rust_format_remove_trailing_space(&out, context.classes.size(), [](const void* opaque, size_t index) {
        const auto& ctx = *static_cast<const Context*>(opaque);
        const ClassifiedChar& ch = ctx.classes[index];
        return RustFormatWhitespaceChar{text_view(ctx.text.substr(ch.pos, ch.len)), ch.ch,
                                         ch.kind == FullCodeCharKind::InString};
    }, &context);
    return take_text(out);
}

Opt trim_left_preserve_layout(std::string_view orig, Indent indent, const Config& config) {
    struct Context {
        std::vector<std::pair<FullCodeCharKind, std::string>> lines;
        bool modern;
    } context{line_classes(orig), config.style_edition() >= StyleEdition::E2024};

    Str out = STR_INIT;
    bool ok = rust_format_trim_left_layout(&out, context.lines.size(), indent.width(), config.tab_spaces(),
        [](const void* opaque, size_t index) {
            const auto& ctx = *static_cast<const Context*>(opaque);
            const auto& [kind, line] = ctx.lines[index];
            using Kind = FullCodeCharKind;
            bool preserve = kind == Kind::InString || (ctx.modern && kind == Kind::InStringCommented);
            bool string_content = preserve || kind == Kind::EndString ||
                                  (ctx.modern && kind == Kind::EndStringCommented);
            return RustFormatLayoutLine{text_view(line), preserve, string_content};
        }, &context);
    Opt result;
    if (ok) result.emplace(out.ptr, out.len);
    str_free(&out);
    return result;
}

bool indent_next_line(uint8_t full_code_char_kind, std::string_view /*line*/, const Config& config) {
    auto kind = static_cast<FullCodeCharKind>(full_code_char_kind);
    if (fcck_is_string(kind)) return false;  // format_strings = false
    if (config.style_edition() >= StyleEdition::E2024) return !fcck_is_commented_string(kind);
    return true;
}

bool is_empty_line(std::string_view s) { return trim_start(s).empty(); }

}  // namespace rustfmt
