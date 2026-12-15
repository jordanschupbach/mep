#include "rust_format_text.h"

#include "rust_lex_text.h"
#include "rust_format_width.inc"

bool rust_format_unicode_whitespace(uint32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

StrView rust_format_trim_start(StrView text) {
    size_t pos = 0;
    while (pos < text.len) {
        size_t width;
        uint32_t c = rust_lex_decode_utf8(text.ptr, text.len, pos, &width);
        if (!rust_format_unicode_whitespace(c)) break;
        pos += width;
    }
    if (pos == 0) return text;
    return sv_tail(text, pos);
}

StrView rust_format_trim_end(StrView text) {
    size_t end = text.len;
    while (end > 0) {
        size_t start = end - 1;
        while (start > 0 && ((unsigned char)text.ptr[start] & 0xC0) == 0x80) --start;
        size_t width;
        uint32_t c = rust_lex_decode_utf8(text.ptr, text.len, start, &width);
        if (!rust_format_unicode_whitespace(c)) break;
        end = start;
    }
    return sv_make(text.ptr, end);
}

size_t rust_format_vertical_spacing(StrView output, size_t requested, size_t min_blank, size_t max_blank) {
    size_t offset = 0;
    while (offset < output.len && output.ptr[output.len - offset - 1] == '\n') ++offset;
    size_t upper = max_blank + 1, lower = min_blank + 1;
    if (requested + offset > upper) return offset >= upper ? 0 : upper - offset;
    if (requested + offset < lower) return offset >= lower ? 0 : lower - offset;
    return requested;
}

bool rust_format_missing_code(StrView snippet, StrView code, size_t offset, RustFormatSnippetState* state,
                              RustFormatTextSink emit, void* context, StrView* tail, size_t* invalid_offset) {
    for (size_t j = 0; j < code.len;) {
        size_t width;
        uint32_t c = rust_lex_decode_utf8(code.ptr, code.len, j, &width);
        size_t pos = offset + j;
        j += width;
        if (c == '\n') {
            size_t trailing = state->trailing_whitespace;
            if (trailing != SIZE_MAX) {
                if (trailing < state->line_start) {
                    *invalid_offset = trailing;
                    return false;
                }
                emit(context, sv_sub(snippet, state->line_start, trailing - state->line_start));
                emit(context, SV_LIT("\n"));
                state->trailing_whitespace = SIZE_MAX;
            } else {
                emit(context, sv_sub(snippet, state->line_start, pos + 1 - state->line_start));
            }
            state->line_start = pos + 1;
        } else if (rust_format_unicode_whitespace(c) && state->trailing_whitespace == SIZE_MAX) {
            state->trailing_whitespace = pos;
        } else {
            state->trailing_whitespace = SIZE_MAX;
        }
    }
    size_t end = offset + code.len;
    *tail = rust_format_trim_end(rust_format_trim_start(sv_sub(snippet, state->line_start, end - state->line_start)));
    if (tail->len) state->line_start = end;
    return true;
}

static size_t char_width(uint32_t c) {
    if (c < 0x20 || c == 0x7F) return 0;
    if (c < 0x80) return 1;
    size_t lo = 0, hi = sizeof(kWidthRanges) / sizeof(kWidthRanges[0]);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (c < kWidthRanges[mid].lo) {
            hi = mid;
        } else if (c > kWidthRanges[mid].hi) {
            lo = mid + 1;
        } else {
            return kWidthRanges[mid].w;
        }
    }
    return 1;
}

size_t rust_format_display_width(StrView text) {
    size_t width = 0;
    for (size_t pos = 0; pos < text.len;) {
        unsigned char byte = (unsigned char)text.ptr[pos];
        if (byte < 0x80) {
            width += char_width(byte);
            ++pos;
        } else {
            size_t bytes;
            uint32_t c = rust_lex_decode_utf8(text.ptr, text.len, pos, &bytes);
            width += char_width(c);
            pos += bytes;
        }
    }
    return width;
}

RustFormatNewlines rust_format_count_lf_crlf(StrView text) {
    RustFormatNewlines counts = {0};
    bool is_crlf = false;
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == '\r') {
            is_crlf = true;
        } else if (c == '\n') {
            if (is_crlf) ++counts.crlf;
            else ++counts.lf;
        } else {
            is_crlf = false;
        }
    }
    return counts;
}

void rust_format_missing_tail(StrView tail, StrView snippet, RustFormatSnippetMode mode,
                              const RustFormatMissingOps* ops, void* context) {
    if (mode == RUST_SNIPPET_PLAIN) {
        ops->emit(context, tail);
        return;
    }
    ops->emit(context, rust_format_trim_end(tail));
    if (sv_eq(tail, snippet) && !ops->output_empty(context))
        ops->emit(context, SV_LIT("\n"));
    if (mode == RUST_SNIPPET_INDENT) ops->indent(context, false);
}

