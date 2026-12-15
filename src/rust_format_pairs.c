// Paired expression layout ported from rustfmt (MIT OR Apache-2.0).
#include "rust_format_pairs.h"

#include "rust_format_text.h"

RustFormatOperands rust_format_flatten_pairs(const void* root, uint8_t op, RustFormatReadBinary read) {
    RustFormatOperands stack = ARRAY_INIT;
    RustFormatOperands output = ARRAY_INIT;
    const void* node = root;
    for (;;) {
        RustFormatBinaryNode binary = read(node);
        if (binary.binary && binary.op == op) {
            array_push(&stack, binary.rhs);
            node = binary.lhs;
            continue;
        }
        array_push(&output, node);
        if (stack.len == 0) break;
        node = array_pop(&stack);
    }
    array_free(&stack);
    return output;
}

static StrView first_line(StrView text) {
    size_t newline = sv_find_char(text, '\n', 0);
    return newline == SV_NPOS ? text : sv_sub(text, 0, newline);
}

static StrView last_line(StrView text) {
    size_t newline = sv_rfind_char(text, '\n');
    return newline == SV_NPOS ? text : sv_tail(text, newline + 1);
}

bool rust_format_pair_fits(StrView lhs, StrView rhs, size_t infix, size_t suffix, size_t width, size_t tab_spaces) {
    StrView first = first_line(rhs);
    // The Rust lines iterator strips CR only on a line that ends in LF.
    bool multiline = first.len != rhs.len;
    StrView trimmed = first;
    if (multiline && trimmed.len && trimmed.ptr[trimmed.len - 1] == '\r') --trimmed.len;
    if (multiline && lhs.len > tab_spaces && !(trimmed.len && trimmed.ptr[trimmed.len - 1] == '{')) return false;
    return rust_format_display_width(last_line(lhs)) + infix + rust_format_display_width(first) + suffix <= width;
}

bool rust_format_pair_tail_fits(StrView result, StrView last, size_t prefix_len, size_t width, size_t tab_spaces) {
    StrView first = first_line(result);
    if (rust_format_display_width(first) > width) return false;
    if (first.len == result.len || (last.len && last.ptr[0] == '{')) return true;
    return !(last.len && last.ptr[0] == '(') && prefix_len <= tab_spaces;
}

static size_t subtract_width(size_t width, size_t amount) {
    return amount < width ? width - amount : 0;
}

static bool pair_rhs_shape(RustFormatShape* shape, size_t left, size_t right) {
    if (!rust_format_sub_shape(shape, left, false)) return false;
    shape->offset += left;
    return rust_format_sub_shape(shape, right, false);
}

bool rust_format_rewrite_pair(StrView prefix, StrView infix, StrView suffix, RustFormatShape shape,
                              bool separator_back, size_t max_width, size_t tab_spaces,
                              const RustFormatPairOps* ops, void* context) {
    size_t used = shape.indent.block + shape.offset;
    RustFormatShape lhs = shape;
    size_t overhead = separator_back ? used + prefix.len + rust_format_trim_end(infix).len : used;
    lhs.width = subtract_width(max_width, overhead);
    StrView text;
    if (!ops->rewrite(context, false, lhs, &text)) return false;
    ops->append(context, prefix);
    ops->append(context, text);

    StrView left = ops->output(context);
    RustFormatShape rhs = shape;
    if (pair_rhs_shape(&rhs, rust_format_display_width(last_line(left)) + infix.len, suffix.len) &&
        ops->rewrite(context, true, rhs, &text) &&
        rust_format_pair_fits(left, text, infix.len, suffix.len, shape.width, tab_spaces)) {
        ops->append(context, infix);
        ops->append(context, text);
        ops->append(context, suffix);
        return true;
    }

    rhs.indent = rust_format_block_indent(shape.indent, tab_spaces);
    rhs.offset = rhs.indent.alignment;
    rhs.width = subtract_width(max_width, rhs.indent.block + rhs.indent.alignment);
    if (!rust_format_sub_shape(&rhs, subtract_width(max_width, used + shape.width), false)) {
        ops->exceeds(context, rhs.width);
        return false;
    }
    StrView separator = separator_back ? rust_format_trim_end(infix) : rust_format_trim_start(infix);
    if (!separator_back && !pair_rhs_shape(&rhs, separator.len, 0)) {
        ops->exceeds(context, rhs.width);
        return false;
    }
    if (!ops->rewrite(context, true, rhs, &text)) return false;
    if (separator_back) ops->append(context, separator);
    ops->newline_indent(context, rhs.indent);
    if (!separator_back) ops->append(context, separator);
    ops->append(context, text);
    ops->append(context, suffix);
    return true;
}

static void append_separator(const RustFormatChainOps* ops, void* context, StrView separator, bool leading_space) {
    if (leading_space) ops->append(context, SV_LIT(" "));
    ops->append(context, separator);
    ops->append(context, SV_LIT(" "));
}

static bool horizontal_chain(size_t count, StrView separator, RustFormatShape shape, size_t tab_spaces,
                             const RustFormatChainOps* ops, void* context) {
    for (size_t i = 0; i + 1 < count; ++i) {
        StrView text;
        if (!ops->default_operand(context, i, &text) || first_line(text).len != text.len ||
            ops->output(context).len > shape.width) return false;
        ops->append(context, text);
        append_separator(ops, context, separator, true);
    }
    StrView prefix = ops->output(context);
    RustFormatShape tail = shape;
    tail.indent.alignment = 0;
    StrView text;
    if (!pair_rhs_shape(&tail, rust_format_display_width(last_line(prefix)), 0) ||
        !ops->rewrite_operand(context, count - 1, tail, &text)) return false;
    ops->append(context, text);
    return rust_format_pair_tail_fits(ops->output(context), text, prefix.len, shape.width, tab_spaces) &&
           ops->fits(context);
}

bool rust_format_rewrite_chain(size_t count, StrView separator, RustFormatShape shape,
                               size_t max_width, size_t tab_spaces, bool allow_horizontal,
                               const RustFormatChainOps* ops, void* context) {
    if (allow_horizontal && horizontal_chain(count, separator, shape, tab_spaces, ops, context)) return true;
    ops->reset(context);
    size_t used = shape.indent.block + shape.offset;
    RustFormatShape nested = rust_format_block_shape(shape, tab_spaces);
    nested.width = subtract_width(max_width, nested.indent.block + nested.indent.alignment);
    if (!rust_format_sub_shape(&nested, subtract_width(max_width, used + shape.width), false)) {
        ops->exceeds(context, nested.width);
        return false;
    }

    StrView text;
    if (!ops->default_operand(context, 0, &text)) return false;
    ops->append(context, text);
    for (size_t i = 1; i < count; ++i) {
        StrView output = ops->output(context);
        StrView last = last_line(output);
        size_t offset = last.len == output.len ? used : 0;
        if (rust_format_display_width(last) + offset <= nested.indent.block + nested.offset) {
            StrView trimmed = rust_format_trim_end(rust_format_trim_start(last));
            RustFormatShape line = shape;
            if (pair_rhs_shape(&line, separator.len + 2 + rust_format_display_width(trimmed), 0) &&
                ops->rewrite_operand(context, i, line, &text)) {
                append_separator(ops, context, separator, true);
                ops->append(context, text);
                continue;
            }
        }
        ops->newline_indent(context, nested.indent);
        append_separator(ops, context, separator, false);
        if (!ops->default_operand(context, i, &text)) return false;
        ops->append(context, text);
    }
    return true;
}
