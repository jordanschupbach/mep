#include "rust_format_expr_core.h"

#include "rust_format_comment_scan.h"
#include "rust_lex_text.h"

bool rust_format_expr_simple(const void* expression, RustFormatExprInfoAt read) {
    for (;;) {
        RustFormatExprInfo expr = read(expression);
        switch (expr.kind) {
        case RUST_AST_EXPR_Lit: return true;
        case RUST_AST_EXPR_Path: return expr.short_path;
        case RUST_AST_EXPR_Index:
        case RUST_AST_EXPR_Repeat:
            return rust_format_expr_simple(expr.lhs, read) && rust_format_expr_simple(expr.rhs, read);
        case RUST_AST_EXPR_AddrOf:
        case RUST_AST_EXPR_Cast:
        case RUST_AST_EXPR_Field:
        case RUST_AST_EXPR_Try:
        case RUST_AST_EXPR_Unary: expression = expr.lhs; break;
        default: return false;
        }
    }
}

bool rust_format_expr_nested_call(const void* expression, RustFormatExprInfoAt read) {
    for (;;) {
        RustFormatExprInfo expr = read(expression);
        switch (expr.kind) {
        case RUST_AST_EXPR_Call:
        case RUST_AST_EXPR_MacCall: return true;
        case RUST_AST_EXPR_AddrOf:
        case RUST_AST_EXPR_Try:
        case RUST_AST_EXPR_Unary:
        case RUST_AST_EXPR_Cast: expression = expr.lhs; break;
        default: return false;
        }
    }
}

bool rust_format_expr_overflow(const void* expression, RustFormatExprInfoAt read, bool single_block_arg,
                               bool combine_control, bool overflow_delimited) {
    for (;;) {
        RustFormatExprInfo expr = read(expression);
        if (expr.has_attributes) return false;
        switch (expr.kind) {
        case RUST_AST_EXPR_Match:
        case RUST_AST_EXPR_MacCall:
        case RUST_AST_EXPR_Call:
        case RUST_AST_EXPR_MethodCall:
        case RUST_AST_EXPR_Tup: return single_block_arg;
        case RUST_AST_EXPR_If:
        case RUST_AST_EXPR_ForLoop:
        case RUST_AST_EXPR_Loop:
        case RUST_AST_EXPR_While: return combine_control && single_block_arg;
        case RUST_AST_EXPR_Gen:
        case RUST_AST_EXPR_Block:
        case RUST_AST_EXPR_Closure:
        case RUST_AST_EXPR_TryBlock: return true;
        case RUST_AST_EXPR_Array:
        case RUST_AST_EXPR_Struct: return overflow_delimited || single_block_arg;
        case RUST_AST_EXPR_AddrOf:
        case RUST_AST_EXPR_Try:
        case RUST_AST_EXPR_Unary:
        case RUST_AST_EXPR_Cast: expression = expr.lhs; break;
        default: return false;
        }
    }
}

bool rust_format_expr_keep_string(StrView text, bool modern) {
    if (!modern) return false;
    StrView line;
    while (rust_format_next_line(&text, &line)) {
        if (text.len != 0 && !sv_ends_with(line, SV_LIT("\\"))) return false;
    }
    return true;
}

static bool closing_delimiter(uint32_t codepoint) {
    return codepoint == ')' || codepoint == '}' || codepoint == ']';
}

uint8_t rust_format_expr_trailing_comma(StrView text, bool* trailing) {
    RustFormatCommentScan scan = {.input = text};
    RustFormatScannedChar ch;
    uint32_t previous = 0;
    uint8_t status;
    *trailing = false;
    while ((status = rust_format_comment_next(&scan, &ch)) == RUST_SCAN_CHAR) {
        uint32_t c = ch.codepoint;
        if (rust_format_class_is_comment(ch.kind) || rust_format_unicode_whitespace(c)) continue;
        if (closing_delimiter(c)) {
            *trailing = *trailing && !closing_delimiter(previous);
        } else {
            *trailing = c == ',';
        }
        previous = c;
    }
    return status;
}