static void emit_missing_comment(StrView snippet, StrView prefix, RustFormatMissingSlice slice,
                                 RustFormatSnippetState* state, bool modern_style,
                                 const RustFormatMissingOps* ops, void* context) {
    size_t last = prefix.len;
    while (last > 0 && (prefix.ptr[last - 1] == ' ' || prefix.ptr[last - 1] == '\t')) --last;
    char preceding = last ? prefix.ptr[last - 1] : '\n';
    bool fix_indent = preceding == '{' || preceding == '\n';
    bool same_line = !fix_indent && modern_style && !(snippet.len && snippet.ptr[0] == '\n');
    if (fix_indent) {
        if (preceding == '{') ops->emit(context, SV_LIT("\n"));
        ops->indent(context, false);
    } else {
        ops->emit(context, SV_LIT(" "));
    }

    if (same_line) {
        size_t newline = sv_find_char(slice.text, '\n', 0);
        ops->emit(context, sv_sub(slice.text, 0, newline));
        if (newline != SV_NPOS && newline + 1 < slice.text.len) {
            ops->indent(context, true);
            ops->rewrite_comment(context, sv_tail(slice.text, newline + 1), true);
        }
    } else {
        ops->rewrite_comment(context, slice.text, fix_indent);
    }

    state->trailing_whitespace = SIZE_MAX;
    state->line_start = slice.offset + slice.text.len;
    if (state->line_start <= snippet.len) {
        size_t next = state->line_start;
        while (next < snippet.len && (snippet.ptr[next] == ' ' || snippet.ptr[next] == '\t')) ++next;
        bool has_newline = next < snippet.len && (snippet.ptr[next] == '\r' || snippet.ptr[next] == '\n');
        if (!has_newline || !ops->last_comment_is_block(context, slice.text))
            ops->emit(context, SV_LIT("\n"));
    }
}

bool rust_format_missing_slices(StrView snippet, StrView prefix, size_t prefix_offset,
                                const RustFormatMissingSlice* slices, size_t count, RustFormatSnippetMode mode,
                                bool modern_style, const RustFormatMissingOps* ops, void* context,
                                size_t* invalid_offset) {
    RustFormatSnippetState state = {0, SIZE_MAX};
    for (size_t i = 0; i < count; ++i) {
        RustFormatMissingSlice slice = slices[i];
        if (slice.comment) {
            emit_missing_comment(snippet, sv_sub(prefix, 0, prefix_offset + slice.offset), slice, &state,
                                 modern_style, ops, context);
        } else {
            RustFormatNewlines newline = rust_format_count_lf_crlf(slice.text);
            size_t lines = newline.lf + newline.crlf;
            if (lines && rust_format_trim_start(slice.text).len == 0) {
                ops->vertical_spaces(context, lines);
                state.line_start = slice.offset + slice.text.len;
            } else {
                StrView tail;
                if (!rust_format_missing_code(snippet, slice.text, slice.offset, &state,
                                               ops->emit, context, &tail, invalid_offset)) return false;
                if (tail.len) {
                    ops->indent(context, false);
                    ops->emit(context, tail);
                }
            }
        }
    }
    StrView tail = state.line_start == 0 ? snippet : sv_tail(snippet, state.line_start);
    rust_format_missing_tail(tail, snippet, mode, ops, context);
    return true;
}

bool rust_format_next_line(StrView* remaining, StrView* line) {
    if (!remaining->len) return false;
    *line = rust_format_first_line(*remaining);
    if (line->len < remaining->len) {
        *remaining = sv_tail(*remaining, line->len + 1);
        if (line->len && line->ptr[line->len - 1] == '\r') --line->len;
    } else {
        remaining->len = 0;
    }
    return true;
}

StrView rust_format_first_line(StrView text) {
    size_t newline = sv_find_char(text, '\n', 0);
    return newline == SV_NPOS ? text : sv_make(text.ptr, newline);
}

StrView rust_format_last_line(StrView text) {
    size_t newline = sv_rfind_char(text, '\n');
    return newline == SV_NPOS ? text : sv_tail(text, newline + 1);
}

StrView rust_format_last_content_line(StrView text) {
    if (!text.len || text.ptr[text.len - 1] != '\n') return rust_format_last_line(text);
    --text.len;
    if (text.len && text.ptr[text.len - 1] == '\r') --text.len;
    return rust_format_last_line(text);
}

size_t rust_format_first_line_width(StrView text) {
    return rust_format_display_width(rust_format_first_line(text));
}

size_t rust_format_last_line_width(StrView text) {
    return rust_format_display_width(rust_format_last_line(text));
}

