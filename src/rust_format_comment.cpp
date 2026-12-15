// rust_format_comment.cpp -- rustfmt's comment.rs and string.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// Rust iterates `char`s; this port iterates UTF-8 code points (byte offsets
// are kept, exactly like `char_indices`). `char::is_whitespace` is Unicode
// White_Space (is_uws below), not the lexer's Pattern_White_Space.
#include "rust_format_internal.h"
#include "rust_format_comment_scan.h"
#include "rust_format_comment_layout.h"
#include "rust_format_text.h"
#include "rust_format_string.h"

#include <algorithm>
#include <tuple>

namespace rustfmt {

namespace {

// ---------------------------------------------------------------------------
// Small char helpers.
StrView comment_view(std::string_view text) { return sv_make(text.data(), text.size()); }

std::string take_comment_text(Str& out) {
    std::string result(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return result;
}


/// char::is_whitespace (Unicode White_Space).
bool is_uws(uint32_t c) {
    return rust_format_unicode_whitespace(c);
}

uint32_t decode_at(std::string_view s, size_t i, size_t& len) { return rust::decode_utf8(s, i, len); }

size_t leading_ws_chars(std::string_view s) {
    size_t i = 0, n = 0;
    while (i < s.size()) {
        size_t len = 1;
        uint32_t c = decode_at(s, i, len);
        if (!is_uws(c)) break;
        n++;
        i += len;
    }
    return n;
}

/// String::pop(): removes the last char.
void pop_char(std::string& s) {
    if (s.empty()) return;
    size_t i = s.size() - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xc0) == 0x80) i--;
    s.resize(i);
}

/// &s[from..] with Rust's char-boundary panic.
std::string_view slice_from(std::string_view s, size_t from) {
    if (from > s.size() || (from < s.size() && (static_cast<unsigned char>(s[from]) & 0xc0) == 0x80))
        panic("comment.rs: byte index is not a char boundary");
    return s.substr(from);
}

}  // namespace

// ===========================================================================
// CommentStyle

static_assert(static_cast<uint8_t>(CommentStyleKind::DoubleSlash) == RUST_STYLE_LINE);
static_assert(static_cast<uint8_t>(CommentStyleKind::TripleSlash) == RUST_STYLE_OUTER_DOC);
static_assert(static_cast<uint8_t>(CommentStyleKind::Doc) == RUST_STYLE_INNER_DOC);
static_assert(static_cast<uint8_t>(CommentStyleKind::SingleBullet) == RUST_STYLE_BLOCK);
static_assert(static_cast<uint8_t>(CommentStyleKind::DoubleBullet) == RUST_STYLE_OUTER_BLOCK_DOC);
static_assert(static_cast<uint8_t>(CommentStyleKind::Exclamation) == RUST_STYLE_INNER_BLOCK_DOC);
static_assert(static_cast<uint8_t>(CommentStyleKind::Custom) == RUST_STYLE_CUSTOM);

static RustFormatCommentStyle style_parts(const CommentStyle& style) {
    return rust_format_comment_style_parts(static_cast<uint8_t>(style.kind), comment_view(style.custom));
}

static std::string_view marker(StrView text) {
    return text.ptr ? std::string_view(text.ptr, text.len) : std::string_view();
}

bool CommentStyle::is_line_comment() const { return style_parts(*this).line; }
bool CommentStyle::is_block_comment() const { return style_parts(*this).block; }
bool CommentStyle::is_doc_comment() const { return style_parts(*this).doc; }
std::string_view CommentStyle::opener() const { return marker(style_parts(*this).opener); }
std::string_view CommentStyle::closer() const { return marker(style_parts(*this).closer); }
std::string_view CommentStyle::line_start() const { return marker(style_parts(*this).continuation); }

static CommentStyle mk_style(CommentStyleKind k, std::string_view custom = {}) {
    CommentStyle s;
    s.kind = k;
    s.custom = custom;
    return s;
}

CommentStyle comment_style(std::string_view orig, bool normalize_comments) {
    StrView custom;
    uint8_t kind = rust_format_comment_style(comment_view(orig), normalize_comments, &custom);
    return mk_style(static_cast<CommentStyleKind>(kind), marker(custom));
}

bool is_last_comment_block(std::string_view s) { return ends_with(trim_end(s), "*/"); }

// ===========================================================================
// combine_strs_with_missing_comments