bool rust_format_expr_paren(const void* expression, RustFormatSourceRange span, RustFormatShape shape,
                            size_t max_width, size_t tab_spaces, bool remove_nested,
                            const RustFormatParenOps* ops, void* context) {
    RustFormatSourceRange before, after;
    StrView pre, post, body;
    for (;;) {
        RustFormatParenExpr expr = ops->inspect(expression);
        before = (RustFormatSourceRange){span.lo + 1, expr.comment_start};
        after = (RustFormatSourceRange){expr.span.hi, span.hi - 1};
        if (!ops->rewrite(context, RUST_FORMAT_PAREN_BEFORE, expression, before, shape, &pre) ||
            !ops->rewrite(context, RUST_FORMAT_PAREN_AFTER, expression, after, shape, &post)) return false;
        if (!remove_nested || !expr.nested || pre.len || post.len) break;
        span = expr.span;
        expression = expr.nested;
    }

    RustFormatShape inner = shape;
    ++inner.offset;
    if (!rust_format_sub_shape(&inner, 2, false)) {
        ops->exceeds(context, shape.width, span);
        return false;
    }
    if (!ops->rewrite(context, RUST_FORMAT_PAREN_EXPRESSION, expression, span, inner, &body)) return false;

    bool multiline = sv_find(pre, SV_LIT("//"), 0) != SV_NPOS || sv_find(post, SV_LIT("//"), 0) != SV_NPOS;
    if (multiline) {
        RustFormatIndent indent = rust_format_block_indent(shape.indent, tab_spaces);
        size_t width = indent.block + indent.alignment;
        inner = (RustFormatShape){width < max_width ? max_width - width : 0, indent, indent.alignment};
        if (!ops->rewrite(context, RUST_FORMAT_PAREN_BEFORE, expression, before, inner, &pre) ||
            !ops->rewrite(context, RUST_FORMAT_PAREN_AFTER, expression, after, inner, &post) ||
            !ops->rewrite(context, RUST_FORMAT_PAREN_EXPRESSION, expression, span, inner, &body)) return false;
    }

    ops->emit(context, SV_LIT("("));
    if (pre.len) {
        if (multiline) ops->indent(context, inner.indent);
        ops->emit(context, pre);
    }
    if (multiline) ops->indent(context, inner.indent);
    ops->emit(context, body);
    if (post.len) {
        if (multiline) ops->indent(context, inner.indent);
        ops->emit(context, post);
    }
    if (multiline) ops->indent(context, shape.indent);
    ops->emit(context, SV_LIT(")"));
    return true;
}

static bool offset_and_reserve(RustFormatShape* shape, size_t offset, size_t closing) {
    shape->offset += offset;
    return rust_format_sub_shape(shape, offset, false) && rust_format_sub_shape(shape, closing, false);
}

bool rust_format_expr_index(RustFormatShape shape, size_t max_width, size_t tab_spaces,
                            const RustFormatIndexOps* ops, void* context) {
    StrView base, original, retry;
    if (!ops->rewrite(context, RUST_FORMAT_INDEX_BASE, shape, &base)) return false;

    size_t rhs_used = shape.indent.block + shape.offset + shape.width;
    size_t rhs_overhead = rhs_used < max_width ? max_width - rhs_used : 0;
    bool multiline_base = sv_find_char(base, '\n', 0) != SV_NPOS;
    RustFormatShape inline_shape = shape;
    if (multiline_base) {
        inline_shape.width = max_width;
        inline_shape.offset = shape.indent.alignment;
    }
    bool have_original = offset_and_reserve(&inline_shape, rust_format_last_line_width(base) + 1,
                                     1 + (multiline_base ? rhs_overhead : 0)) &&
                         ops->rewrite(context, RUST_FORMAT_INDEX_INLINE, inline_shape, &original);
    StrView chosen;
    bool next_line = false;
    RustFormatIndent indent = rust_format_block_indent(shape.indent, tab_spaces);
    if (have_original && sv_find_char(original, '\n', 0) == SV_NPOS) {
        chosen = original;
    } else {
        size_t width = indent.block + indent.alignment;
        RustFormatShape retry_shape = {width < max_width ? max_width - width : 0, indent, indent.alignment};
        if (!offset_and_reserve(&retry_shape, 1, 1 + rhs_overhead)) {
            ops->exceeds(context, shape.width);
            return false;
        }
        bool have_retry = ops->rewrite(context, RUST_FORMAT_INDEX_NEXT_LINE, retry_shape, &retry);
        if (have_retry && (!have_original || sv_find_char(retry, '\n', 0) == SV_NPOS)) {
            chosen = retry;
            next_line = true;
        } else if (have_original) {
            chosen = original;
        } else {
            return false;
        }
    }
    ops->emit(context, base);
    if (next_line) ops->indent(context, indent);
    ops->emit(context, SV_LIT("["));
    ops->emit(context, chosen);
    ops->emit(context, SV_LIT("]"));
    return true;
}