bool rust_format_last_line_extendable(StrView text) {
    if (sv_ends_with(text, SV_LIT("\"#"))) return true;
    StrView line = rust_format_last_line(text);
    size_t end = line.len;
    while (end) {
        size_t start = end - 1;
        while (start && ((unsigned char)line.ptr[start] & 0xc0) == 0x80) --start;
        size_t width;
        uint32_t c = rust_lex_decode_utf8(line.ptr, line.len, start, &width);
        end = start;
        if (c == '(' || c == ')' || c == ']' || c == '}' || c == '?' || c == '>') continue;
        if (!rust_format_unicode_whitespace(c)) return false;
    }
    return true;
}

bool rust_format_text_fits(StrView text, size_t first_width, size_t max_width, size_t last_width) {
    StrView first = rust_format_first_line(text);
    if (rust_format_display_width(first) > first_width) return false;
    if (first.len == text.len) return true;

    StrView rest = sv_tail(text, first.len + 1);
    StrView line;
    while (rust_format_next_line(&rest, &line)) {
        if (rust_format_display_width(line) > max_width) return false;
    }
    return rust_format_last_line_width(text) <= last_width;
}

void rust_format_remove_trailing_space(Str* out, size_t count, RustFormatWhitespaceAt at, const void* context) {
    size_t trimmed_end = out->len;
    for (size_t index = 0; index < count; ++index) {
        RustFormatWhitespaceChar ch = at(context, index);
        if (ch.codepoint == '\n') {
            if (!ch.in_string) str_truncate(out, trimmed_end);
            str_push(out, '\n');
            trimmed_end = out->len;
        } else {
            str_append(out, ch.text);
            if (!rust_format_unicode_whitespace(ch.codepoint)) trimmed_end = out->len;
        }
    }
    str_truncate(out, trimmed_end);
}

static size_t layout_prefix(StrView line, size_t tab_spaces) {
    size_t width = 0;
    for (size_t index = 0; index < line.len; ++index) {
        if (line.ptr[index] == ' ') ++width;
        else if (line.ptr[index] == '\t') width += tab_spaces;
        else break;
    }
    return width;
}

bool rust_format_trim_left_layout(Str* out, size_t count, size_t indent, size_t tab_spaces,
                                  RustFormatLayoutLineAt at, const void* context) {
    size_t min_prefix = 0;
    bool have_prefix = false;
    for (size_t index = 1; index < count; ++index) {
        RustFormatLayoutLine line = at(context, index);
        if (line.string_content || !rust_format_trim_start(line.text).len) continue;
        size_t prefix = layout_prefix(line.text, tab_spaces);
        if (!have_prefix || prefix < min_prefix) min_prefix = prefix;
        have_prefix = true;
    }
    if (!have_prefix) return false;

    str_append(out, rust_format_trim_end(at(context, 0).text));
    bool veto_trim = false;
    for (size_t index = 1; index < count; ++index) {
        RustFormatLayoutLine line = at(context, index);
        str_push(out, '\n');
        bool preserve = line.preserve && !sv_ends_with(line.text, SV_LIT("\\"));
        if (veto_trim || preserve) {
            str_append(out, line.text);
        } else {
            StrView trimmed = rust_format_trim_start(line.text);
            if (trimmed.len) {
                size_t prefix = layout_prefix(line.text, tab_spaces);
                size_t width = indent + (prefix > min_prefix ? prefix - min_prefix : 0);
                for (size_t n = 0; n < width; ++n) str_push(out, ' ');
                str_append(out, rust_format_trim_end(trimmed));
            }
        }
        veto_trim = preserve;
    }
    return true;
}

bool rust_format_source_offset(StrView snippet, StrView needle, bool last, bool after,
                               RustFormatSpanSearch search, size_t* offset) {
    if (!last) {
        size_t match = search(snippet, needle);
        if (match == SV_NPOS) return false;
        *offset = match + (after ? needle.len : 0);
        return true;
    }
    size_t end = 0;
    while (needle.len && end <= snippet.len) {
        StrView rest = end ? sv_tail(snippet, end) : snippet;
        size_t match = search(rest, needle);
        if (match == SV_NPOS) break;
        end += match + needle.len;
    }
    /* The last-before API denotes the final byte, including wraparound for no match. */
    *offset = after ? end : end - 1;
    return true;
}

size_t rust_format_extra_offset(StrView text, size_t used_width) {
    StrView last = rust_format_last_line(text);
    if (last.len == text.len) return text.len;
    return last.len > used_width ? last.len - used_width : 0;
}