RewriteResult combine_strs_with_missing_comments(const RewriteContext& ctx, std::string_view prev_str,
                                                 std::string_view next_str, Span span, Shape shape,
                                                 bool allow_extend) {
    RewriteResult missing = rewrite_missing_comment(span, shape, ctx);
    if (!missing) return missing;
    std::string indent = shape.indent.to_string_with_newline(*ctx.config);
    StrView original = missing->empty() ? StrView{} : comment_view(ctx.snippet(span));
    Str out = STR_INIT;
    rust_format_comment_bridge(&out, comment_view(prev_str), comment_view(next_str), comment_view(*missing),
                                original, comment_view(indent), shape.width, allow_extend);
    return take_comment_text(out);
}

// ===========================================================================
// identify_comment and friends

static RewriteResult identify_comment(std::string_view orig, bool block_style, Shape shape, const Config& config,
                                      bool is_doc_comment);

RewriteResult rewrite_doc_comment(std::string_view orig, Shape shape, const Config& config) {
    return identify_comment(orig, false, shape, config, true);
}

RewriteResult rewrite_comment(std::string_view orig, bool block_style, Shape shape, const Config& config) {
    return identify_comment(orig, block_style, shape, config, false);
}

static std::string light_rewrite_comment(std::string_view orig, Indent offset, const Config& config,
                                         bool is_doc_comment);
static RewriteResult rewrite_comment_inner(std::string_view orig, bool block_style, CommentStyle style, Shape shape,
                                           const Config& config, bool is_doc_comment);

static RewriteResult identify_comment(std::string_view orig, bool block_style, Shape shape, const Config& config,
                                      bool is_doc_comment) {
    struct Context {
        const Config& config;
        Shape shape;
        bool block_style;
        RewriteResult failure;
    } state{config, shape, block_style, Err(RewriteError::unknown())};
    std::string indent = shape.indent.to_string(config);
    Str out = STR_INIT;
    uint8_t status = rust_format_render_comment(&out, comment_view(orig), comment_view(indent),
        config.normalize_comments(), config.wrap_comments(), config.format_code_in_doc_comments(), is_doc_comment,
        [](void* data, StrView group, uint8_t style, StrView custom, bool doc, uint8_t mode, Str* buffer) {
            auto& c = *static_cast<Context*>(data);
            std::string_view text = marker(group);
            RewriteResult rewritten = [&]() -> RewriteResult {
                if (mode == RUST_COMMENT_RENDER_PRESERVE)
                    return unknown_error(trim_left_preserve_layout(text, c.shape.indent, c.config));
                if (mode == RUST_COMMENT_RENDER_LIGHT) return light_rewrite_comment(text, c.shape.indent, c.config, doc);
                return rewrite_comment_inner(text, c.block_style,
                    mk_style(static_cast<CommentStyleKind>(style), marker(custom)), c.shape, c.config, doc);
            }();
            if (!rewritten) {
                c.failure = std::move(rewritten);
                return false;
            }
            str_append(buffer, comment_view(*rewritten));
            return true;
        }, &state);
    std::string rewritten = take_comment_text(out);
    if (status == RUST_COMMENT_LAYOUT_BOUNDARY) panic("comment.rs: byte index is not a char boundary");
    if (status == RUST_COMMENT_LAYOUT_FAILED) return std::move(state.failure);
    return rewritten;
}

// ---------------------------------------------------------------------------
// CodeBlockAttribute, ItemizedBlock, CommentRewrite (only fully exercised with
// wrap_comments / normalize_comments / format_code_in_doc_comments on).

static std::string itemized_block_quote_start(std::string_view line, std::string line_start, size_t remove_indent);

struct ItemizedBlock {
    std::vector<std::string> lines_;
    size_t indent = 0;
    std::string opener;
    std::string line_start;

    static std::optional<size_t> get_marker_length(std::string_view trimmed) {
        size_t width = rust_format_doc_list_marker(comment_view(trimmed));
        return width ? std::optional<size_t>(width) : std::nullopt;
    }

    // ItemizedBlock::new
    static std::optional<ItemizedBlock> new_(std::string_view line) {
        auto marker_length = get_marker_length(trim_start(line));
        if (!marker_length) return std::nullopt;
        size_t space_to_marker = leading_ws_chars(line);
        size_t ind = space_to_marker + *marker_length;
        std::string ls = repeat(" ", ind);
        // Markdown blockquote start with a "> "
        if (starts_with(trim_start(line), ">")) {
            ls = itemized_block_quote_start(line, ls, 2);
            ind = ls.size();
        }
        ItemizedBlock ib;
        ib.lines_.push_back(std::string(slice_from(line, ind)));
        ib.indent = ind;
        ib.opener = std::string(line.substr(0, ind));
        ib.line_start = std::move(ls);
        return ib;
    }

