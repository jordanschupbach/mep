// rust_format_lists.cpp -- rustfmt's lists.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_list_layout.h"

#include <algorithm>

namespace rustfmt {

namespace {

static_assert(static_cast<uint8_t>(DefinitiveListTacticKind::Vertical) == RUST_LIST_VERTICAL);
static_assert(static_cast<uint8_t>(DefinitiveListTacticKind::Horizontal) == RUST_LIST_HORIZONTAL);
static_assert(static_cast<uint8_t>(DefinitiveListTacticKind::Mixed) == RUST_LIST_MIXED);
static_assert(static_cast<uint8_t>(DefinitiveListTacticKind::SpecialMacro) == RUST_LIST_SPECIAL_MACRO);
static_assert(static_cast<uint8_t>(ListTacticKind::Vertical) == RUST_LIST_WANT_VERTICAL);
static_assert(static_cast<uint8_t>(ListTacticKind::Horizontal) == RUST_LIST_WANT_HORIZONTAL);
static_assert(static_cast<uint8_t>(ListTacticKind::HorizontalVertical) == RUST_LIST_WANT_HORIZONTAL_VERTICAL);
static_assert(static_cast<uint8_t>(ListTacticKind::LimitedHorizontalVertical) == RUST_LIST_WANT_LIMITED);
static_assert(static_cast<uint8_t>(ListTacticKind::Mixed) == RUST_LIST_WANT_MIXED);
static_assert(static_cast<uint8_t>(SeparatorTactic::Always) == RUST_LIST_TRAILING_ALWAYS);
static_assert(static_cast<uint8_t>(SeparatorTactic::Never) == RUST_LIST_TRAILING_NEVER);
static_assert(static_cast<uint8_t>(SeparatorTactic::Vertical) == RUST_LIST_TRAILING_VERTICAL);
static_assert(static_cast<uint8_t>(SeparatorPlace::Front) == RUST_LIST_SEPARATOR_FRONT);
static_assert(static_cast<uint8_t>(SeparatorPlace::Back) == RUST_LIST_SEPARATOR_BACK);
static_assert(static_cast<uint8_t>(ListItemCommentStyle::SameLine) == RUST_LIST_COMMENT_SAME_LINE);
static_assert(static_cast<uint8_t>(ListItemCommentStyle::DifferentLine) == RUST_LIST_COMMENT_DIFFERENT_LINE);
static_assert(static_cast<uint8_t>(ListItemCommentStyle::None) == RUST_LIST_COMMENT_NONE);

size_t search_uncommented(StrView text, StrView pattern) {
    return find_uncommented({text.ptr, text.len}, {pattern.ptr, pattern.len}).value_or(SV_NPOS);
}

size_t block_comment_end(StrView text) {
    return find_comment_end({text.ptr, text.len}).value_or(SV_NPOS);
}

Opt copy_comment(StrView comment) {
    return comment.len ? Opt(std::string(comment.ptr, comment.len)) : std::nullopt;
}

// rustc's Span::new swaps lo and hi when lo > hi (mk_sp in the header does not).
Span mk_sp_ordered(uint32_t lo, uint32_t hi) {
    if (lo > hi) std::swap(lo, hi);
    return Span(lo, hi);
}

bool opt_contains_nl(const Opt& s) { return s.has_value() && s->find('\n') != std::string::npos; }

RustFormatListMeasure measure_item(const ListItem& item) {
    auto view = [](std::string_view text) { return sv_make(text.data(), text.size()); };
    return {item.item.ok() ? view(*item.item) : StrView{},
            item.pre_comment ? view(*item.pre_comment) : StrView{},
            item.post_comment ? view(*item.post_comment) : StrView{}};
}

}  // namespace

// definitive_tactic over a slice [b, e) (the vector form below wraps it).
DefinitiveListTactic definitive_tactic(const ListItem* b, const ListItem* e, ListTactic tactic, Separator sep,
                                             size_t width) {
    size_t count = b == e ? 0 : static_cast<size_t>(e - b);
    uint8_t layout = rust_format_choose_list_layout(count, [](const void* opaque, size_t idx) {
        return measure_item(static_cast<const ListItem*>(opaque)[idx]);
    }, b, static_cast<uint8_t>(tactic.kind), tactic.limit, width, separator_len(sep));
    switch (layout) {
    case RUST_LIST_HORIZONTAL: return DefinitiveListTactic::Horizontal();
    case RUST_LIST_MIXED: return DefinitiveListTactic::Mixed();
    default: return DefinitiveListTactic::Vertical();
    }
}

// ---------------------------------------------------------------------------
// config/lists.rs bits

// SeparatorPlace::from_tactic
SeparatorPlace separator_place_from_tactic(SeparatorPlace def, DefinitiveListTactic tactic, std::string_view sep) {
    return static_cast<SeparatorPlace>(rust_format_list_separator_place(
        static_cast<uint8_t>(def), static_cast<uint8_t>(tactic.kind), sv_make(sep.data(), sep.size())));
}

// ---------------------------------------------------------------------------
// ListFormatting / ListItem

bool ListFormatting::needs_trailing_separator() const {
    return rust_format_list_trailing_separator(static_cast<uint8_t>(trailing_separator_),
                                                static_cast<uint8_t>(tactic_.kind),
                                                static_cast<uint8_t>(separator_place_));
}

ListItem ListItem::from_item(RewriteResult item) {
    ListItem li;
    li.item = std::move(item);
    return li;
}

ListItem ListItem::from_str(std::string s) {
    ListItem li;
    li.item = RewriteResult(std::move(s));
    return li;
}

bool ListItem::is_different_group() const {
    return contains(inner_as_ref(), '\n') || pre_comment.has_value() || opt_contains_nl(post_comment);
}

bool ListItem::is_multiline() const {
    return contains(inner_as_ref(), '\n') || opt_contains_nl(pre_comment) || opt_contains_nl(post_comment);
}

bool ListItem::has_single_line_comment() const {
    return (pre_comment.has_value() && starts_with(trim_start(*pre_comment), "//")) ||
           (post_comment.has_value() && starts_with(trim_start(*post_comment), "//"));
}

bool ListItem::has_comment() const { return pre_comment.has_value() || post_comment.has_value(); }

// Returns `true` if the item causes something to be written.
bool ListItem::is_substantial() const {
    auto empty = [](const Opt& s) { return !(s.has_value() && !s->empty()); };
    auto empty_result = [](const RewriteResult& s) { return !(s.ok() && !s->empty()); };
    return !(empty(pre_comment) && empty_result(item) && empty(post_comment));
}

DefinitiveListTactic definitive_tactic(const std::vector<ListItem>& items, ListTactic tactic, Separator sep,
                                       size_t width) {
    return definitive_tactic(items.data(), items.data() + items.size(), tactic, sep, width);
}

// Format a list of commented items into a string.
RewriteResult write_list(const std::vector<ListItem>& items, const ListFormatting& formatting) {
    struct Context {
        const std::vector<ListItem>& items;
        const ListFormatting& formatting;
        RewriteResult rewritten;
        size_t failed_item;
        bool comment_failed = false;
    } context{items, formatting, RewriteResult(RewriteError::skip()), items.size()};

    const auto& config = *formatting.config_;
    std::string indent = formatting.shape_.indent.to_string(config);
    RustFormatListRenderOptions options{
        sv_make(formatting.separator_.data(), formatting.separator_.size()), sv_make(indent.data(), indent.size()),
        formatting.shape_.width, config.max_width(), formatting.tactic_.special,
        static_cast<uint8_t>(formatting.tactic_.kind), static_cast<uint8_t>(formatting.separator_place_),
        static_cast<uint8_t>(formatting.trailing_separator_), config.normalize_comments(),
        formatting.nested_, formatting.ends_with_newline_, formatting.align_comments_, formatting.preserve_newline_,
    };
    Str out = STR_INIT;
    str_reserve(&out, 128);
    bool ok = rust_format_render_list(
        &out, items.size(), options,
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            const ListItem& item = ctx.items[index];
            if (!item.item.ok() && index < ctx.failed_item) ctx.failed_item = index;
            return RustFormatListRenderItem{measure_item(item), static_cast<uint8_t>(item.pre_comment_style),
                                            item.item.ok(), item.new_lines};
        },
        [](void* data, StrView text, uint8_t kind, bool block, size_t width, size_t offset, StrView* rendered) {
            auto& ctx = *static_cast<Context*>(data);
            Shape shape = ctx.formatting.shape_;
            if (kind == RUST_LIST_REWRITE_INLINE_POST) shape = Shape::legacy(width, Indent::empty());
            if (kind == RUST_LIST_REWRITE_POST) shape = Shape::legacy(width, shape.indent + offset);
            ctx.rewritten = rewrite_comment({text.ptr, text.len}, block, shape, *ctx.formatting.config_);
            if (!ctx.rewritten) {
                ctx.comment_failed = true;
                return false;
            }
            *rendered = sv_make(ctx.rewritten->data(), ctx.rewritten->size());
            return true;
        },
        &context);
    if (!ok) {
        str_free(&out);
        if (context.comment_failed) return std::move(context.rewritten);
        return Err(items[context.failed_item].item.error());
    }
    std::string result(out.ptr, out.len);
    str_free(&out);
    return RewriteResult(std::move(result));
}