bool rust_format_is_block_expr(const void* expression, StrView text, size_t tab_spaces,
                               RustFormatExprInspect inspect) {
    if (sv_find_char(text, '\n', 0) == SV_NPOS) return false;
    while (expression) {
        RustFormatExprView expr = inspect(expression);
        switch (expr.kind) {
        case RUST_AST_EXPR_MacCall:
        case RUST_AST_EXPR_FormatArgs:
        case RUST_AST_EXPR_Call:
        case RUST_AST_EXPR_MethodCall:
        case RUST_AST_EXPR_Array:
        case RUST_AST_EXPR_Struct:
        case RUST_AST_EXPR_While:
        case RUST_AST_EXPR_If:
        case RUST_AST_EXPR_Block:
        case RUST_AST_EXPR_ConstBlock:
        case RUST_AST_EXPR_Gen:
        case RUST_AST_EXPR_Loop:
        case RUST_AST_EXPR_ForLoop:
        case RUST_AST_EXPR_TryBlock:
        case RUST_AST_EXPR_Match:
            return true;
        case RUST_AST_EXPR_Paren:
        case RUST_AST_EXPR_Unary:
        case RUST_AST_EXPR_Try:
            expression = expr.lhs;
            break;
        case RUST_AST_EXPR_Binary:
        case RUST_AST_EXPR_Index:
            expression = expr.rhs;
            break;
        case RUST_AST_EXPR_Yield:
            expression = expr.prefix_yield ? expr.lhs : NULL;
            break;
        case RUST_AST_EXPR_Closure:
            expression = expr.closure_body;
            break;
        case RUST_AST_EXPR_Lit: {
            StrView last = rust_format_last_line(text);
            return rust_format_display_width(rust_format_trim_end(rust_format_trim_start(last))) <= tab_spaces;
        }
        default:
            return false;
        }
    }
    return false;
}

const void* rust_format_leftmost_expr(const void* expression, RustFormatExprInspect inspect) {
    while (expression) {
        RustFormatExprView expr = inspect(expression);
        switch (expr.kind) {
        case RUST_AST_EXPR_Call:
        case RUST_AST_EXPR_Binary:
        case RUST_AST_EXPR_Cast:
        case RUST_AST_EXPR_Type:
        case RUST_AST_EXPR_Assign:
        case RUST_AST_EXPR_AssignOp:
        case RUST_AST_EXPR_Field:
        case RUST_AST_EXPR_Index:
        case RUST_AST_EXPR_Try:
            expression = expr.lhs;
            break;
        case RUST_AST_EXPR_Range:
            if (!expr.lhs) return expression;
            expression = expr.lhs;
            break;
        default:
            return expression;
        }
    }
    return NULL;
}

bool rust_format_trailing_semicolon(RustAstExprKind kind, bool macro_definition, bool enabled) {
    return enabled && !macro_definition &&
           (kind == RUST_AST_EXPR_Ret || kind == RUST_AST_EXPR_Continue || kind == RUST_AST_EXPR_Break);
}

uint32_t rust_format_outer_attr_start(uint32_t fallback, size_t count,
                                     RustFormatOuterAttr outer, const void* attrs) {
    for (size_t index = 0; index < count; ++index) {
        uint32_t lo;
        if (outer(attrs, index, &lo)) return lo;
    }
    return fallback;
}

static RustFormatSourceRange ordered_range(uint32_t lo, uint32_t hi) {
    return lo <= hi ? (RustFormatSourceRange){lo, hi} : (RustFormatSourceRange){hi, lo};
}

RustFormatSourceRange rust_format_generic_param_range(RustFormatSourceRange ident,
                                                      const uint32_t* attribute_lo,
                                                      const uint32_t* const_lo,
                                                      const uint32_t* bound_hi,
                                                      const uint32_t* type_hi) {
    uint32_t lo = attribute_lo ? *attribute_lo : (const_lo ? *const_lo : ident.lo);
    uint32_t hi = bound_hi ? *bound_hi : ident.hi;
    if (type_hi && *type_hi > hi) hi = *type_hi;
    return ordered_range(lo, hi);
}

RustFormatSourceRange rust_format_stmt_range(RustFormatSourceRange original, uint8_t kind,
                                              RustFormatStmtStart start, const void* statement) {
    switch (kind) {
    case RUST_AST_STMT_Let:
    case RUST_AST_STMT_Item:
    case RUST_AST_STMT_Expr:
    case RUST_AST_STMT_Semi:
    case RUST_AST_STMT_MacCall: {
        uint32_t lo;
        return start(statement, kind, &lo) ? ordered_range(lo, original.hi) : original;
    }
    default:
        return original;
    }
}

void rust_format_filter_attributes(size_t count, uint8_t style, RustFormatAttrStyleAt at,
                                   RustFormatAttrKeep keep, void* context) {
    for (size_t i = 0; i < count; ++i) {
        if (at(context, i) == style) keep(context, i);
    }
}