    StringFormat create_string_format(const StringFormat& fmt) const {
        StringFormat f(Shape::legacy(sat_sub(fmt.shape.width, indent), Indent::empty()), *fmt.config);
        f.opener = "";
        f.closer = "";
        f.line_start = "";
        f.line_end = "";
        f.trim_end = true;
        return f;
    }

    bool add_line(std::string_view line) {
        if (!get_marker_length(trim_start(line)) && indent <= leading_ws_chars(line)) {
            lines_.push_back(std::string(line));
            return true;
        }
        return false;
    }

    std::string trimmed_block_as_string() const {
        std::string acc;
        for (const auto& line : lines_) {
            acc += trim_start(line);
            acc += ' ';
        }
        return acc;
    }

    std::string original_block_as_string() const { return join(lines_, "\n"); }
};

static std::string itemized_block_quote_start(std::string_view line, std::string line_start, size_t remove_indent) {
    size_t quote_level = rust_format_doc_quote_depth(comment_view(line));
    for (size_t k = 0; k < remove_indent; k++) pop_char(line_start);
    for (size_t k = 0; k < quote_level; k++) line_start += "> ";
    return line_start;
}

struct CommentRewrite {
    std::string result;
    RustFormatDocFence fence{};
    bool is_prev_line_multi_line = false;
    std::optional<ItemizedBlock> item_block;
    std::string comment_line_separator;
    std::string indent_str;
    size_t max_width = 0;
    Indent fmt_indent;
    StringFormat fmt;

    std::string opener;
    std::string closer;
    std::string line_start;
    CommentStyle style;

    CommentRewrite(std::string_view orig, bool block_style, Shape shape, const Config& config)
        : fmt(shape, config) {
        CommentStyle st = block_style ? mk_style(CommentStyleKind::SingleBullet)
                                      : comment_style(orig, config.normalize_comments());
        std::string_view op = st.opener(), cl = st.closer(), ls = st.line_start();
        auto mw = checked_sub(shape.width, cl.size() + op.size());
        max_width = mw ? *mw : 1;
        indent_str = shape.indent.to_string_with_newline(config);
        result.reserve(orig.size() * 2);
        comment_line_separator = indent_str + std::string(ls);
        fmt_indent = shape.indent;
        fmt.opener = "";
        fmt.closer = "";
        fmt.line_start = ls;
        fmt.line_end = "";
        fmt.shape = Shape::legacy(max_width, shape.indent);
        fmt.trim_end = true;
        opener = std::string(op);
        closer = std::string(cl);
        line_start = std::string(ls);
        style = st;
        result += op;
    }

    ~CommentRewrite() { str_free(&fence.buffer); }

    static std::string join_block(std::string_view s, std::string_view sep) {
        Str out = STR_INIT;
        rust_format_comment_join_block(&out, comment_view(s), comment_view(sep));
        return take_comment_text(out);
    }

    bool buffer_contains_comment() const { return result.size() != opener.size(); }

    void push_item_block(const ItemizedBlock& ib) {
        fmt.shape = Shape::legacy(max_width, fmt_indent);
        StringFormat item_fmt = ib.create_string_format(fmt);
        result += ib.opener;
        Opt s = rewrite_string(ib.trimmed_block_as_string(), item_fmt, sat_sub(max_width, ib.indent));
        if (s) {
            result += join_block(*s, comment_line_separator + ib.line_start);
        } else {
            result += join_block(ib.original_block_as_string(), comment_line_separator);
        }
    }

    std::string finish() {
        Str rendered = STR_INIT;
        rust_format_doc_fence_finish(&fence, comment_view(comment_line_separator), &rendered);
        result += take_comment_text(rendered);
        if (item_block) {
            // the last few lines are part of an itemized block
            fmt.shape = Shape::legacy(max_width, fmt_indent);
            // only push a comment_line_separator for ItemizedBlocks if the comment is not empty
            if (buffer_contains_comment()) result += comment_line_separator;
            push_item_block(*item_block);
        }
        result += closer;
        if (ends_with(result, opener) && ends_with(opener, " ")) {
            // Trailing space.
            pop_char(result);
        }
        return result;
    }

