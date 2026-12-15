#include "r_format_text.h"
#include "r_lsp_parse_rules.h"

StrView r_format_trim_right(StrView text) {
    while (text.len) {
        char ch = text.ptr[text.len - 1];
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\f' && ch != '\v') break;
        --text.len;
    }
    return text;
}

// Count each UTF-8 leading byte as one display column.
int r_format_width(StrView text) {
    int width = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (((unsigned char)text.ptr[i] & 0xc0) != 0x80) ++width;
    }
    return width;
}

Str r_format_normalize_comment(StrView text) {
    text = r_format_trim_right(text);
    size_t hashes = 0;
    while (hashes < text.len && text.ptr[hashes] == '#') ++hashes;
    if (hashes == text.len) return str_from(text);
    char next = text.ptr[hashes];
    if (next == ' ' || next == '\t' || next == '\'' || next == '!') return str_from(text);
    Str result = str_from(sv_sub(text, 0, hashes));
    str_push(&result, ' ');
    str_append(&result, sv_tail(text, hashes));
    return result;
}

static bool raw_string(StrView text) {
    return text.len >= 2 && (text.ptr[0] == 'r' || text.ptr[0] == 'R') &&
           (text.ptr[1] == '"' || text.ptr[1] == '\'');
}

Str r_format_normalize_leaf(StrView text) {
    // Keep single quotes when double quoting would introduce an escape.
    if (text.len < 2 || text.ptr[0] != '\'') return str_from(text);
    Str result = str_from(SV_LIT("\""));
    StrView body = sv_sub(text, 1, text.len - 2);
    for (size_t i = 0; i < body.len; ++i) {
        char ch = body.ptr[i];
        if (ch == '\\' && i + 1 < body.len) {
            ch = body.ptr[++i];
            if (ch != '\'') str_push(&result, '\\');
        } else if (ch == '"') {
            str_free(&result);
            return str_from(text);
        }
        str_push(&result, ch);
    }
    str_push(&result, '"');
    return result;
}

Str r_format_string_value(StrView text) {
    if (text.len < 2 || raw_string(text)) return str_from(text);
    Str result = {0};
    StrView body = sv_sub(text, 1, text.len - 2);
    for (size_t i = 0; i < body.len; ++i) {
        char ch = body.ptr[i];
        if (ch == '\\' && i + 1 < body.len) {
            ch = body.ptr[++i];
            if (ch != '\'' && ch != '"') str_push(&result, '\\');
        }
        str_push(&result, ch);
    }
    return result;
}

int r_format_binary_precedence(StrView op) {
    // The formatter accepts closed special operators and leaves ':=' to
    // its existing recovery path. The reader also accepts incomplete ones.
    if (sv_eq_cstr(op, ":=") || (op.len && op.ptr[0] == '%' && op.ptr[op.len - 1] != '%')) return 0;
    bool right;
    int precedence = r_lsp_binary_precedence(R_TOKEN_OP, op, &right);
    return precedence < 0 ? 0 : precedence;
}

bool r_format_right_associative(StrView op) {
    if (sv_eq_cstr(op, "~")) return true;
    if (sv_eq_cstr(op, ":=")) return false;
    bool right;
    r_lsp_binary_precedence(R_TOKEN_OP, op, &right);
    return right;
}

bool r_format_tight_operator(StrView op) {
    static const char *const tight[] = {"^", "**", ":", "::", ":::", "$", "@"};
    for (size_t i = 0; i < sizeof(tight) / sizeof(tight[0]); ++i) {
        if (sv_eq_cstr(op, tight[i])) return true;
    }
    return false;
}
