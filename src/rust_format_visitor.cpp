// rust_format_visitor.cpp -- rustfmt's visitor.rs: FmtVisitor, which walks
// the items and statements of a module / block and pushes their rewrites
// (and the missing spans between them) into its buffer.
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// rustfmt's `Module` is the crate here: out-of-line `mod x;` files are never
// followed. file_lines is "all", so out_of_file_lines_range! is always false
// and skip_out_of_file_lines_range_visitor! never fires.
#include "rust_format_internal.h"
#include "rust_format_visitor_core.h"
#include "rust_format_comment_scan.h"

namespace rustfmt {

namespace {

Span next_span(const FmtVisitor& v, uint32_t hi) { return mk_sp(v.last_pos, hi); }

// FmtVisitor::with_context: a fresh context whose macro_rewrite_failure is
// folded back into the visitor.
template <class F>
auto with_context(FmtVisitor& v, F f) {
    RewriteContext ctx = v.get_context();
    auto result = f(ctx);
    v.macro_rewrite_failure |= ctx.macro_rewrite_failure;
    return result;
}

StrView visitor_text(std::string_view text) { return sv_make(text.data(), text.size()); }

Span mac_span(const rust::MacCall* mac) { return mac->path->span.to(mac->args.span()); }

void push_rewrite_inner(FmtVisitor& v, Span span, Opt rewrite) {
    StrView text = rust_format_visitor_rewrite_text(
        rewrite ? visitor_text(*rewrite) : StrView{}, rewrite ? StrView{} : visitor_text(v.snippet(span)));
    v.push_str({text.ptr ? text.ptr : "", text.len});
    v.last_pos = span.hi;
}

void visit_mac(FmtVisitor& v, const rust::MacCall* mac, MacroPosition pos) {
    Span mspan = mac_span(mac);
    // 1 = ;
    Shape shape = v.shape().saturating_sub_width(1);
    Opt rewrite =
        with_context(v, [&](const RewriteContext& ctx) { return rewrite_macro(mac, ctx, shape, pos, mspan).opt(); });
    // As of v638 of the rustc-ap-* crates, the associated span no longer includes
    // the trailing semicolon. This determines the correct span to ensure scenarios
    // with whitespace between the delimiters and trailing semi (i.e. `foo!(abc)     ;`)
    // are formatted correctly.
    Span span = mspan;
    Delimiter style = macro_style(mac, v.get_context());
    if ((style == Delimiter::Bracket || style == Delimiter::Parenthesis) && pos == MacroPosition::Item) {
        Span search_span = mk_sp(mspan.hi, v.snippet_provider->end_pos());
        uint32_t hi = v.snippet_provider->span_before(search_span, ";");
        span = mk_sp(mspan.lo, hi + 1);
        if (rewrite && rust_format_visitor_macro_needs_semicolon(visitor_text(*rewrite))) *rewrite += ";";
    }

    v.push_rewrite(span, std::move(rewrite));
}

void check_comment_scan(uint8_t status) {
    switch (status) {
    case RUST_SCAN_DONE: return;
    case RUST_SCAN_BAD_DEPTH: panic("comment.rs: CharClasses BlockComment(0)");
    case RUST_SCAN_BAD_OPEN: panic("comment.rs: CharClasses BlockCommentOpening");
    default: panic("comment.rs: CharClasses BlockCommentClosing");
    }
}

// Remove spaces between the opening brace and the first statement or the inner attribute
// of the block.
void trim_spaces_after_opening_brace(FmtVisitor& v, const rust::Block* b, const rust::AttrVec* inner_attrs) {
    if (b->stmts.empty()) return;
    const rust::Stmt* first_stmt = b->stmts.front();
    uint32_t hi = spanned(StmtW::from_ast_node(first_stmt, false)).lo;
    if (inner_attrs) {
        rust::AttrVec inner = inner_attributes(*inner_attrs);
        if (!inner.empty()) hi = inner.front().span.lo;
    }
    Span missing_span = next_span(v, hi);
    size_t newline = 0;
    check_comment_scan(rust_format_visitor_open_block(visitor_text(v.snippet(missing_span)), &newline));
    v.last_pos += static_cast<uint32_t>(newline);
}

void close_block(FmtVisitor& v, Span span, bool unindent_comment) {
    const Config& config = *v.config;
    static constexpr RustFormatCloseBlockOps ops{
        [](void* data, StrView text) {
            static_cast<FmtVisitor*>(data)->push_str({text.ptr ? text.ptr : "", text.len});
        },
        [](void* data, RustFormatIndent indent) {
            auto& visitor = *static_cast<FmtVisitor*>(data);
            visitor.push_str(Indent(indent.block, indent.alignment).to_string_with_newline(*visitor.config));
        },
        [](void* data, StrView text, RustFormatShape shape) {
            auto& visitor = *static_cast<FmtVisitor*>(data);
            Shape inner{shape.width, Indent(shape.indent.block, shape.indent.alignment), shape.offset};
            std::string_view original(text.ptr ? text.ptr : "", text.len);
            RewriteResult result = rewrite_comment(original, false, inner, *visitor.config);
            visitor.push_str(result ? std::string_view(*result) : original);
        },
        [](const void* data) { return last_line_width(static_cast<const FmtVisitor*>(data)->buffer); },
    };
    RustFormatIndent indent{v.block_indent.block_indent, v.block_indent.alignment};
    RustFormatCloseBlock options{config.tab_spaces(), config.max_width(), config.comment_width(), unindent_comment,
                                 config.style_edition() >= StyleEdition::E2024};
    check_comment_scan(rust_format_visitor_close_block(visitor_text(v.snippet(span)), &indent, options, &ops, &v));
    v.block_indent = Indent(indent.block, indent.alignment);
}

bool unindent_comment_on_closing_brace(const FmtVisitor& v, const rust::Block* b) {
    return v.is_if_else_block && !b->stmts.empty();
}

void visit_stmt(FmtVisitor& v, const StmtW& stmt, bool include_empty_semi) {
    Span stmt_span = spanned(stmt);
    if (stmt.is_empty()) {
        StrView comment;
        bool newline = false;
        switch (rust_format_visitor_empty_stmt(visitor_text(v.snippet(mk_sp(v.last_pos, stmt_span.lo))),
                                              include_empty_semi, &comment, &newline)) {
        case RUST_VISITOR_EMPTY_MISSING: v.format_missing(stmt_span.hi); break;
        case RUST_VISITOR_EMPTY_COMMENT:
            if (newline) v.push_str("\n");
            v.push_str(v.block_indent.to_string(*v.config));
            v.push_str({comment.ptr, comment.len});
            break;
        case RUST_VISITOR_EMPTY_SEMI: v.push_str(";"); break;
        default: break;
        }
        v.last_pos = stmt_span.hi;
        return;
    }

    const rust::Stmt* node = stmt.as_ast_node();
    switch (node->kind) {
    case rust::StmtKind::Item:
        v.visit_item(node->item);
        v.last_pos = stmt_span.hi;
        break;
    case rust::StmtKind::Let:
    case rust::StmtKind::Expr:
    case rust::StmtKind::Semi: {
        const rust::AttrVec* attrs = get_attrs_from_stmt(node);
        if (attrs && contains_skip(v.get_context(), *attrs)) {
            v.push_skipped_with_span(*attrs, stmt_span, get_span_without_attrs(node));
        } else {
            Shape shape = v.shape();
            Opt rewrite =
                with_context(v, [&](const RewriteContext& ctx) { return rewrite_result(ctx, stmt, shape).opt(); });
            v.push_rewrite(stmt_span, std::move(rewrite));
        }
        break;
    }
    case rust::StmtKind::MacCall: {
        const rust::MacCallStmt* mac_stmt = node->mac;
        if (v.visit_attrs(mac_stmt->attrs, rust::AttrStyle::Outer)) {
            v.push_skipped_with_span(mac_stmt->attrs, stmt_span, get_span_without_attrs(node));
        } else {
            visit_mac(v, mac_stmt->mac, MacroPosition::Statement);
        }
        v.format_missing(stmt_span.hi);
        break;
    }
    case rust::StmtKind::Empty: break;
    }
}

RustFormatVisitorTail block_tail(const rust::Stmt* stmt) {
    if (stmt->kind != rust::StmtKind::Expr) return RUST_VISITOR_TAIL_NO_SEMICOLON;
    switch (stmt->expr->kind) {
    case rust::ExprKind::Ret:
    case rust::ExprKind::Continue:
    case rust::ExprKind::Break: return RUST_VISITOR_TAIL_CONTROL_FLOW;
    case rust::ExprKind::Loop:
    case rust::ExprKind::While:
    case rust::ExprKind::ForLoop:
    case rust::ExprKind::Let:
    case rust::ExprKind::If:
    case rust::ExprKind::Match: return RUST_VISITOR_TAIL_NO_SEMICOLON;
    default: return RUST_VISITOR_TAIL_EXPRESSION;
    }
}

void walk_block_stmts(FmtVisitor& v, const rust::Block* b) {
    struct Walk {
        FmtVisitor& visitor;
        const std::vector<StmtW>& stmts;
    };
    const std::vector<StmtW> stmts = StmtW::from_ast_nodes(b->stmts);
    Walk walk{v, stmts};
    static constexpr RustFormatVisitorWalkOps ops{
        [](const void* data, size_t index) {
            const StmtW& stmt = static_cast<const Walk*>(data)->stmts[index];
            const rust::Item* item = stmt.to_item();
            if (item) return is_use_item(item) ? RUST_VISITOR_STMT_USE : RUST_VISITOR_STMT_ITEM;
            switch (stmt.as_ast_node()->kind) {
            case rust::StmtKind::Item: return RUST_VISITOR_STMT_ITEM;
            case rust::StmtKind::Empty: return RUST_VISITOR_STMT_EMPTY;
            default: return RUST_VISITOR_STMT_OTHER;
            }
        },
        [](void* data, size_t index, bool preserve_empty) {
            auto& state = *static_cast<Walk*>(data);
            visit_stmt(state.visitor, state.stmts[index], preserve_empty);
        },
        [](void* data, size_t start, size_t end) {
            auto& state = *static_cast<Walk*>(data);
            std::vector<const rust::Item*> items;
            items.reserve(end - start);
            for (size_t index = start; index < end; ++index) items.push_back(state.stmts[index].to_item());
            visit_items_with_reordering(state.visitor, items);
        },
    };
    rust_format_visitor_walk_stmts(stmts.size(), &ops, &walk);
}

bool is_unknown_rustfmt_attr(const std::vector<rust::PathSegment>& segments) {
    // segments[0].ident.to_string(): "rustfmt" is never printed with `r#`.
    if (segments.empty() || segments[0].ident.name != "rustfmt") return false;
    return !is_skip_attr(segments);
}

void format_mod(FmtVisitor& v, const rust::Item* item, const rust::AttrVec& attrs) {
    struct Module {
        FmtVisitor& visitor;
        const rust::Item& item;
        const rust::AttrVec& attrs;
    };
    Module module{v, *item, attrs};
    static constexpr RustFormatVisitorModuleOps ops{
        [](void* data, StrView text) {
            static_cast<Module*>(data)->visitor.push_str({text.ptr ? text.ptr : "", text.len});
        },
        [](const void* data) {
            const auto& state = *static_cast<const Module*>(data);
            return state.visitor.snippet_provider->span_after(state.item.span, "{");
        },
        [](const void* data, uint32_t start, uint32_t end, StrView* text) {
            const auto& state = *static_cast<const Module*>(data);
            *text = visitor_text(state.visitor.snippet(mk_sp(start, end)));
            return true;
        },
        [](void* data, uint32_t start, uint32_t end) {
            auto& state = *static_cast<Module*>(data);
            auto& visitor = state.visitor;
            visitor.last_pos = start;
            visitor.block_indent = visitor.block_indent.block_indent_(*visitor.config);
            visitor.visit_attrs(state.attrs, rust::AttrStyle::Inner);
            visitor.walk_mod_items(state.item.items);
            close_block(visitor, next_span(visitor, end), false);
        },
    };
    std::string visibility = format_visibility(v.get_context(), item->vis);
    std::string name(rewrite_ident(v.get_context(), item->ident));
    v.last_pos = rust_format_visitor_module(visitor_text(visibility), visitor_text(format_safety(item->safety)),
                                            visitor_text(name), item->mod_inline, item->span.hi,
                                            item->mod_inline ? item->mod_inner_span.hi : 0, &ops, &module);
}

void visit_ty_alias_kind(FmtVisitor& v, const rust::Item* item, ItemVisitorKind visitor_kind, Span span) {
    Opt rewrite = rewrite_type_alias(item, v.get_context(), v.block_indent, visitor_kind, span).opt();
    v.push_rewrite(span, std::move(rewrite));
}

void visit_assoc_item(FmtVisitor& v, const rust::Item* ai, ItemVisitorKind visitor_kind) {
    if (visitor_kind != ItemVisitorKind::AssocTraitItem && visitor_kind != ItemVisitorKind::AssocImplItem)
        panic("unreachable: visit_assoc_item", ai->span.lo);
    // TODO(calebcartwright): Not sure the skip spans are correct
    Span skip_span = ai->span;

    if (v.visit_attrs(ai->attrs, rust::AttrStyle::Outer)) {
        v.push_skipped_with_span(ai->attrs, skip_span, skip_span);
        return;
    }

    switch (ai->kind) {
    case rust::ItemKind::Const:
        // StaticParts::from_trait_item / from_impl_item
        visit_static(v, ai);
        break;
    case rust::ItemKind::Fn:
        if (ai->body != nullptr) {
            rust::AttrVec inner_attrs = inner_attributes(ai->attrs);
            v.visit_fn(ai, ai->span, &inner_attrs);
        } else {
            Indent indent = v.block_indent;
            Opt rewrite = rewrite_required_fn(v, indent, ai, ai->span).opt();
            v.push_rewrite(ai->span, std::move(rewrite));
        }
        break;
    case rust::ItemKind::TyAlias: visit_ty_alias_kind(v, ai, visitor_kind, ai->span); break;
    case rust::ItemKind::MacCall: visit_mac(v, ai->mac, MacroPosition::Item); break;
    default:
        // Delegation / DelegationMac:
        // TODO(ytmimi) #![feature(fn_delegation)]
        // add formatting for `AssocItemKind::Delegation` and `AssocItemKind::DelegationMac`
        v.push_rewrite(ai->span, std::nullopt);
        break;
    }
}

}  // namespace

// ===========================================================================

FmtVisitor::~FmtVisitor() {
    if (parent_context && macro_rewrite_failure) parent_context->macro_rewrite_failure = true;
}

FmtVisitor FmtVisitor::from_parse(rust::ParseResult* pr, const Config& config, const SnippetProvider& sp,
                                  FormatState& state) {
    // (skip_macro_invocations is empty by default)
    FmtVisitor v;
    v.parent_context = nullptr;
    v.pr = pr;
    v.buffer.reserve(sp.entire_snippet().size() * 2);
    v.last_pos = 0;
    v.block_indent = Indent::empty();
    v.config = &config;
    v.is_if_else_block = false;
    v.is_loop_block = false;
    v.snippet_provider = &sp;
    v.line_number = 0;
    v.is_macro_def = false;
    v.macro_rewrite_failure = false;
    v.state = &state;
    return v;
}

FmtVisitor FmtVisitor::from_context(const RewriteContext& ctx) {
    FmtVisitor visitor = from_parse(ctx.pr, *ctx.config, *ctx.snippet_provider, *ctx.state);
    visitor.skip_context.update(ctx.skip_context);
    visitor.parent_context = &ctx;
    return visitor;
}

std::string_view FmtVisitor::snippet(Span span) const {
    std::optional<std::string_view> s = opt_snippet(span);
    if (!s) panic("snippet: span out of range", span.lo);
    return *s;
}

RewriteContext FmtVisitor::get_context() const {
    RewriteContext ctx;
    ctx.pr = pr;
    ctx.config = config;
    ctx.snippet_provider = snippet_provider;
    ctx.state = state;
    ctx.inside_macro_ = std::make_shared<bool>(false);
    ctx.use_block = false;
    ctx.is_if_else_block_ = false;
    ctx.is_loop_block_ = false;
    ctx.force_one_line_chain = false;
    ctx.macro_rewrite_failure = false;
    ctx.is_macro_def = is_macro_def;
    ctx.skip_context = skip_context;
    ctx.skipped_range = skipped_range;
    return ctx;
}

void FmtVisitor::visit_block(const rust::Block* b, const rust::AttrVec* inner_attrs, bool has_braces) {
    DepthGuard g(*state);

    // Check if this block has braces.
    uint32_t brace_compensation = has_braces ? 1 : 0;

    last_pos = last_pos + brace_compensation;
    block_indent = block_indent.block_indent_(*config);
    push_str("{");
    trim_spaces_after_opening_brace(*this, b, inner_attrs);

    // Format inner attributes if available.
    if (inner_attrs) visit_attrs(*inner_attrs, rust::AttrStyle::Inner);

    walk_block_stmts(*this, b);

    if (!b->stmts.empty() &&
        rust_format_visitor_tail_semicolon(block_tail(b->stmts.back()), is_macro_def, config->trailing_semicolon(),
                                           is_loop_block, config->edition() >= rust::Edition::E2024,
                                           config->style_edition() >= StyleEdition::E2027)) {
        push_str(";");
    }

    // (out_of_file_lines_range! is false) Ignore the closing brace.
    Span missing_span = next_span(*this, b->span.hi - brace_compensation);
    close_block(*this, missing_span, unindent_comment_on_closing_brace(*this, b));
    last_pos = b->span.hi;
}

// Note that this only gets called for function definitions. Required methods
// on traits do not get handled here.
void FmtVisitor::visit_fn(const rust::Item* fn_item, Span s, const rust::AttrVec* inner_attrs) {
    Indent indent = block_indent;
    const rust::Block* block = fn_item->body;
    if (block == nullptr) panic("unreachable: visit_fn without a body", s.lo);
    std::optional<std::pair<std::string, FnBraceStyle>> rewrite =
        rewrite_fn_before_block(*this, indent, fn_item, mk_sp(s.lo, block->span.lo));

    if (rewrite) {
        const std::string& fn_str = rewrite->first;
        FnBraceStyle fn_brace_style = rewrite->second;
        format_missing_with_indent(s.lo);

        if (Opt rw = single_line_fn(*this, fn_str, block, inner_attrs)) {
            push_str(*rw);
            last_pos = s.hi;
            return;
        }

        push_str(fn_str);
        switch (fn_brace_style) {
        case FnBraceStyle::SameLine: push_str(" "); break;
        case FnBraceStyle::NextLine: push_str(block_indent.to_string_with_newline(*config)); break;
        default: panic("unreachable: fn brace style", s.lo);
        }
        last_pos = block->span.lo;
    } else {
        format_missing(block->span.lo);
    }

    visit_block(block, inner_attrs, true);
}

void FmtVisitor::visit_item(const rust::Item* item) {
    DepthGuard g(*state);

    // This is where we bail out if there is a skip attribute. This is only
    // complex in the module case. It is complex because the module could be
    // in a separate file and there might be attributes in both files, but
    // the AST lumps them all together.
    rust::AttrVec filtered_attrs;
    const rust::AttrVec* attrs = &item->attrs;
    SkipContext skip_context_saved = skip_context;
    skip_context.update_with_attrs(*pr, *attrs);

    bool should_visit_node_again;
    if (item->kind == rust::ItemKind::Use || item->kind == rust::ItemKind::ExternCrate) {
        // For use/extern crate items, skip rewriting attributes but check for a skip attribute.
        if (contains_skip(get_context(), *attrs)) {
            push_skipped_with_span(*attrs, spanned(item), spanned(item));
            should_visit_node_again = false;
        } else {
            should_visit_node_again = true;
        }
    } else if (!is_mod_decl(item) || item->kind != rust::ItemKind::Mod) {
        // `_ if !is_mod_decl(item)`: Module is inline, in this case we treat it like any other item.
        // `_`: (is_mod_decl is true for every item that is not an inline module) any other item.
        if (visit_attrs(item->attrs, rust::AttrStyle::Outer)) {
            push_skipped_with_span(item->attrs, spanned(item), spanned(item));
            should_visit_node_again = false;
        } else {
            should_visit_node_again = true;
        }
    } else if (contains_skip(get_context(), item->attrs)) {
        // Module is not inline, but should be skipped.
        should_visit_node_again = false;
    } else {
        // Module is not inline and should not be skipped. We want
        // to process only the attributes in the current file.
        filtered_attrs = filter_inline_attrs(item->attrs, spanned(item));
        // Assert because if we should skip it should be caught by
        // the above case.
        if (visit_attrs(filtered_attrs, rust::AttrStyle::Outer)) panic("assertion failed: mod decl skipped", item->span.lo);
        attrs = &filtered_attrs;
        should_visit_node_again = true;
    }

    // TODO(calebcartwright): consider enabling box_patterns feature gate
    if (should_visit_node_again) {
        switch (item->kind) {
        case rust::ItemKind::Use: format_import(*this, item); break;
        case rust::ItemKind::Impl: {
            Indent bi = block_indent;
            RewriteResult rw = with_context(*this, [&](const RewriteContext& ctx) { return format_impl(ctx, item, bi); });
            push_rewrite(item->span, rw.opt());
            break;
        }
        case rust::ItemKind::Trait: {
            Indent bi = block_indent;
            RewriteResult rw =
                with_context(*this, [&](const RewriteContext& ctx) { return format_trait(ctx, item, bi); });
            push_rewrite(item->span, rw.opt());
            break;
        }
        case rust::ItemKind::TraitAlias: {
            Shape shape = Shape::indented(block_indent, *config);
            RewriteResult rw = format_trait_alias(get_context(), item, shape);
            push_rewrite(item->span, rw.opt());
            break;
        }
        case rust::ItemKind::ExternCrate: {
            RewriteResult rw = rewrite_extern_crate(get_context(), item, shape());
            Span span = attrs->empty() ? item->span : mk_sp((*attrs)[0].span.lo, item->span.hi);
            push_rewrite(span, rw.opt());
            break;
        }
        case rust::ItemKind::Struct:
        case rust::ItemKind::Union: visit_struct(*this, item); break;
        case rust::ItemKind::Enum:
            format_missing_with_indent(item->span.lo);
            visit_enum(*this, item);
            last_pos = item->span.hi;
            break;
        case rust::ItemKind::Mod:
            format_missing_with_indent(item->span.lo);
            format_mod(*this, item, *attrs);
            break;
        case rust::ItemKind::MacCall: visit_mac(*this, item->mac, MacroPosition::Item); break;
        case rust::ItemKind::ForeignMod:
            format_missing_with_indent(item->span.lo);
            format_foreign_mod(*this, item);
            break;
        case rust::ItemKind::Static:
        case rust::ItemKind::Const: visit_static(*this, item); break;
        case rust::ItemKind::ConstBlock: {
            RewriteContext context = get_context();
            Indent offset = block_indent;
            // ConstBlockItem::span: `const` .. the block's end.
            Span span = mk_sp(item->span.lo, item->body->span.hi);
            Opt rw = rewrite_result(context, item->body,
                                    Shape::legacy(context.budget(offset.block_indent), offset.block_only()))
                         .opt();
            if (rw) rw = recover_comment_removed("const " + *rw, span, context);
            push_rewrite(item->span, std::move(rw));
            break;
        }
        case rust::ItemKind::Fn:
            if (item->body != nullptr) {
                rust::AttrVec inner_attrs = inner_attributes(item->attrs);
                visit_fn(item, item->span, &inner_attrs);
            } else {
                Indent indent = block_indent;
                Opt rewrite = rewrite_required_fn(*this, indent, item, item->span).opt();
                push_rewrite(item->span, std::move(rewrite));
            }
            break;
        case rust::ItemKind::TyAlias: visit_ty_alias_kind(*this, item, ItemVisitorKind::Item, item->span); break;
        case rust::ItemKind::GlobalAsm: {
            Opt snippet_ = std::string(snippet(item->span));
            push_rewrite(item->span, std::move(snippet_));
            break;
        }
        case rust::ItemKind::MacroDef: {
            Opt rewrite = rewrite_macro_def(get_context(), shape(), block_indent, item, item->span).opt();
            push_rewrite(item->span, std::move(rewrite));
            break;
        }
        case rust::ItemKind::Delegation:
        case rust::ItemKind::DelegationMac:
            // TODO: rewrite delegation items once syntax is established.
            // For now, leave the contents of the Span unformatted.
            push_rewrite(item->span, std::nullopt);
            break;
        }
    }
    skip_context = std::move(skip_context_saved);
}

void FmtVisitor::visit_trait_item(const rust::Item* ti) { visit_assoc_item(*this, ti, ItemVisitorKind::AssocTraitItem); }

void FmtVisitor::visit_impl_item(const rust::Item* ii) { visit_assoc_item(*this, ii, ItemVisitorKind::AssocImplItem); }

void FmtVisitor::push_str(std::string_view s) {
    RustFormatNewlines lines = rust_format_count_lf_crlf(visitor_text(s));
    line_number += lines.lf + lines.crlf;
    buffer.append(s);
}

void FmtVisitor::push_rewrite(Span span, Opt rewrite) {
    format_missing_with_indent(span.lo);
    push_rewrite_inner(*this, span, std::move(rewrite));
}

void FmtVisitor::push_skipped_with_span(const rust::AttrVec& attrs, Span item_span, Span main_span) {
    format_missing_with_indent(item_span.lo);
    size_t lo = rust_format_visitor_skip_start(visitor_text(snippet_provider->entire_snippet()), main_span.lo,
        attrs.size(), [](const void* data, size_t index) {
            return (*static_cast<const rust::AttrVec*>(data))[index].span.hi;
        }, &attrs);
    push_rewrite_inner(*this, item_span, std::nullopt);
    size_t hi = line_number + 1;
    skipped_range->push_back({lo, hi});
}

// Returns true if we should skip the following item.
bool FmtVisitor::visit_attrs(const rust::AttrVec& attrs, rust::AttrStyle style) {
    for (const rust::Attribute& attr : attrs) {
        if (!attr.is_doc_comment && attr.path != nullptr && attr.path->segments.size() == 1 &&
            attr.path->segments[0].args == nullptr && attr.path->segments[0].ident.name == "rustfmt_skip") {
            // FormatReport: ErrorKind::DeprecatedAttr (reported only; the output is unchanged)
        } else if (!attr.is_doc_comment && attr.path != nullptr && is_unknown_rustfmt_attr(attr.path->segments)) {
            // FormatReport: ErrorKind::BadAttr (reported only; the output is unchanged)
        }
    }
    RewriteContext ctx = get_context();
    if (contains_skip(ctx, attrs)) return true;

    rust::AttrVec filtered;
    for (const rust::Attribute& a : attrs)
        if (a.style == style) filtered.push_back(a);
    if (filtered.empty()) return false;

    Opt rewrite = rewrite_attrs(ctx, filtered, shape()).opt();
    Span span = mk_sp(filtered.front().span.lo, filtered.back().span.hi);
    push_rewrite(span, std::move(rewrite));

    return false;
}

void FmtVisitor::walk_mod_items(const std::vector<rust::Item*>& items) {
    std::vector<const rust::Item*> refs(items.begin(), items.end());
    visit_items_with_reordering(*this, refs);
}

void FmtVisitor::format_separate_mod(const rust::Crate* crate, uint32_t end_pos) {
    block_indent = Indent::empty();
    bool skipped = visit_attrs(crate->attrs, rust::AttrStyle::Inner);
    if (skipped) panic("Skipping module must be handled before reaching this line.");
    walk_mod_items(crate->items);
    format_missing_with_indent(end_pos);
}

void FmtVisitor::skip_empty_lines(uint32_t end_pos) {
    last_pos = rust_format_visitor_skip_empty(last_pos, end_pos,
        [](const void* data, uint32_t start, uint32_t end, uint32_t* next) {
            const auto& v = *static_cast<const FmtVisitor*>(data);
            auto position = v.snippet_provider->opt_span_after(mk_sp(start, end), "\n");
            if (!position) return false;
            *next = *position;
            return true;
        },
        [](const void* data, uint32_t start, uint32_t end, StrView* out) {
            const auto& v = *static_cast<const FmtVisitor*>(data);
            auto text = v.opt_snippet(mk_sp(start, end));
            if (!text) return false;
            *out = visitor_text(*text);
            return true;
        }, this);
}

}  // namespace rustfmt