    bool handle_line(std::string_view line, bool has_leading_whitespace, bool is_last,
                     bool multiline_original, bool is_doc_comment) {
        bool needs_new_comment_line =
            (style.is_block_comment() && multiline_original) || buffer_contains_comment();

        if (item_block) {
            if (item_block->add_line(line)) return false;
            is_prev_line_multi_line = false;
            // only push a comment_line_separator if we need to start a new comment line
            if (needs_new_comment_line) result += comment_line_separator;
            push_item_block(*item_block);
        } else if (fence.kind) {
            Str rendered = STR_INIT;
            rust_format_doc_fence_line(&fence, comment_view(line), comment_view(comment_line_separator), &rendered);
            result += take_comment_text(rendered);
            return false;
        }

        item_block.reset();
        if (!rust_format_doc_fence_start(&fence, comment_view(line)) && fmt.config->wrap_comments()) {
            if (auto ib = ItemizedBlock::new_(line)) {
                item_block = std::move(*ib);
                return false;
            }
        }

        RustFormatDocLine decision = rust_format_doc_line(
            comment_view(opener), comment_view(result), comment_view(line), has_leading_whitespace,
            is_prev_line_multi_line, is_last, multiline_original, !closer.empty());
        switch (decision.prefix) {
        case RUST_DOC_PREFIX_SPACE: result.push_back(' '); break;
        case RUST_DOC_PREFIX_COMMENT: result += comment_line_separator; break;
        case RUST_DOC_PREFIX_INDENT: result += indent_str; break;
        default: break;
        }
        if (decision.trim_space && ends_with(result, " ")) pop_char(result);
        if (decision.action == RUST_DOC_LINE_SKIP) return false;
        if (decision.action == RUST_DOC_LINE_FINISH) return true;

        bool should_wrap_comment =
            rust_format_doc_wrap_line(comment_view(line), is_doc_comment, fmt.config->wrap_comments(), fmt.shape.width);
        if (should_wrap_comment) {
            Opt s = rewrite_string(line, fmt, max_width);
            if (s) {
                is_prev_line_multi_line = contains(*s, '\n');
                result += *s;
            } else if (is_prev_line_multi_line) {
                // We failed to put the current `line` next to the previous `line`.
                // Remove the trailing space, then start rewrite on the next line.
                pop_char(result);
                result += comment_line_separator;
                fmt.shape = Shape::legacy(max_width, fmt_indent);
                Opt s2 = rewrite_string(line, fmt, max_width);
                if (s2) {
                    is_prev_line_multi_line = contains(*s2, '\n');
                    result += *s2;
                } else {
                    is_prev_line_multi_line = false;
                    result += line;
                }
            } else {
                is_prev_line_multi_line = false;
                result += line;
            }

            if (is_prev_line_multi_line) {
                // 1 = " "
                size_t offset = rust_format_doc_wrap_offset(comment_view(result), line_start.size());
                fmt.shape = Shape{sat_sub(max_width, offset), fmt_indent, fmt.shape.offset + offset};
            } else {
                fmt.shape = Shape::legacy(max_width, fmt_indent);
            }
        } else {
            if (line.empty() && ends_with(result, " ") && !is_last) {
                // Remove space if this is an empty comment or a doc comment.
                pop_char(result);
            }
            if (fence.kind && is_prev_line_multi_line) result += comment_line_separator;
            result += line;
            fmt.shape = Shape::legacy(max_width, fmt_indent);
            is_prev_line_multi_line = false;
        }
        return false;
    }
};

static RewriteResult rewrite_comment_inner(std::string_view orig, bool block_style, CommentStyle style, Shape shape,
                                           const Config& config, bool is_doc_comment) {
    CommentRewrite rewriter(orig, block_style, shape, config);
    struct Context {
        CommentRewrite& rewriter;
        bool doc;
    } state{rewriter, is_doc_comment};
    bool valid = rust_format_doc_content(
        comment_view(orig), static_cast<uint8_t>(style.kind), comment_view(style.custom), is_doc_comment,
        config.normalize_comments(), [](void* opaque, StrView line, bool leading, bool last, bool multiline) {
            auto& c = *static_cast<Context*>(opaque);
            return c.rewriter.handle_line(marker(line), leading, last, multiline, c.doc);
        }, &state);
    if (!valid) panic("comment.rs: byte index is not a char boundary");
    return rewriter.finish();
}

/// Given the span, rewrite the missing comment inside it if available.
RewriteResult rewrite_missing_comment(Span span, Shape shape, const RewriteContext& ctx) {
    std::string_view missing_snippet = ctx.snippet(span);
    std::string_view trimmed_snippet = trim(missing_snippet);
    // check the span starts with a comment
    size_t pos = trimmed_snippet.find('/');
    if (!trimmed_snippet.empty() && pos != std::string_view::npos) {
        return rewrite_comment(trimmed_snippet, false, shape, *ctx.config);
    }
    return std::string();
}