std::pair<Opt, ListItemCommentStyle> extract_pre_comment(std::string_view pre_snippet) {
    uint8_t style;
    StrView comment = rust_format_list_pre_comment(sv_make(pre_snippet.data(), pre_snippet.size()), &style);
    return {copy_comment(comment), static_cast<ListItemCommentStyle>(style)};
}

Opt extract_post_comment(std::string_view post_snippet, size_t comment_end, std::string_view separator,
                         bool is_last) {
    if (comment_end > post_snippet.size()) panic("extract_post_comment: comment_end out of range");
    StrView comment = rust_format_list_post_comment(sv_make(post_snippet.data(), comment_end),
                                                    sv_make(separator.data(), separator.size()), is_last);
    return copy_comment(comment);
}

size_t get_comment_end(std::string_view post_snippet, std::string_view separator, std::string_view terminator,
                       bool is_last) {
    size_t end = rust_format_list_comment_end(
        sv_make(post_snippet.data(), post_snippet.size()), sv_make(separator.data(), separator.size()),
        sv_make(terminator.data(), terminator.size()), is_last,
        search_uncommented, block_comment_end);
    if (end == SV_NPOS) panic("get_comment_end: unterminated block comment");
    return end;
}

// Account for extra whitespace between items. This is fiddly
// because of the way we divide pre- and post- comments.
bool has_extra_newline(std::string_view post_snippet, size_t comment_end) {
    return rust_format_list_extra_newline(sv_make(post_snippet.data(), post_snippet.size()), comment_end);
}

