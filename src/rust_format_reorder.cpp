// rust_format_reorder.cpp -- rustfmt's reorder.rs and sort.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// reorder.rs: `mod`, `extern crate` and `use` declarations are reordered in
// alphabetical order (reorder_imports = reorder_modules = true,
// group_imports = Preserve, imports_granularity = Preserve).
// sort.rs: version_sort, the style guide's natural sort.
#include "rust_format_imports.h"
#include "rust_format_reorder_core.h"

namespace rustfmt {

using imports::UseTree;

int version_sort(std::string_view a, std::string_view b) {
    return rust_format_version_compare(sv_make(a.data(), a.size()), sv_make(b.data(), b.size()));
}

namespace {

int compare_items(const rust::Item* a, const rust::Item* b, const RewriteContext& ctx) {
    using Kind = rust::ItemKind;
    if (a->kind != b->kind || (a->kind != Kind::Mod && a->kind != Kind::ExternCrate)) {
        panic("internal error: entered unreachable code");
    }
    auto name = [](const rust::Item& item) {
        bool aliased = item.kind == Kind::ExternCrate && item.has_orig_name;
        return RustFormatDeclName{
            sv_make(item.ident.name.data(), item.ident.name.size()),
            aliased ? sv_make(item.orig_name.name.data(), item.orig_name.name.size()) : StrView{},
            aliased,
        };
    };
    return rust_format_compare_declarations(name(*a), name(*b), ctx.config->style_edition() > StyleEdition::E2024);
}

RewriteResult wrap_reorderable_items(const RewriteContext& ctx, const std::vector<ListItem>& list_items,
                                     Shape shape) {
    ListFormatting fmt(shape, *ctx.config);
    fmt.separator("").align_comments(false);
    return write_list(list_items, fmt);
}

RewriteResult rewrite_reorderable_item(const RewriteContext& ctx, const rust::Item* item, Shape shape) {
    switch (item->kind) {
    case rust::ItemKind::ExternCrate: return rewrite_extern_crate(ctx, item, shape);
    case rust::ItemKind::Mod: return rewrite_mod(ctx, item, shape);
    default: return Err(RewriteError::unknown());
    }
}

/// Rewrite a list of items with reordering and/or regrouping. Every item
/// in `items` must have the same `ast::ItemKind`.
RewriteResult rewrite_reorderable_or_regroupable_items(const RewriteContext& ctx,
                                                       const std::vector<const rust::Item*>& reorderable_items,
                                                       Shape shape, Span span) {
    if (reorderable_items[0]->kind == rust::ItemKind::Use) {
        struct UsesContext {
            const RewriteContext& rewrite;
            const std::vector<const rust::Item*>& original;
            Shape shape;
            Span span;
            std::vector<UseTree> normalized;
            std::vector<ListItem> items;
        } uses{ctx, reorderable_items, shape, span, {}, {}};
        static constexpr RustFormatReorderUses ops{
            [](void* data, size_t index) {
                auto& u = *static_cast<UsesContext*>(data);
                auto tree = UseTree::from_ast_with_normalization(u.rewrite, u.original[index]);
                if (!tree) return false;
                u.normalized.push_back(std::move(*tree));
                return true;
            },
            [](void* data, size_t count) {
                auto& u = *static_cast<UsesContext*>(data);
                auto comments = itemize_list(*u.rewrite.snippet_provider, count, "", ";",
                    [&](size_t i) { return u.normalized[i].span_().lo; },
                    [&](size_t i) { return u.normalized[i].span_().hi; },
                    [](size_t) { return RewriteResult(std::string()); }, u.span.lo, u.span.hi, false);
                for (size_t i = 0; i < comments.size(); ++i) u.normalized[i].list_item = std::move(comments[i]);
                u.items.reserve(count);
            },
            [](void* data) { imports::sort_use_trees(static_cast<UsesContext*>(data)->normalized); },
            [](void* data, size_t index, size_t width, size_t prefix) {
                auto& u = *static_cast<UsesContext*>(data);
                UseTree& tree = u.normalized[index];
                Shape nested = u.shape.add_offset(prefix);
                nested.width = width;
                RewriteResult rewritten = tree.rewrite_top_level(u.rewrite, nested);
                ListItem item = tree.list_item ? std::move(*tree.list_item) : ListItem{};
                item.item = std::move(rewritten);
                u.items.push_back(std::move(item));
            },
        };
        size_t failed_width;
        if (!rust_format_prepare_uses(reorderable_items.size(), shape.width, &ops, &uses, &failed_width)) {
            return Err(RewriteError::exceeds({failed_width, span}));
        }
        if (uses.items.empty()) return RewriteResult(std::string());
        Shape nested = shape.add_offset(4);
        nested.width -= 5;
        return wrap_reorderable_items(ctx, uses.items, nested);
    }

    std::vector<ListItem> list_items = itemize_list(
        *ctx.snippet_provider, reorderable_items.size(), "", ";",
        [&](size_t i) { return spanned(reorderable_items[i]).lo; },
        [&](size_t i) { return spanned(reorderable_items[i]).hi; },
        [&](size_t i) { return rewrite_reorderable_item(ctx, reorderable_items[i], shape); }, span.lo, span.hi,
        false);

    struct SortContext {
        const std::vector<const rust::Item*>& items;
        const RewriteContext& rewrite;
    } sort_context{reorderable_items, ctx};
    std::vector<size_t> order(std::min(list_items.size(), reorderable_items.size()));
    rust_format_sort_indices(order.data(), order.size(), [](const void* opaque, size_t left, size_t right) {
        const auto& c = *static_cast<const SortContext*>(opaque);
        return compare_items(c.items[left], c.items[right], c.rewrite);
    }, &sort_context);

    std::vector<ListItem> item_vec;
    item_vec.reserve(order.size());
    for (size_t i : order) item_vec.push_back(std::move(list_items[i]));

    return wrap_reorderable_items(ctx, item_vec, shape);
}

/// attr::contains_name(&item.attrs, sym::macro_use)
bool contains_macro_use_attr(const rust::Item* item) {
    for (const rust::Attribute& a : item->attrs) {
        if (a.is_doc_comment || a.path == nullptr) continue;
        if (a.path->segments.size() == 1 && a.path->segments[0].ident.name == "macro_use") return true;
    }
    return false;
}

}  // namespace

void visit_items_with_reordering(FmtVisitor& v, const std::vector<const rust::Item*>& items) {
    struct Context {
        FmtVisitor& visitor;
        const std::vector<const rust::Item*>& items;
    } context{v, items};
    static constexpr RustFormatReorderOps ops{
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            const rust::Item* item = ctx.items[index];
            bool macro_use = contains_macro_use_attr(item);
            bool skip = contains_skip(ctx.visitor.get_context(), item->attrs);
            return RustFormatReorderItem{static_cast<RustAstItemKind>(item->kind),
                                         item->kind == rust::ItemKind::Mod && is_mod_decl(item), macro_use, skip};
        },
        [](void* data, size_t index) {
            Span span = spanned(static_cast<Context*>(data)->items[index]);
            return RustFormatReorderRange{span.lo, span.hi};
        },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.visitor.visit_item(ctx.items[index]);
        },
        [](void* data, size_t first, size_t end, RustFormatReorderRange range) {
            auto& ctx = *static_cast<Context*>(data);
            const auto begin = ctx.items.begin();
            std::vector<const rust::Item*> group(begin + static_cast<std::ptrdiff_t>(first),
                                                 begin + static_cast<std::ptrdiff_t>(end));
            Span span = mk_sp(range.lo, range.hi);
            RewriteResult out = rewrite_reorderable_or_regroupable_items(ctx.visitor.get_context(), group,
                                                                         ctx.visitor.shape(), span);
            ctx.visitor.push_rewrite(span, out.opt());
        },
    };
    std::string_view source = v.snippet_provider->entire_snippet();
    rust_format_reorder_items(items.size(), sv_make(source.data(), source.size()),
                              v.config->reorder_imports(), v.config->reorder_modules(), &ops, &context);
}

}  // namespace rustfmt