static StrView first_rhs_line(StrView text) {
    StrView line = rust_format_first_line(text);
    if (line.len < text.len && sv_ends_with(line, SV_LIT("\r"))) --line.len;
    return line;
}

bool rust_format_prefer_next_rhs(StrView original, StrView next, RustFormatRhsTactic tactic) {
    if (tactic == RUST_FORMAT_RHS_FORCE_NEXT || sv_find_char(next, '\n', 0) == SV_NPOS) return true;
    RustFormatNewlines first_count = rust_format_count_lf_crlf(original);
    RustFormatNewlines next_count = rust_format_count_lf_crlf(next);
    if (first_count.lf + first_count.crlf > next_count.lf + next_count.crlf + 1) return true;
    StrView first_line = first_rhs_line(original);
    if (!first_line.len) return false;
    char last = first_line.ptr[first_line.len - 1];
    if (last != '(' && last != '{' && last != '[') return false;
    StrView next_line = first_rhs_line(next);
    return !next_line.len || next_line.ptr[next_line.len - 1] != last;
}

static size_t remaining_width(size_t width, size_t used) {
    return width > used ? width - used : 0;
}

bool rust_format_expr_rhs(StrView lhs, RustFormatShape shape, size_t max_width, size_t tab_spaces,
                          size_t infinite_width, RustFormatRhsTactic tactic, bool has_comment,
                          const RustFormatRhsOps* ops, void* context) {
    size_t indent_width = shape.indent.block + shape.indent.alignment;
    size_t lhs_indent = sv_find_char(lhs, '\n', 0) == SV_NPOS ? 0 : indent_width;
    size_t used = remaining_width(rust_format_last_line_width(lhs), lhs_indent) + 1;
    shape.offset += used;
    shape.width = remaining_width(shape.width, used);

    StrView original, next;
    bool have_original = ops->rewrite(context, shape, true, &original);
    if (have_original && !original.len) return true;
    if (have_original && sv_find_char(original, '\n', 0) == SV_NPOS &&
        rust_format_display_width(original) <= shape.width) {
        ops->emit(context, SV_LIT(" "));
        ops->emit(context, original);
        return true;
    }

    RustFormatIndent indent = rust_format_block_indent(shape.indent, tab_spaces);
    RustFormatShape retry = shape;
    size_t overhead = remaining_width(max_width, shape.indent.block + shape.offset + shape.width);
    if (tactic == RUST_FORMAT_RHS_FORCE_NEXT) {
        retry.width = remaining_width(max_width, indent_width);
        overhead = indent_width;
    } else {
        retry = (RustFormatShape){remaining_width(max_width, indent.block + indent.alignment), indent, indent.alignment};
    }
    if (!rust_format_sub_shape(&retry, overhead, false)) {
        ops->unknown(context);
        return false;
    }
    bool have_next = ops->rewrite(context, retry, false, &next);
    if (have_next && (!have_original || (ops->fits(context, next, retry) &&
                                        rust_format_prefer_next_rhs(original, next, tactic)))) {
        ops->indent(context, indent);
        ops->emit(context, next);
        return true;
    }

    if (!have_original) {
        if (tactic != RUST_FORMAT_RHS_ALLOW_OVERFLOW) return false;
        shape.width = infinite_width;
        if (!ops->rewrite(context, shape, false, &original)) return false;
    }
    if (!has_comment) ops->emit(context, SV_LIT(" "));
    ops->emit(context, original);
    return true;
}

const char* rust_format_unary_operator(RustAstUnOp op) {
    switch (op) {
    case RUST_AST_UN_Deref: return "*";
    case RUST_AST_UN_Not: return "!";
    case RUST_AST_UN_Neg: return "-";
    default: return "";
    }
}

const char* rust_format_borrow_operator(RustFormatBorrowKind kind, bool mutable_borrow) {
    switch (kind) {
    case RUST_FORMAT_BORROW_REF: return mutable_borrow ? "&mut " : "&";
    case RUST_FORMAT_BORROW_RAW: return mutable_borrow ? "&raw mut " : "&raw const ";
    case RUST_FORMAT_BORROW_PIN: return mutable_borrow ? "&pin mut " : "&pin const ";
    default: return "&";
    }
}