// itemize_list + ListItems::next, eagerly.
std::vector<ListItem> itemize_list(const SnippetProvider& sp, size_t n, std::string_view terminator,
                                   std::string_view separator, const std::function<uint32_t(size_t)>& get_lo,
                                   const std::function<uint32_t(size_t)>& get_hi,
                                   const std::function<RewriteResult(size_t)>& get_item_string,
                                   uint32_t prev_span_end, uint32_t next_span_start, bool leave_last) {
    struct Context {
        const SnippetProvider& snippets;
        const std::function<uint32_t(size_t)>& lo;
        const std::function<uint32_t(size_t)>& hi;
        const std::function<RewriteResult(size_t)>& rewrite;
        std::vector<ListItem> items;
    } context{sp, get_lo, get_hi, get_item_string, {}};

    static constexpr RustFormatListSource source{
        [](void* data, size_t index) { return static_cast<Context*>(data)->lo(index); },
        [](void* data, size_t index) { return static_cast<Context*>(data)->hi(index); },
        [](void* data, uint32_t lo, uint32_t hi) {
            std::string_view snippet =
                static_cast<Context*>(data)->snippets.span_to_snippet(mk_sp_ordered(lo, hi)).value_or("");
            return sv_make(snippet.data(), snippet.size());
        },
        search_uncommented,
        block_comment_end,
        [](void* data, size_t index, StrView pre, uint8_t style, StrView post, bool blank_line, bool defer) {
            auto& ctx = *static_cast<Context*>(data);
            ListItem item;
            item.pre_comment = copy_comment(pre);
            item.pre_comment_style = static_cast<ListItemCommentStyle>(style);
            item.post_comment = copy_comment(post);
            item.new_lines = blank_line;
            item.item = defer ? RewriteResult(RewriteError::skip()) : ctx.rewrite(index);
            ctx.items.push_back(std::move(item));
        },
    };
    context.items.reserve(n);
    if (!rust_format_itemize_list(&source, &context, n, sv_make(terminator.data(), terminator.size()),
                                  sv_make(separator.data(), separator.size()), prev_span_end, next_span_start,
                                  leave_last)) {
        panic("itemize_list: invalid comment boundary");
    }
    return std::move(context.items);
}