RewriteResult recover_missing_comment_in_span(Span span, Shape shape, const RewriteContext& ctx, size_t used_width) {
    RewriteResult mc = rewrite_missing_comment(span, shape, ctx);
    if (!mc) return mc;
    if (mc->empty()) return std::string();
    std::string indent = shape.indent.to_string_with_newline(*ctx.config);
    Str out = STR_INIT;
    if (!rust_format_comment_recover(&out, comment_view(*mc), comment_view(ctx.snippet(span)),
                                     comment_view(indent), used_width, ctx.config->max_width())) {
        str_free(&out);
        return Err(RewriteError::unknown());
    }
    return take_comment_text(out);
}

/// Trims whitespace and aligns to indent, but otherwise does not change comments.
static std::string light_rewrite_comment(std::string_view orig, Indent offset, const Config& config,
                                         bool is_doc_comment) {
    std::string indent = offset.to_string_with_newline(config);
    Str out = STR_INIT;
    if (!rust_format_comment_light(&out, comment_view(orig), comment_view(indent), is_doc_comment)) {
        str_free(&out);
        panic("comment.rs: byte index is not a char boundary");
    }
    return take_comment_text(out);
}

// ===========================================================================
// CharClasses

namespace {

static_assert(static_cast<uint8_t>(FullCodeCharKind::Normal) == RUST_COMMENT_NORMAL);
static_assert(static_cast<uint8_t>(FullCodeCharKind::StartComment) == RUST_COMMENT_START);
static_assert(static_cast<uint8_t>(FullCodeCharKind::InComment) == RUST_COMMENT_BODY);
static_assert(static_cast<uint8_t>(FullCodeCharKind::EndComment) == RUST_COMMENT_END);
static_assert(static_cast<uint8_t>(FullCodeCharKind::InStringCommented) == RUST_COMMENT_STRING);
static_assert(static_cast<uint8_t>(FullCodeCharKind::InString) == RUST_CODE_STRING);

bool scan_found(uint8_t status) {
    switch (status) {
    case RUST_SCAN_BAD_DEPTH: panic("comment.rs: CharClasses BlockComment(0)");
    case RUST_SCAN_BAD_OPEN: panic("comment.rs: CharClasses BlockCommentOpening");
    case RUST_SCAN_BAD_CLOSE: panic("comment.rs: CharClasses BlockCommentClosing");
    case RUST_SCAN_BAD_BOUNDARY: panic("comment.rs: byte index is not a char boundary");
    case RUST_SCAN_BAD_SLICE: panic("comment.rs: UngroupedCommentCodeSlices");
    case RUST_SCAN_BAD_HEADER: panic("comment.rs: remove_comment_header slice");
    case RUST_SCAN_NOT_COMMENT: panic("comment.rs: string is not a comment");
    default: return status == RUST_SCAN_CHAR;
    }
}


class CharClasses {
public:
    explicit CharClasses(std::string_view text) : scan_{sv_make(text.data(), text.size()), 0, 0, 0, 0} {}

    std::optional<ClassifiedChar> next() {
        RustFormatScannedChar ch;
        if (!scan_found(rust_format_comment_next(&scan_, &ch))) return std::nullopt;
        return ClassifiedChar{static_cast<FullCodeCharKind>(ch.kind), ch.pos, ch.codepoint, ch.len};
    }

private:
    RustFormatCommentScan scan_;
};

}  // namespace

bool fcck_is_comment(FullCodeCharKind k) {
    return rust_format_class_is_comment(static_cast<uint8_t>(k));
}

bool fcck_inside_comment(FullCodeCharKind k) {
    switch (k) {
        case FullCodeCharKind::InComment:
        case FullCodeCharKind::StartStringCommented:
        case FullCodeCharKind::InStringCommented:
        case FullCodeCharKind::EndStringCommented: return true;
        default: return false;
    }
}

bool fcck_is_string(FullCodeCharKind k) {
    return k == FullCodeCharKind::InString || k == FullCodeCharKind::StartString;
}

bool fcck_is_commented_string(FullCodeCharKind k) {
    return k == FullCodeCharKind::InStringCommented || k == FullCodeCharKind::StartStringCommented;
}