const char* rust_format_gen_keyword(RustFormatGenKind kind) {
    switch (kind) {
    case RUST_FORMAT_GEN_ASYNC: return "async";
    case RUST_FORMAT_GEN_GEN: return "gen";
    case RUST_FORMAT_GEN_ASYNC_GEN: return "async gen";
    default: return "";
    }
}

bool rust_format_expr_unary(StrView operator_text, bool prefix, RustFormatShape shape,
                            RustFormatRewriteUnary rewrite, RustFormatTextSink emit, void* context) {
    if (!rust_format_sub_shape(&shape, operator_text.len, false)) return false;
    if (prefix) shape.offset += operator_text.len;
    StrView operand;
    if (!rewrite(context, shape, &operand)) return false;
    if (prefix) emit(context, operator_text);
    emit(context, operand);
    if (!prefix) emit(context, operator_text);
    return true;
}

RustFormatEmptyBlock rust_format_expr_empty_block(StrView source, size_t width, bool has_comment,
                                                  bool has_statements, StrView* comment) {
    if (!has_comment && width >= 2) return RUST_FORMAT_BLOCK_EMPTY;
    StrView text = rust_format_trim_end(rust_format_trim_start(source));
    if (has_statements || !sv_starts_with(text, SV_LIT("{")) || !sv_ends_with(text, SV_LIT("}")))
        return RUST_FORMAT_BLOCK_MULTILINE;
    text = rust_format_trim_end(rust_format_trim_start(sv_sub(text, 1, text.len - 2)));
    if (sv_find_char(text, '\n', 0) != SV_NPOS || sv_starts_with(text, SV_LIT("//")) || text.len + 4 > width)
        return RUST_FORMAT_BLOCK_MULTILINE;
    *comment = text;
    return RUST_FORMAT_BLOCK_COMMENT;
}

bool rust_format_expr_single_block_shape(StrView prefix, RustFormatShape* shape) {
    size_t offset = rust_format_last_line_width(prefix);
    shape->offset += offset;
    return rust_format_sub_shape(shape, offset, false);
}

bool rust_format_expr_single_block_fits(StrView prefix, StrView label, StrView body, size_t width) {
    return prefix.len + label.len + body.len + 4 <= width &&
           sv_find_char(prefix, '\n', 0) == SV_NPOS && sv_find_char(label, '\n', 0) == SV_NPOS &&
           sv_find_char(body, '\n', 0) == SV_NPOS;
}

bool rust_format_expr_try_single_block(StrView multiline, bool allowed) {
    if (!allowed) return false;
    StrView line;
    for (size_t i = 0; rust_format_next_line(&multiline, &line); ++i) {
        if (i == 3) return false;
    }
    return true;
}

void rust_format_expr_emit_block(StrView prefix, StrView label, StrView body, bool spaced,
                                 RustFormatTextSink emit, void* context) {
    emit(context, prefix);
    emit(context, label);
    if (spaced) {
        emit(context, SV_LIT("{ "));
        emit(context, body);
        emit(context, SV_LIT(" }"));
    } else {
        emit(context, SV_LIT("{}"));
    }
}

RustFormatUnsafePrefix rust_format_expr_unsafe_prefix(StrView source, size_t brace, RustFormatShape* shape,
                                                       StrView* comment) {
    const size_t keyword_width = sizeof("unsafe") - 1;
    if (brace < keyword_width) return RUST_FORMAT_UNSAFE_BAD_OFFSET;
    StrView gap = sv_sub(source, keyword_width, brace - keyword_width);
    *comment = rust_format_trim_end(rust_format_trim_start(gap));
    if (!comment->len) return RUST_FORMAT_UNSAFE_PLAIN;
    if (!rust_format_sub_shape(shape, sizeof("unsafe  {") - 1, false)) return RUST_FORMAT_UNSAFE_EXCEEDS;
    shape->indent.alignment += sizeof("unsafe ") - 1;
    shape->offset = shape->indent.alignment;
    return RUST_FORMAT_UNSAFE_COMMENT;
}

void rust_format_expr_emit_unsafe_prefix(StrView comment, bool has_comment, RustFormatTextSink emit, void* context) {
    emit(context, SV_LIT("unsafe "));
    if (has_comment) {
        emit(context, comment);
        emit(context, SV_LIT(" "));
    }
}