size_t total_item_width(const ListItem& item) {
    return rust_format_list_item_width(measure_item(item));
}

// Compute horizontal and vertical shapes for a struct-lit-like thing.
std::optional<std::pair<std::optional<Shape>, Shape>> struct_lit_shape(Shape shape, const RewriteContext& ctx,
                                                                       size_t prefix_width, size_t suffix_width) {
    // non-default config: indent_style = Visual
    Shape v_shape = shape.block_indent(ctx.config->tab_spaces());
    v_shape.width = ctx.budget(v_shape.indent.width());
    std::optional<Shape> h_shape;
    if (std::optional<size_t> w = checked_sub(shape.width, prefix_width + suffix_width)) {
        size_t shape_width = std::min(*w, ctx.config->struct_lit_width());
        h_shape = Shape::legacy(shape_width, shape.indent);
    }
    return std::make_pair(h_shape, v_shape);
}

// Compute the tactic for the internals of a struct-lit-like thing.
DefinitiveListTactic struct_lit_tactic(std::optional<Shape> h_shape, const RewriteContext& ctx,
                                       const std::vector<ListItem>& items) {
    if (h_shape) {
        // non-default config: indent_style = Visual, struct_lit_single_line = false
        (void)ctx;
        ListTactic prelim_tactic = ListTactic::HorizontalVertical();
        return definitive_tactic(items, prelim_tactic, Separator::Comma, h_shape->width);
    }
    return DefinitiveListTactic::Vertical();
}

// Given a tactic and possible shapes for horizontal and vertical layout,
// come up with the actual shape to use.
Shape shape_for_tactic(DefinitiveListTactic tactic, std::optional<Shape> h_shape, Shape v_shape) {
    if (tactic.kind == DefinitiveListTacticKind::Horizontal) {
        if (!h_shape) panic("shape_for_tactic: no horizontal shape");
        return *h_shape;
    }
    return v_shape;
}

// Create a ListFormatting object for formatting the internals of a
// struct-lit-like thing, that is a series of fields.
ListFormatting struct_lit_formatting(Shape shape, DefinitiveListTactic tactic, const RewriteContext& ctx,
                                     bool force_no_trailing_comma) {
    bool ends_with_newline = tactic == DefinitiveListTactic::Vertical();
    ListFormatting f(shape, *ctx.config);
    f.tactic_ = tactic;
    f.separator_ = ",";
    // trailing_comma = Vertical (default)
    f.trailing_separator_ = force_no_trailing_comma ? SeparatorTactic::Never : SeparatorTactic::Vertical;
    f.separator_place_ = SeparatorPlace::Back;
    f.ends_with_newline_ = ends_with_newline;
    f.preserve_newline_ = true;
    f.nested_ = false;
    f.align_comments_ = true;
    return f;
}

}  // namespace rustfmt
