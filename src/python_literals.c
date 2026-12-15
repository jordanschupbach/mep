#include "python_literals.h"

// Skip the prefix and opening quotes, and leave out any closing quotes.
static void string_content_span(StrView text, bool unterminated, size_t *begin, size_t *end) {
    size_t open = sv_find_any(text, "\"'", 0);
    if (open == SV_NPOS) {
        *begin = text.len;
        *end = text.len;
        return;
    }
    char quote = text.ptr[open];
    size_t length = open + 2 < text.len && text.ptr[open + 1] == quote && text.ptr[open + 2] == quote ? 3 : 1;
    *begin = open + length;
    *end = !unterminated && text.len - *begin >= length ? text.len - length : text.len;
}

Str python_decode_string(StrView text, StrView prefix, bool unterminated) {
    size_t begin, end;
    string_content_span(text, unterminated, &begin, &end);
    StrView content = sv_sub(text, begin, end - begin);
    if (sv_find_char(prefix, 'r', 0) != SV_NPOS) return str_from(content);
    // Decode the escapes shown in documentation popups.
    Str out = STR_INIT;
    str_reserve(&out, content.len);
    for (size_t i = 0; i < content.len; i++) {
        if (content.ptr[i] != '\\' || i + 1 >= content.len) {
            str_push(&out, content.ptr[i]);
            continue;
        }
        const char esc = content.ptr[++i];
        switch (esc) {
            case 'n': str_push(&out, '\n'); break;
            case 't': str_push(&out, '\t'); break;
            case 'r': str_push(&out, '\r'); break;
            case '0': str_push(&out, '\0'); break;
            case '\\': str_push(&out, '\\'); break;
            case '\'': str_push(&out, '\''); break;
            case '"': str_push(&out, '"'); break;
            case '\n': break;  // a line continuation inside the literal
            default:
                str_push(&out, '\\');
                str_push(&out, esc);
                break;
        }
    }
    return out;
}

PythonInterpolations python_string_interpolations(StrView text, PythonPosition start, bool unterminated) {
    size_t begin, end;
    string_content_span(text, unterminated, &begin, &end);
    PythonInterpolations result = {0};
    int line = start.line;
    int col = start.col;
    // Walk to the content, keeping the position in step (a triple-quoted
    // f-string's opening quotes never cross a line, but its content does).
    for (size_t i = 0; i < begin && i < text.len; i++) {
        if (text.ptr[i] == '\n') {
            line++;
            col = 0;
        } else {
            col++;
        }
    }
    for (size_t i = begin; i < end; i++) {
        const char c = text.ptr[i];
        if (c == '\n') {
            line++;
            col = 0;
            continue;
        }
        if ((c == '{' && i + 1 < end && text.ptr[i + 1] == '{') || (c == '}' && i + 1 < end && text.ptr[i + 1] == '}')) {
            col += 2;
            i++;
            continue;
        }
        if (c != '{') {
            col++;
            continue;
        }
        // An interpolation. Scan to whichever comes first: the closing
        // brace, the `!r` conversion, the `:` format spec, or the `=`
        // debug suffix -- everything after those is not an expression.
        col++;
        i++;
        const int expr_line = line;
        const int expr_col = col;
        const size_t expr_start = i;
        int depth = 0;
        char in_quote = '\0';
        for (; i < end; i++) {
            const char d = text.ptr[i];
            if (d == '\n') {
                line++;
                col = 0;
                continue;
            }
            col++;
            if (in_quote != '\0') {
                if (d == '\\') {
                    i++;
                    col++;
                } else if (d == in_quote) {
                    in_quote = '\0';
                }
                continue;
            }
            if (d == '\'' || d == '"') {
                in_quote = d;
                continue;
            }
            if (d == '(' || d == '[' || d == '{') {
                depth++;
                continue;
            }
            if (d == ')' || d == ']') {
                depth--;
                continue;
            }
            if (d == '}') {
                if (depth == 0) break;
                depth--;
                continue;
            }
            if (depth > 0) continue;
            if (d == '!' && i + 1 < end && text.ptr[i + 1] != '=') break;
            if (d == ':') break;
            if (d == '=' && i + 1 < end && (text.ptr[i + 1] == '}' || text.ptr[i + 1] == '!' || text.ptr[i + 1] == ':')) break;
        }
        const size_t expr_end = i;
        // Skip whatever is left of this interpolation (conversion,
        // format spec, closing brace), keeping the position in step.
        while (i < end && text.ptr[i] != '}') {
            if (text.ptr[i] == '\n') {
                line++;
                col = 0;
            } else {
                col++;
            }
            i++;
        }
        if (expr_end <= expr_start) continue;
        StrView expression = sv_sub(text, expr_start, expr_end - expr_start);
        size_t first = 0;
        while (first < expression.len && (expression.ptr[first] == ' ' || expression.ptr[first] == '\t' ||
                                          expression.ptr[first] == '\r' || expression.ptr[first] == '\n')) ++first;
        if (first == expression.len) continue;
        array_push(&result, ((PythonInterpolation){expression, {expr_line, expr_col}}));
    }
    return result;
}

void python_interpolations_free(PythonInterpolations *parts) {
    array_free(parts);
}