const char* rust_format_struct_empty_suffix(size_t field_count, bool base, bool rest) {
    if (field_count || base) return NULL;
    return rest ? " { .. }" : " {}";
}

bool rust_format_struct_trailing_comma(bool inside_macro, bool original_comma, bool update, bool block_indent) {
    return (!inside_macro || original_comma) && !update && block_indent;
}

bool rust_format_struct_field_shape(RustFormatShape* shape, bool update) {
    size_t width = update ? 2 : 1;
    if (!rust_format_sub_shape(shape, width, false)) return false;
    if (update) shape->offset += width;
    return true;
}

void rust_format_struct_wrap(StrView fields, StrView attrs, bool has_attrs, bool single_line,
                             size_t one_line_width, RustFormatIndent outer, RustFormatIndent inner,
                             RustFormatTextSink emit, void (*indent)(void*, RustFormatIndent), void* context) {
    bool vertical = has_attrs || !single_line || fields.len > one_line_width ||
                    sv_find_char(fields, '\n', 0) != SV_NPOS;
    if (vertical) indent(context, inner);
    else emit(context, SV_LIT(" "));
    if (has_attrs) {
        emit(context, attrs);
        indent(context, inner);
    }
    emit(context, fields);
    if (vertical) indent(context, outer);
    else emit(context, SV_LIT(" "));
}

bool rust_format_struct_field(StrView name, StrView attrs, StrView separator, bool shorthand,
                              size_t prefix_width, RustFormatShape shape, size_t max_width, size_t tab_spaces,
                              const RustFormatFieldOps* ops, void* context) {
    if (attrs.len) {
        ops->emit(context, attrs);
        ops->indent(context, shape.indent);
    }
    ops->emit(context, name);
    if (shorthand) return true;

    size_t pad = remaining_width(prefix_width, name.len);
    size_t overhead = name.len + separator.len + pad;
    RustFormatShape inner = shape;
    if (!rust_format_sub_shape(&inner, overhead, false)) return false;
    inner.offset += overhead;
    StrView value;
    if (ops->rewrite(context, inner, &value)) {
        ops->emit(context, separator);
        for (size_t i = 0; i < pad; ++i) ops->emit(context, SV_LIT(" "));
    } else {
        RustFormatIndent nested = rust_format_block_indent(shape.indent, tab_spaces);
        inner = (RustFormatShape){remaining_width(max_width, nested.block + nested.alignment), nested, nested.alignment};
        if (!ops->rewrite(context, inner, &value)) return false;
        ops->emit(context, SV_LIT(":"));
        ops->indent(context, nested);
    }
    ops->emit(context, value);
    return true;
}

bool rust_format_expr_compact_if(StrView keyword, StrView condition, size_t width,
                                 RustFormatRewriteBranch rewrite, RustFormatTextSink emit, void* context) {
    const size_t overhead = keyword.len + condition.len + sizeof("  {  } else {  }") - 1;
    if (overhead > width || sv_find_char(condition, '\n', 0) != SV_NPOS) return false;
    size_t budget = width - overhead;
    StrView then_text, else_text;
    if (!rewrite(context, false, budget, &then_text) || then_text.len > budget ||
        !rewrite(context, true, budget - then_text.len, &else_text) || else_text.len > budget - then_text.len)
        return false;
    if (sv_find_char(then_text, '\n', 0) != SV_NPOS || sv_find_char(else_text, '\n', 0) != SV_NPOS)
        return false;
    emit(context, keyword);
    emit(context, SV_LIT(" "));
    emit(context, condition);
    emit(context, SV_LIT(" { "));
    emit(context, then_text);
    emit(context, SV_LIT(" } else { "));
    emit(context, else_text);
    emit(context, SV_LIT(" }"));
    return true;
}

void rust_format_expr_emit_else(StrView before, StrView after, StrView newline, bool force_newline,
                                RustFormatTextSink emit, void* context) {
    emit(context, before.ptr ? before : (force_newline ? newline : SV_LIT(" ")));
    emit(context, SV_LIT("else"));
    emit(context, after.ptr ? after : SV_LIT(" "));
}


