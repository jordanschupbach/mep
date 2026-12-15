#include "rust_format_chain_core.h"

static size_t line_count(StrView text) {
    size_t count = 0;
    StrView line;
    while (rust_format_next_line(&text, &line)) ++count;
    return count;
}

uint8_t rust_format_chain_last(RustFormatChainLast in, const RustFormatChainLastOps* ops, void* context,
                               StrView* out, bool* fits_single_line) {
    StrView root = ops->text(context, 0);
    bool extend = in.may_extend && rust_format_last_line_extendable(root);
    size_t used = (extend ? rust_format_last_line_width(root) : 0) + in.tries;
    bool comments = false;
    for (size_t i = 0; i < in.children; ++i) comments |= ops->comment(context, i);
    bool multiline = false;
    for (size_t i = 0; i < in.rewrites; ++i) {
        StrView text = ops->text(context, i);
        if (!extend) used += rust_format_display_width(text);
        multiline |= sv_find_char(text, '\n', 0) != SV_NPOS;
    }
    size_t width = in.outer.width;
    if (in.total_children != 1 && width > in.chain_width) width = in.chain_width;
    size_t budget = width > used ? width - used : 0;
    bool inline_chain = !comments && !multiline && budget > 0;

    RustFormatShape last = inline_chain ? in.outer : in.child;
    size_t reserve = in.tries;
    if (!inline_chain && !extend) reserve += in.rhs_overhead;
    if (!rust_format_sub_shape(&last, reserve, false))
        return inline_chain ? RUST_CHAIN_LAST_OUTER_WIDTH : RUST_CHAIN_LAST_CHILD_WIDTH;

    StrView preferred = {0};
    *fits_single_line = false;
    if (inline_chain || extend) {
        RustFormatShape attempt = last;
        StrView overflow;
        if (rust_format_sub_shape(&attempt, used, false)) {
            attempt.offset += used;
            if (ops->rewrite(context, attempt, &overflow)) {
                bool fits = rust_format_first_line_width(overflow) <= budget;
                size_t lines = line_count(overflow);
                if (fits && lines >= 5) {
                    preferred = overflow;
                    *fits_single_line = inline_chain;
                } else {
                    RustFormatShape vertical = in.child;
                    if (!rust_format_sub_shape(&vertical, in.rhs_overhead + in.tries, false))
                        return RUST_CHAIN_LAST_CHILD_WIDTH;
                    StrView next;
                    bool have_next = ops->rewrite(context, vertical, &next);
                    if (have_next && (!fits || line_count(next) < lines)) {
                        preferred = next;
                    } else {
                        preferred = overflow;
                        *fits_single_line = fits && inline_chain;
                    }
                }
            }
        }
    }

    /* The fallback is eager even if a preferred rewrite already exists. */
    StrView fallback;
    if (!ops->rewrite(context, last, &fallback)) return RUST_CHAIN_LAST_REWRITE;
    *out = preferred.ptr ? preferred : fallback;
    return RUST_CHAIN_LAST_OK;
}

bool rust_format_chain_extend_root(Str* root, size_t count, RustFormatShape shape, size_t tab_spaces,
                                   RustFormatChainChildComment comment, RustFormatChainRootRewrite rewrite,
                                   void* context, size_t* consumed, bool* ends_with_block) {
    size_t width = tab_spaces > shape.offset ? tab_spaces - shape.offset : 0;
    size_t i = 0;
    while (i < count && root->len <= width && sv_find_char(str_view(root), '\n', 0) == SV_NPOS) {
        if (comment(context, i)) break;
        RustFormatShape use = shape;
        if (!rust_format_sub_shape(&use, root->len, false)) {
            *consumed = i;
            return false;
        }
        use.offset += root->len;
        if (!rewrite(context, i, use, root)) break;
        *ends_with_block = rust_format_last_line_extendable(str_view(root));
        ++i;
    }
    *consumed = i;
    return true;
}

void rust_format_chain_join(Str* out, size_t count, size_t children, StrView connector, bool single_line,
                            RustFormatChainTextAt text, RustFormatChainChildComment back_comment,
                            const void* context) {
    if (!count) return;
    str_append(out, text(context, 0));
    for (size_t i = 1; i < count && i - 1 < children; ++i) {
        if (back_comment(context, i - 1)) str_push(out, ' ');
        else if (!single_line) str_append(out, connector);
        str_append(out, text(context, i));
    }
}

bool rust_format_chain_post_comment(StrView snippet) {
    return sv_find_char(snippet, '/', 0) < sv_find_char(snippet, '\n', 0);
}

bool rust_format_chain_maybe_post_comment(StrView snippet) {
    size_t i = 0;
    while (i < snippet.len && (snippet.ptr[i] == ' ' || snippet.ptr[i] == '\t')) ++i;
    return i == snippet.len || snippet.ptr[i] != '\n';
}

void rust_format_chain_trim_tries(Str* out, size_t count, RustFormatChainCharAt at, const void* context) {
    size_t start = out->len;
    size_t line = start;
    bool content = false;
    for (size_t i = 0; i < count; ++i) {
        RustFormatChainChar ch = at(context, i);
        if (ch.value == '\n') {
            if (line == start || content) str_push(out, '\n');
            else str_truncate(out, line);
            line = out->len;
            content = false;
        } else if (ch.value != '?' || !ch.normal) {
            str_append(out, ch.text);
            content |= !rust_format_unicode_whitespace(ch.value);
        }
    }
    if (!content) str_truncate(out, line);
}

bool rust_format_chain_only_tries(StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '?') return false;
    }
    return true;
}

void rust_format_chain_prefixes(const void* expr, RustFormatExprInspect inspect,
                                 RustFormatChainPrefix append, void* context) {
    bool method_receiver = false;
    while (expr) {
        append(context, expr, method_receiver);
        RustFormatExprView view = inspect(expr);
        method_receiver = view.kind == RUST_AST_EXPR_MethodCall;
        switch (view.kind) {
        case RUST_AST_EXPR_MethodCall:
        case RUST_AST_EXPR_Field:
        case RUST_AST_EXPR_Try:
        case RUST_AST_EXPR_Await:
        case RUST_AST_EXPR_Use:
            expr = view.lhs;
            break;
        case RUST_AST_EXPR_Yield:
            expr = view.prefix_yield ? NULL : view.lhs;
            break;
        default:
            return;
        }
    }
}
