// rust_format_imports.cpp -- rustfmt's imports.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// imports.rs translates each `use` tree into its own representation
// (UseTree / UseSegment, see rust_format_imports.h), normalises it, orders it
// and prints it back. Only the default config is ported: imports_granularity
// = Preserve (so the flatten / merge machinery is never reached),
// group_imports = Preserve, imports_layout = Mixed, imports_indent = Block.
#include "rust_format_imports.h"
#include "rust_format_use_order.h"
#include "rust_format_reorder_core.h"

namespace rustfmt {

using imports::UseSegment;
using imports::UseSegmentKindTag;
using imports::UseTree;

namespace {

StrView use_text(std::string_view text) { return sv_make(text.data(), text.size()); }
std::string take_use_text(Str& out) {
    std::string text(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return text;
}

RustFormatUseSegment use_segment(const UseSegment& segment) {
    return {use_text(segment.ident), segment.alias ? use_text(*segment.alias) : StrView{},
            &segment.list, segment.list.size(), static_cast<uint8_t>(segment.tag),
            static_cast<uint8_t>(segment.style_edition), segment.style_edition >= StyleEdition::E2024};
}

static_assert(static_cast<uint8_t>(UseSegmentKindTag::Ident) == RUST_USE_IDENT);
static_assert(static_cast<uint8_t>(UseSegmentKindTag::Slf) == RUST_USE_SELF);
static_assert(static_cast<uint8_t>(UseSegmentKindTag::Super) == RUST_USE_SUPER);
static_assert(static_cast<uint8_t>(UseSegmentKindTag::Crate) == RUST_USE_CRATE);
static_assert(static_cast<uint8_t>(UseSegmentKindTag::Glob) == RUST_USE_GLOB);
static_assert(static_cast<uint8_t>(UseSegmentKindTag::List) == RUST_USE_LIST);

constexpr RustFormatUseOrder use_order{
    [](const void* path, size_t index) {
        return use_segment((*static_cast<const std::vector<UseSegment>*>(path))[index]);
    },
    [](const void* list, size_t index) {
        const auto& tree = (*static_cast<const std::vector<UseTree>*>(list))[index];
        return RustFormatUsePath{&tree.path, tree.path.size()};
    },
};

/// `ast::Path::is_global`: the first segment is `{{root}}` (kw::PathRoot).
bool path_is_global_(const rust::Path* path) {
    return path != nullptr && !path->segments.empty() && path->segments[0].ident.name == "{{root}}";
}

/// ast::UseTree::hi_span (rustc_ast).
Span hi_span(const rust::UseTree* a) {
    switch (a->kind) {
    case rust::UseTree::Simple: return a->has_rename ? a->rename.span : a->prefix->span;
    case rust::UseTree::Nested: return a->nested_span;
    case rust::UseTree::Glob: return a->glob_span;
    }
    return a->span;
}

UseSegment make_segment(UseSegmentKindTag tag, std::string ident, std::optional<std::string> alias,
                        StyleEdition style_edition) {
    UseSegment s;
    s.tag = tag;
    s.ident = std::move(ident);
    s.alias = std::move(alias);
    s.style_edition = style_edition;
    return s;
}

// UseSegment::from_path_segment
std::optional<UseSegment> from_path_segment(const RewriteContext& ctx, const rust::PathSegment& path_seg,
                                            bool modsep) {
    std::string_view name = rewrite_ident(ctx, path_seg.ident);
    if (name.empty()) return std::nullopt;
    auto tag = static_cast<UseSegmentKindTag>(rust_format_use_name_tag(use_text(name)));
    std::string ident;
    if (tag == UseSegmentKindTag::Ident) ident = std::string(modsep ? "::" : "") + std::string(name);
    return make_segment(tag, std::move(ident), std::nullopt, ctx.config->style_edition());
}

RewriteResult exceeds(Shape shape, Span span) { return Err(RewriteError::exceeds(shape.exceeds(span))); }

RewriteResult rewrite_nested_use_tree(const RewriteContext& ctx, const std::vector<UseTree>& use_tree_list,
                                      Shape shape) {
    struct Context {
        const RewriteContext& rewrite;
        const std::vector<UseTree>& trees;
        std::vector<ListItem> items;
        RewriteResult failure;
    } context{ctx, use_tree_list, {}, Err(RewriteError::unknown())};
    static constexpr RustFormatNestedUseOps ops{
        [](const void* data, size_t index) {
            return static_cast<const Context*>(data)->trees[index].list_item.has_value();
        },
        [](void* data, size_t index, RustFormatShape nested, bool defer_error) {
            auto& c = *static_cast<Context*>(data);
            const auto& tree = c.trees[index];
            Shape inner{nested.width, Indent(nested.indent.block, nested.indent.alignment), nested.offset};
            RewriteResult text = tree.rewrite_result(c.rewrite, inner);
            if (defer_error) {
                ListItem item = *tree.list_item;
                item.item = std::move(text);
                c.items.push_back(std::move(item));
            } else if (text) {
                c.items.push_back(ListItem::from_str(std::move(*text)));
            } else {
                c.failure = std::move(text);
                return false;
            }
            return true;
        },
        [](const void* data, size_t index) {
            const auto& path = static_cast<const Context*>(data)->trees[index].path;
            return !path.empty() && path.back().tag == UseSegmentKindTag::List;
        },
        [](const void* data, size_t index) {
            const auto& item = static_cast<const Context*>(data)->items[index];
            return RustFormatListMeasure{item.item ? use_text(*item.item) : StrView{},
                                         item.pre_comment ? use_text(*item.pre_comment) : StrView{},
                                         item.post_comment ? use_text(*item.post_comment) : StrView{}};
        },
    };
    context.items.reserve(use_tree_list.size());
    RustFormatShape outer{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatNestedUseLayout layout;
    if (!rust_format_prepare_nested_uses(outer, ctx.config->max_width(), ctx.config->tab_spaces(),
                                         use_tree_list.size(), &ops, &context, &layout)) {
        return std::move(context.failure);
    }
    const auto& nested = layout.shape;
    Shape nested_shape{nested.width, Indent(nested.indent.block, nested.indent.alignment), nested.offset};
    DefinitiveListTactic tactic{static_cast<DefinitiveListTacticKind>(layout.tactic), 0};

    // imports_indent = Block
    bool ends_with_newline = tactic != DefinitiveListTactic::Horizontal();
    // trailing_comma = Vertical
    SeparatorTactic trailing_separator = ends_with_newline ? SeparatorTactic::Vertical : SeparatorTactic::Never;
    ListFormatting fmt(nested_shape, *ctx.config);
    fmt.tactic(tactic)
        .trailing_separator(trailing_separator)
        .ends_with_newline(ends_with_newline)
        .preserve_newline(true)
        .nested(layout.nested);

    RewriteResult list_str_r = write_list(context.items, fmt);
    if (!list_str_r) return list_str_r;
    const std::string& list_str = *list_str_r;

    std::string inner = nested_shape.indent.to_string(*ctx.config);
    std::string outer_indent = shape.indent.to_string(*ctx.config);
    Str out = STR_INIT;
    rust_format_wrap_use_list(&out, use_text(list_str), use_text(inner), use_text(outer_indent), layout.width,
                              tactic == DefinitiveListTactic::Vertical());
    return take_use_text(out);
}

}  // namespace

/// path_to_imported_ident: the last segment's ident (`Ordering` for
/// `std::cmp::Ordering`, `self` for `std::cmp::self`).
static const rust::Ident& path_to_imported_ident(const rust::Path* path) {
    if (path == nullptr || path->segments.empty()) panic("path_to_imported_ident: empty path");
    return path->segments.back().ident;
}

namespace imports {

// ---------------------------------------------------------------------------
// UseSegment

std::string UseSegment::to_string() const {
    Str out = STR_INIT;
    rust_format_spell_use_segment(&out, use_segment(*this), &use_order);
    return take_use_text(out);
}

bool UseSegment::operator==(const UseSegment& o) const {
    return rust_format_equal_use_segment(use_segment(*this), use_segment(o), &use_order);
}

// impl Ord for UseSegment
int UseSegment::cmp(const UseSegment& other) const {
    return rust_format_compare_use_segment(use_segment(*this), use_segment(other), &use_order);
}

// ---------------------------------------------------------------------------
// UseTree

Span UseTree::span_() const {
    uint32_t lo = span.lo;
    if (attrs != nullptr && !attrs->empty()) lo = attrs->front().span.lo;
    return mk_sp(lo, span.hi);
}

std::string UseTree::to_string() const {
    Str out = STR_INIT;
    rust_format_spell_use_path(&out, {&path, path.size()}, &use_order);
    return take_use_text(out);
}

// impl Ord for UseTree
int UseTree::cmp(const UseTree& other) const {
    return rust_format_compare_use_path({&path, path.size()}, {&other.path, other.path.size()}, &use_order);
}

bool UseTree::operator==(const UseTree& other) const {
    return rust_format_equal_use_path({&path, path.size()}, {&other.path, other.path.size()}, &use_order);
}

// Rewrite use tree with `use ` and a trailing `;`.
RewriteResult UseTree::rewrite_top_level(const RewriteContext& ctx, Shape shape) const {
    std::string vis = visibility != nullptr ? format_visibility(ctx, *visibility) : std::string();
    std::optional<Shape> s = shape.offset_left(vis.size());
    if (!s) return exceeds(shape, span_());
    RewriteResult r = rewrite_result(ctx, *s);
    if (!r) return r;
    Str statement = STR_INIT;
    rust_format_spell_use_statement(&statement, use_text(vis), use_text(*r));
    std::string use_str = take_use_text(statement);
    if (attrs != nullptr && !attrs->empty()) {
        RewriteResult attr_str = rewrite_attrs(ctx, *attrs, shape);
        if (!attr_str) return attr_str;
        uint32_t lo = attrs->back().span.hi;
        uint32_t hi = span.lo;
        Span sp = mk_sp(lo, hi);

        bool allow_extend = rust_format_inline_use_attribute(
            attrs->size(), attrs->front().is_doc_comment, ctx.config->inline_attribute_width(),
            use_text(*attr_str), use_text(use_str));
        return combine_strs_with_missing_comments(ctx, *attr_str, use_str, sp, shape, allow_extend);
    }
    return use_str;
}

// FIXME: Use correct span? (rustfmt): the span of a reconstructed tree is not
// used for comments afterwards.
UseTree UseTree::from_path(std::vector<UseSegment> p, Span sp) {
    UseTree t;
    t.path = std::move(p);
    t.span = sp;
    return t;
}

std::optional<UseTree> UseTree::from_ast_with_normalization(const RewriteContext& ctx, const rust::Item* item) {
    if (item->kind != rust::ItemKind::Use) return std::nullopt;
    return from_ast(ctx, item->use_tree, std::nullopt, &item->vis, item->span.lo,
                    item->attrs.empty() ? nullptr : &item->attrs)
        .normalize();
}

UseTree UseTree::from_ast(const RewriteContext& ctx, const rust::UseTree* a, std::optional<ListItem> list_item,
                          const rust::Visibility* visibility, std::optional<uint32_t> opt_lo,
                          const rust::AttrVec* attrs) {
    DepthGuard g(*ctx.state);
    Span sp = opt_lo ? mk_sp(*opt_lo, hi_span(a).hi) : a->span;
    UseTree result;
    result.span = sp;
    result.list_item = std::move(list_item);
    result.visibility = visibility;
    result.attrs = attrs;

    const rust::Path* prefix = a->prefix;
    const bool leading_modsep = ctx.config->edition() >= rust::Edition::E2018 && path_is_global_(prefix);

    bool modsep = leading_modsep;

    for (const rust::PathSegment& p : prefix->segments) {
        if (std::optional<UseSegment> use_segment = from_path_segment(ctx, p, modsep)) {
            result.path.push_back(std::move(*use_segment));
            modsep = false;
        }
    }

    const StyleEdition style_edition = ctx.config->style_edition();

    switch (a->kind) {
    case rust::UseTree::Glob:
        // in case of a global path and the glob starts at the root, e.g., "::*"
        if (prefix->segments.size() == 1 && leading_modsep)
            result.path.push_back(make_segment(UseSegmentKindTag::Ident, "", std::nullopt, style_edition));
        result.path.push_back(make_segment(UseSegmentKindTag::Glob, "", std::nullopt, style_edition));
        break;
    case rust::UseTree::Nested: {
        // Extract comments between nested use items.
        // This needs to be done before sorting use items.
        const std::vector<rust::UseTree*>& list = a->items;
        std::vector<ListItem> items = itemize_list(
            *ctx.snippet_provider, list.size(), "}", ",",
            [&](size_t i) { return list[i]->prefix->span.lo; }, [&](size_t i) { return hi_span(list[i]).hi; },
            [](size_t) { return RewriteResult(std::string()); },  // We only need comments for now.
            ctx.snippet_provider->span_after(a->span, "{"), hi_span(a).hi, false);

        // in case of a global path and the nested list starts at the root,
        // e.g., "::{foo, bar}"
        if (prefix->segments.size() == 1 && leading_modsep)
            result.path.push_back(make_segment(UseSegmentKindTag::Ident, "", std::nullopt, style_edition));
        UseSegment seg = make_segment(UseSegmentKindTag::List, "", std::nullopt, style_edition);
        size_t n = list.size() < items.size() ? list.size() : items.size();
        seg.list.reserve(n);
        for (size_t i = 0; i < n; i++)
            seg.list.push_back(from_ast(ctx, list[i], std::move(items[i]), nullptr, std::nullopt, nullptr));
        result.path.push_back(std::move(seg));
        break;
    }
    case rust::UseTree::Simple: {
        // If the path has leading double colons and is composed of only 2 segments, then we
        // bypass the call to path_to_imported_ident which would get only the ident and
        // lose the path root, e.g., `that` in `::that`.
        // The span of `a.prefix` contains the leading colons.
        std::string name;
        if (prefix->segments.size() == 2 && leading_modsep)
            name = std::string(ctx.snippet(prefix->span));
        else
            name = std::string(rewrite_ident(ctx, path_to_imported_ident(prefix)));
        std::optional<std::string> alias;
        if (a->has_rename) {
            const rust::Ident& ident = a->rename;
            switch (rust_format_use_alias_action(use_text(path_to_imported_ident(prefix).name),
                                                        use_text(ident.name))) {
            case RUST_USE_ALIAS_UNDERSCORE: alias = "_"; break;
            case RUST_USE_ALIAS_EXPLICIT: alias = std::string(rewrite_ident(ctx, ident)); break;
            default: break;
            }
        }
        auto tag = static_cast<UseSegmentKindTag>(rust_format_use_name_tag(use_text(name)));
        UseSegment segment =
            make_segment(tag, tag == UseSegmentKindTag::Ident ? std::move(name) : std::string(), std::move(alias),
                         style_edition);

        // `name` is already in result.
        if (!result.path.empty()) result.path.pop_back();
        result.path.push_back(std::move(segment));
        break;
    }
    }
    return result;
}

// Do the adjustments that rustfmt does elsewhere to use paths.
UseTree UseTree::normalize() && {
    if (path.empty()) panic("Empty use tree?");
    UseSegment last = std::move(path.back());
    path.pop_back();
    std::optional<RustFormatUseSegment> previous;
    if (!path.empty()) previous = use_segment(path.back());
    bool sole_list = last.tag == UseSegmentKindTag::List && last.list.size() == 1;
    bool sole_self = sole_list && last.list[0].to_string() == "self";
    bool sole_comment = sole_list && last.list[0].has_comment();
    switch (rust_format_use_normalize(use_segment(last), previous ? &*previous : nullptr,
                                      attrs != nullptr, visibility != nullptr, sole_self, sole_comment)) {
    case RUST_USE_CLEAR:
        path.clear();
        return std::move(*this);
    case RUST_USE_DROP_LAST:
        return std::move(*this);
    case RUST_USE_MOVE_ALIAS:
        path.back().alias = std::move(last.alias);
        return std::move(*this);
    case RUST_USE_FLATTEN_LIST:
        for (const UseSegment& seg : last.list[0].path) path.push_back(seg);
        return std::move(*this).normalize();
    case RUST_USE_NORMALIZE_LIST: {
        std::vector<UseTree> list;
        list.reserve(last.list.size());
        for (UseTree& t : last.list) list.push_back(std::move(t).normalize());
        sort_use_trees(list);
        dedup_use_trees(list);
        last = make_segment(UseSegmentKindTag::List, "", std::nullopt, last.style_edition);
        last.list = std::move(list);
        break;
    }
    default:
        break;
    }

    path.push_back(std::move(last));
    return std::move(*this);
}

bool UseTree::has_comment() const { return list_item && list_item->has_comment(); }

// impl Rewrite for UseTree: does NOT format attributes and visibility or add a trailing `;`.
RewriteResult UseTree::rewrite_result(const RewriteContext& ctx, Shape shape) const {
    DepthGuard g(*ctx.state);
    struct Context {
        const RewriteContext& rewrite;
        RewriteResult failed;
    } context{ctx, Err(RewriteError::unknown())};
    RustFormatShape c_shape{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    Str out = STR_INIT;
    uint8_t status = rust_format_render_use_path(&out, {&path, path.size()}, &use_order, &c_shape,
        [](void* opaque, const void* list, RustFormatShape inner, Str* render) {
            auto& c = *static_cast<Context*>(opaque);
            Shape nested{inner.width, Indent(inner.indent.block, inner.indent.alignment), inner.offset};
            RewriteResult text = rewrite_nested_use_tree(c.rewrite, *static_cast<const std::vector<UseTree>*>(list),
                                                         nested);
            if (!text) {
                c.failed = std::move(text);
                return false;
            }
            str_append(render, use_text(*text));
            return true;
        }, &context);
    if (status == RUST_USE_RENDER_OK) return take_use_text(out);
    str_free(&out);
    if (status == RUST_USE_RENDER_WIDTH) {
        return Err(RewriteError::exceeds({c_shape.width, span_()}));
    }
    return std::move(context.failed);
}

void sort_use_trees(std::vector<UseTree>& v) {
    if (v.size() < 2) return;
    // Preserve the existing stable-sort behavior for longer lists whose alias ordering can be inconsistent.
    size_t order[20];
    if (v.size() > sizeof(order) / sizeof(order[0])) {
        std::stable_sort(v.begin(), v.end(), [](const UseTree& a, const UseTree& b) { return a.cmp(b) < 0; });
        return;
    }
    rust_format_sort_indices(order, v.size(), [](const void* data, size_t a, size_t b) {
        const auto& items = *static_cast<const std::vector<UseTree>*>(data);
        return items[a].cmp(items[b]);
    }, &v);
    std::vector<UseTree> sorted;
    sorted.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) sorted.push_back(std::move(v[order[i]]));
    v = std::move(sorted);
}

void dedup_use_trees(std::vector<UseTree>& v) {
    size_t count = rust_format_dedup_uses(v.size(), [](const void* data, size_t a, size_t b) {
        const auto& items = *static_cast<const std::vector<UseTree>*>(data);
        return items[a] == items[b];
    }, [](void* data, size_t to, size_t from) {
        auto& items = *static_cast<std::vector<UseTree>*>(data);
        items[to] = std::move(items[from]);
    }, &v);
    v.erase(v.begin() + static_cast<std::ptrdiff_t>(count), v.end());
}

}  // namespace imports

// FmtVisitor::format_import
void format_import(FmtVisitor& v, const rust::Item* item) {
    Span span = spanned(item);
    Shape shape = v.shape();
    RewriteContext ctx = v.get_context();
    Opt rw = UseTree::from_ast(ctx, item->use_tree, std::nullopt, &item->vis, item->span.lo, &item->attrs)
                 .rewrite_top_level(ctx, shape)
                 .opt();
    static constexpr RustFormatUseVisitor visitor{
        [](void* data, uint32_t end, bool indent) {
            auto& fmt = *static_cast<FmtVisitor*>(data);
            if (indent) fmt.format_missing_with_indent(end);
            else fmt.format_missing(end);
        },
        [](void* data) {
            auto& fmt = *static_cast<FmtVisitor*>(data);
            if (!fmt.buffer.empty() && fmt.buffer.back() == '\n') {
                fmt.buffer.pop_back();
                --fmt.line_number;
            }
        },
        [](void* data, StrView text) { static_cast<FmtVisitor*>(data)->push_str({text.ptr, text.len}); },
        [](void* data, uint32_t end) { static_cast<FmtVisitor*>(data)->last_pos = end; },
    };
    StrView gap{};
    if (rw && rw->empty()) gap = use_text(v.snippet(mk_sp(v.last_pos, span.lo)));
    rust_format_visit_use(span.lo, span.hi, v.last_pos, gap, rw ? use_text(*rw) : StrView{}, &visitor, &v);
}

}  // namespace rustfmt