static bool last_line_offsetted(StrView text, size_t column) {
    StrView line = rust_format_last_line(text);
    size_t indent = 0;
    for (size_t pos = 0; pos < line.len;) {
        size_t bytes = 1;
        uint32_t c = rust_lex_decode_utf8(line.ptr, line.len, pos, &bytes);
        if (!rust_format_unicode_whitespace(c)) break;
        if (++indent > column) return true;
        pos += bytes ? bytes : 1;
    }
    return false;
}

bool rust_format_expr_break_before_brace(StrView condition, size_t max_width, size_t start_column,
                                         size_t constrained_column, size_t prefix_width) {
    size_t budget = remaining_width(max_width, constrained_column + prefix_width + 2);
    return (sv_find_char(condition, '\n', 0) != SV_NPOS || condition.len > budget) &&
           (!rust_format_last_line_extendable(condition) || last_line_offsetted(condition, start_column));
}

size_t rust_format_expr_emit_condition(StrView label, StrView keyword, StrView condition,
                                       StrView before, StrView after, StrView alternate_separator,
                                       bool has_condition, bool break_before_brace,
                                       RustFormatTextSink emit, void* context) {
    emit(context, label);
    emit(context, keyword);
    if (before.ptr) emit(context, before);
    else if (condition.len && condition.ptr[0] != '\n') emit(context, SV_LIT(" "));
    emit(context, condition);
    if (after.ptr) emit(context, after);
    else if (has_condition || !before.ptr)
        emit(context, break_before_brace ? alternate_separator : SV_LIT(" "));

    return sv_find_char(condition, '\n', 0) != SV_NPOS
        ? rust_format_last_line_width(condition)
        : label.len + keyword.len + condition.len + 2;
}

bool rust_format_expr_control_body(StrView condition, size_t used_width, RustFormatShape shape, size_t max_width,
                                   bool nested_if, bool has_else, bool else_if,
                                   const RustFormatControlBodyOps* ops, void* context) {
    if (used_width == 0) {
        ops->emit(context, condition);
        return true;
    }

    RustFormatShape body_shape = shape;
    body_shape.width = remaining_width(shape.width, used_width);
    if ((has_else || nested_if) && body_shape.width > 1) body_shape.width = 1;
    StrView body;
    if (!ops->body(context, body_shape, &body)) return false;
    ops->emit(context, condition);
    ops->emit(context, body);

    if (has_else) {
        size_t indent_width = shape.indent.block + shape.indent.alignment;
        RustFormatShape keyword_shape = {remaining_width(max_width, indent_width), shape.indent,
                                         shape.indent.alignment};
        RustFormatShape else_shape = keyword_shape;
        if (!else_if && else_shape.width > 1) else_shape.width = 1;
        StrView alternative;
        bool ok = ops->alternative(context, else_shape, &alternative);
        ops->emit(context, ops->else_keyword(context, keyword_shape));
        if (!ok) return false;
        ops->emit(context, alternative);
    }
    return true;
}


bool rust_format_expr_control_header(RustFormatShape* shape, size_t max_width, bool nested_if) {
    shape->width = remaining_width(max_width, shape->indent.block + shape->offset);
    return !nested_if || offset_and_reserve(shape, sizeof("} else ") - 1, 0);
}

bool rust_format_expr_condition_shape(RustFormatShape* shape, size_t prefix, size_t connector) {
    return offset_and_reserve(shape, prefix, connector);
}

RustFormatShape rust_format_expr_condition_retry(RustFormatShape shape, size_t max_width, size_t tab_spaces) {
    RustFormatShape retry = rust_format_block_shape(shape, tab_spaces);
    retry.width = remaining_width(max_width, retry.indent.block + retry.indent.alignment);
    return retry;
}


RustFormatCommaPolicy rust_format_expr_comma(bool in_macro, bool original_comma, bool singleton) {
    if (in_macro) return original_comma ? RUST_FORMAT_COMMA_ALWAYS : RUST_FORMAT_COMMA_NEVER;
    return singleton ? RUST_FORMAT_COMMA_ALWAYS : RUST_FORMAT_COMMA_DEFAULT;
}

StrView rust_format_expr_raw_literal(StrView source) {
    return rust_format_trim_end(rust_format_trim_start(source));
}


bool rust_format_float_ends_in_dot(StrView symbol, StrView suffix) {
    return suffix.len == 0 && sv_ends_with(symbol, SV_LIT("."));
}