CodeCharKind fcck_to_codecharkind(FullCodeCharKind k) {
    return fcck_is_comment(k) ? CodeCharKind::Comment : CodeCharKind::Normal;
}

std::vector<ClassifiedChar> char_classes(std::string_view s) {
    std::vector<ClassifiedChar> out;
    out.reserve(s.size());
    CharClasses it(s);
    while (auto c = it.next()) out.push_back(*c);
    return out;
}

std::optional<size_t> find_uncommented(std::string_view s, std::string_view pat) {
    size_t offset;
    if (!scan_found(rust_format_find_uncommented(comment_view(s), comment_view(pat), false, &offset)))
        return std::nullopt;
    return offset;
}

std::optional<size_t> find_last_uncommented(std::string_view s, std::string_view pat) {
    size_t offset;
    if (!scan_found(rust_format_find_uncommented(comment_view(s), comment_view(pat), true, &offset)))
        return std::nullopt;
    return offset;
}

std::optional<size_t> find_comment_end(std::string_view s) {
    size_t offset;
    if (!scan_found(rust_format_find_comment_end(comment_view(s), &offset))) return std::nullopt;
    return offset;
}

bool contains_comment(std::string_view text) {
    return scan_found(rust_format_contains_comment(comment_view(text)));
}

std::vector<std::pair<FullCodeCharKind, std::string>> line_classes(std::string_view s) {
    std::vector<std::pair<FullCodeCharKind, std::string>> out;
    RustFormatCommentScan scan{comment_view(s), 0, 0, 0, 0};
    StrView line;
    uint8_t kind;
    while (scan_found(rust_format_comment_line(&scan, &line, &kind)))
        out.emplace_back(static_cast<FullCodeCharKind>(kind), std::string(line.ptr, line.len));
    return out;
}

namespace {
using CommentSlices = std::vector<std::tuple<CodeCharKind, size_t, std::string_view>>;

CommentSlices collect_comment_slices(std::string_view source, bool grouped) {
    CommentSlices out;
    scan_found(rust_format_comment_slices(comment_view(source), grouped,
        [](void* data, bool comment, size_t offset, StrView text) {
            static_cast<CommentSlices*>(data)->emplace_back(
                comment ? CodeCharKind::Comment : CodeCharKind::Normal, offset, std::string_view(text.ptr, text.len));
        }, &out));
    return out;
}
}  // namespace

std::vector<std::tuple<CodeCharKind, size_t, std::string_view>> ungrouped_comment_code_slices(std::string_view s) {
    return collect_comment_slices(s, false);
}

std::vector<std::tuple<CodeCharKind, size_t, std::string_view>> comment_code_slices(std::string_view s) {
    return collect_comment_slices(s, true);
}

// ---------------------------------------------------------------------------
// recover_comment_removed / changed_comment_content / CommentReducer

static bool changed_comment_content(std::string_view original, std::string_view rewritten) {
    bool changed;
    scan_found(rust_format_comment_content_changed(comment_view(original), comment_view(rewritten), &changed));
    return changed;
}

std::string recover_comment_removed(std::string new_, Span span, const RewriteContext& ctx) {
    std::string_view snippet = ctx.snippet(span);
    if (snippet != new_ && changed_comment_content(snippet, new_)) {
        // We missed some comments. Warn and keep the original text.
        if (ctx.config->error_on_unformatted()) ctx.state->has_unformatted_code = true;  // LostComment
        return std::string(snippet);
    }
    return new_;
}

bool filtered_str_fits(std::string_view source, size_t max_width, Shape shape) {
    bool fits;
    scan_found(rust_format_filtered_fits(comment_view(source), shape.width, max_width,
                                         shape.used_width() + shape.width, &fits));
    return fits;
}

// ===========================================================================
// string.rs

Opt rewrite_string(std::string_view orig, const StringFormat& fmt, size_t newline_max_chars) {
    std::string indent = fmt.shape.indent.to_string(*fmt.config);
    RustFormatStringLayout layout{comment_view(fmt.opener), comment_view(fmt.closer), comment_view(fmt.line_start),
                                   comment_view(fmt.line_end), comment_view(indent), fmt.shape.width,
                                   fmt.config->max_width(), newline_max_chars, fmt.trim_end};
    Str out = STR_INIT;
    bool ok = rust_format_wrap_string(&out, comment_view(orig), layout);
    std::string rewritten = take_comment_text(out);
    if (!ok) return std::nullopt;
    return wrap_str(std::move(rewritten), fmt.config->max_width(), fmt.shape);
}

}  // namespace rustfmt