static bool range_space_before(const void* expression, RustFormatExprInfoAt read) {
    while (expression) {
        RustFormatExprInfo expr = read(expression);
        switch (expr.kind) {
        case RUST_AST_EXPR_Lit: return expr.float_ends_in_dot;
        case RUST_AST_EXPR_Unary: expression = expr.lhs; break;
        case RUST_AST_EXPR_Binary: expression = expr.rhs; break;
        default: return false;
        }
    }
    return false;
}

const char* rust_format_expr_range_separator(const void* lhs, const void* rhs, bool inclusive,
                                             RustFormatExprInfoAt read) {
    bool before = range_space_before(lhs, read);
    bool after = false;
    if (rhs) {
        RustFormatExprInfo expr = read(rhs);
        // A range without a lower bound must not merge with the leading range token.
        after = expr.kind == RUST_AST_EXPR_Range && !expr.lhs;
    }
    static const char* const separators[2][2][2] = {
        {{ "..", ".. " }, { " ..", " .. " }},
        {{ "..=", "..= " }, { " ..=", " ..= " }},
    };
    return separators[inclusive][before][after];
}

StrView rust_format_expr_typed_try_keyword(void) {
    return SV_LIT("try bikeshed ");
}

bool rust_format_expr_typed_try_shape(RustFormatShape* shape) {
    return rust_format_sub_shape(shape, rust_format_expr_typed_try_keyword().len, true) &&
           rust_format_sub_shape(shape, 2, false);
}

bool rust_format_expr_prefixed_block(StrView prefix, RustFormatBlockPrefix kind, RustFormatShape shape,
                                      RustFormatRewritePrefixedBlock rewrite, RustFormatTextSink emit,
                                      void* context) {
    StrView output;
    if (rewrite(context, prefix, shape, true, &output)) {
        emit(context, output);
        return true;
    }

    size_t overhead = prefix.len;
    // Preserve rustfmt's historical budgets for plain try and generator blocks.
    if (kind == RUST_FORMAT_PREFIX_TRY) overhead = 9;
    else if (kind == RUST_FORMAT_PREFIX_GENERATOR) overhead = 6;
    shape.width = remaining_width(shape.width, overhead);
    shape.offset = shape.indent.alignment;
    if (!rewrite(context, prefix, shape, false, &output)) return false;
    emit(context, prefix);
    emit(context, output);
    return true;
}

bool rust_format_expr_run(RustFormatShape shape, bool statement, const RustFormatExpressionOps* ops, void* context) {
    if (ops->skip(context)) {
        ops->original(context);
        return true;
    }
    if (statement && ops->semicolon(context) && !rust_format_sub_shape(&shape, 1, false)) {
        ops->exceeds(context, shape.width);
        return false;
    }
    if (!ops->rewrite(context, shape)) return false;
    ops->recover_comments(context);
    return ops->attributes(context, shape) && ops->join(context, shape);
}


RustFormatExprRoute rust_format_expr_route(RustAstExprKind kind) {
    switch (kind) {
    case RUST_AST_EXPR_Array: return RUST_FORMAT_ROUTE_Array;
    case RUST_AST_EXPR_Lit: return RUST_FORMAT_ROUTE_Lit;
    case RUST_AST_EXPR_Call: return RUST_FORMAT_ROUTE_Call;
    case RUST_AST_EXPR_Move: return RUST_FORMAT_ROUTE_Move;
    case RUST_AST_EXPR_Paren: return RUST_FORMAT_ROUTE_Paren;
    case RUST_AST_EXPR_Binary: return RUST_FORMAT_ROUTE_Binary;
    case RUST_AST_EXPR_Unary: return RUST_FORMAT_ROUTE_Unary;
    case RUST_AST_EXPR_Struct: return RUST_FORMAT_ROUTE_Struct;
    case RUST_AST_EXPR_Tup: return RUST_FORMAT_ROUTE_Tup;
    case RUST_AST_EXPR_Let: return RUST_FORMAT_ROUTE_Let;
    case RUST_AST_EXPR_If:
    case RUST_AST_EXPR_ForLoop:
    case RUST_AST_EXPR_Loop:
    case RUST_AST_EXPR_While: return RUST_FORMAT_ROUTE_ControlFlow;
    case RUST_AST_EXPR_ConstBlock: return RUST_FORMAT_ROUTE_ConstBlock;
    case RUST_AST_EXPR_Block: return RUST_FORMAT_ROUTE_Block;
    case RUST_AST_EXPR_Match: return RUST_FORMAT_ROUTE_Match;
    case RUST_AST_EXPR_Path: return RUST_FORMAT_ROUTE_Path;
    case RUST_AST_EXPR_Assign: return RUST_FORMAT_ROUTE_Assign;
    case RUST_AST_EXPR_AssignOp: return RUST_FORMAT_ROUTE_AssignOp;
    case RUST_AST_EXPR_Continue: return RUST_FORMAT_ROUTE_Continue;
    case RUST_AST_EXPR_Break: return RUST_FORMAT_ROUTE_Break;
    case RUST_AST_EXPR_Yield: return RUST_FORMAT_ROUTE_Yield;
    case RUST_AST_EXPR_Closure: return RUST_FORMAT_ROUTE_Closure;
    case RUST_AST_EXPR_Try:
    case RUST_AST_EXPR_Field:
    case RUST_AST_EXPR_MethodCall:
    case RUST_AST_EXPR_Await:
    case RUST_AST_EXPR_Use: return RUST_FORMAT_ROUTE_Chain;
    case RUST_AST_EXPR_MacCall: return RUST_FORMAT_ROUTE_MacCall;
    case RUST_AST_EXPR_Ret: return RUST_FORMAT_ROUTE_Ret;
    case RUST_AST_EXPR_Become: return RUST_FORMAT_ROUTE_Become;
    case RUST_AST_EXPR_Yeet: return RUST_FORMAT_ROUTE_Yeet;
    case RUST_AST_EXPR_AddrOf: return RUST_FORMAT_ROUTE_AddrOf;
    case RUST_AST_EXPR_Cast: return RUST_FORMAT_ROUTE_Cast;
    case RUST_AST_EXPR_Index: return RUST_FORMAT_ROUTE_Index;
    case RUST_AST_EXPR_Repeat: return RUST_FORMAT_ROUTE_Repeat;
    case RUST_AST_EXPR_Range: return RUST_FORMAT_ROUTE_Range;
    case RUST_AST_EXPR_InlineAsm: return RUST_FORMAT_ROUTE_InlineAsm;
    case RUST_AST_EXPR_TryBlock: return RUST_FORMAT_ROUTE_TryBlock;
    case RUST_AST_EXPR_Gen: return RUST_FORMAT_ROUTE_Gen;
    case RUST_AST_EXPR_Underscore: return RUST_FORMAT_ROUTE_Underscore;
    case RUST_AST_EXPR_FormatArgs:
    case RUST_AST_EXPR_Type:
    case RUST_AST_EXPR_IncludedBytes:
    case RUST_AST_EXPR_OffsetOf:
    case RUST_AST_EXPR_UnsafeBinderCast: return RUST_FORMAT_ROUTE_Unsupported;
    case RUST_AST_EXPR_Err:
    case RUST_AST_EXPR_Dummy: return RUST_FORMAT_ROUTE_Err;
    default: return RUST_FORMAT_ROUTE_Unsupported;
    }
}


bool rust_format_expr_const_block(bool block_operand, const RustFormatConstBlockOps* ops, void* context) {
    StrView body;
    if (!ops->rewrite(context, block_operand, &body)) return false;
    ops->emit(context, SV_LIT("const "));
    ops->emit(context, body);
    return true;
}

bool rust_format_expr_block(bool statement, bool unsafe_block, const RustFormatBlockExprOps* ops, void* context) {
    if (!statement || unsafe_block) return ops->general(context);
    return ops->empty(context) || ops->multiline(context);
}


void rust_format_expr_jump_prefix(RustAstExprKind kind, StrView label, bool has_operand,
                                  RustFormatTextSink emit, void* context) {
    StrView keyword;
    switch (kind) {
    case RUST_AST_EXPR_Break: keyword = SV_LIT("break"); break;
    case RUST_AST_EXPR_Continue: keyword = SV_LIT("continue"); break;
    case RUST_AST_EXPR_Ret: keyword = SV_LIT("return"); break;
    case RUST_AST_EXPR_Become: keyword = SV_LIT("become"); break;
    case RUST_AST_EXPR_Yield: keyword = SV_LIT("yield"); break;
    case RUST_AST_EXPR_Yeet: keyword = SV_LIT("do yeet"); break;
    default: return;
    }
    emit(context, keyword);
    if (label.ptr) {
        emit(context, SV_LIT(" "));
        emit(context, label);
    }
    if (has_operand) emit(context, SV_LIT(" "));
}
