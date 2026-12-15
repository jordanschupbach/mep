#include "python_format_text.h"

#include <ctype.h>

#include "base/array.h"
#include "base/mem.h"

bool python_format_string_prefix_char(char c) {
    switch (tolower((unsigned char)c)) {
    case 'r':
    case 'b':
    case 'u':
    case 'f':
    case 't':
        return true;
    default:
        return false;
    }
}

typedef struct {
    char character;
    bool escaped;
} StringUnit;

static StringUnit next_unit(StrView body, size_t *offset, bool raw) {
    char c = body.ptr[(*offset)++];
    if (!raw && c == '\\' && *offset < body.len) {
        return (StringUnit){body.ptr[(*offset)++], true};
    }
    return (StringUnit){c, false};
}

static void quote_body(Str *out, StrView body, char quote, size_t count) {
    for (size_t i = 0; i < count; ++i) str_push(out, quote);
    str_append(out, body);
    for (size_t i = 0; i < count; ++i) str_push(out, quote);
}

Str python_format_normalize_string(StrView token) {
    size_t prefix = 0;
    while (prefix < token.len && prefix < 2 && python_format_string_prefix_char(token.ptr[prefix])) ++prefix;
    if (prefix + 1 >= token.len) return str_from(token);
    char quote = token.ptr[prefix];
    bool triple = token.len >= prefix + 6 && token.ptr[prefix + 1] == quote && token.ptr[prefix + 2] == quote;
    size_t quote_len = triple ? 3 : 1;
    if (token.len < prefix + 2 * quote_len) return str_from(token);
    StrView body = sv_sub(token, prefix + quote_len, token.len - prefix - 2 * quote_len);

    Str out = STR_INIT;
    bool raw = false, formatted = false;
    for (size_t i = 0; i < prefix; ++i) {
        char c = (char)tolower((unsigned char)token.ptr[i]);
        if (c != 'u') str_push(&out, c);
        raw |= c == 'r';
        formatted |= c == 'f' || c == 't';
    }

    if (triple) {
        // Preserve docstring content and avoid introducing an early terminator.
        if (quote == '\'' && sv_find(body, SV_LIT("\"\"\""), 0) == SV_NPOS &&
            (!body.len || body.ptr[body.len - 1] != '"')) {
            quote = '"';
        }
        quote_body(&out, body, quote, quote_len);
        return out;
    }

    size_t need_double = 0, need_single = 0;
    for (size_t i = 0; i < body.len;) {
        StringUnit unit = next_unit(body, &i, raw);
        need_double += unit.character == '"';
        need_single += unit.character == '\'';
    }
    char target = need_double <= need_single ? '"' : '\'';
    size_t needed = target == '"' ? need_double : need_single;
    if ((raw || formatted) && needed) target = quote;
    if (raw) {
        quote_body(&out, body, target, 1);
        return out;
    }

    // Drop the escape on the other quote, keeping escapes for all other bytes.
    str_push(&out, target);
    for (size_t i = 0; i < body.len;) {
        StringUnit unit = next_unit(body, &i, false);
        if (unit.character == target || (unit.escaped && unit.character != '"' && unit.character != '\'')) {
            str_push(&out, '\\');
        }
        str_push(&out, unit.character);
    }
    str_push(&out, target);
    return out;
}

Str python_format_normalize_number(StrView token) {
    Str out = STR_INIT;
    bool hex = token.len > 2 && token.ptr[0] == '0' && (token.ptr[1] == 'x' || token.ptr[1] == 'X');
    str_reserve(&out, token.len);
    if (hex) str_append(&out, SV_LIT("0x"));
    for (size_t i = hex ? 2 : 0; i < token.len; ++i) {
        unsigned char c = (unsigned char)token.ptr[i];
        str_push(&out, (char)(hex ? toupper(c) : tolower(c)));
    }
    return out;
}

Str python_format_normalize_comment(StrView token) {
    while (token.len) {
        char c = token.ptr[token.len - 1];
        if (c != ' ' && c != '\t' && c != '\r') break;
        --token.len;
    }
    if (token.len < 2) return str_from(token);
    char first = token.ptr[1];
    if (first == ' ' || first == '!' || first == ':' || first == '#' || first == '\'') return str_from(token);
    Str out = str_from_cstr("# ");
    str_append(&out, sv_tail(token, 1));
    return out;
}

bool python_format_has_lone_cr(StrView source) {
    for (size_t i = 0; i < source.len; ++i) {
        if (source.ptr[i] == '\r' && (i + 1 == source.len || source.ptr[i + 1] != '\n')) return true;
    }
    return false;
}

Str python_format_reindent_text(StrView source, const PythonFormatIndent *indents, size_t count, int width) {
    ARRAY(StrView) lines = {0};
    size_t offset = 0;
    while (offset < source.len) {
        size_t newline = sv_find_char(source, '\n', offset);
        size_t end = newline == SV_NPOS ? source.len : newline + 1;
        array_push(&lines, sv_sub(source, offset, end - offset));
        offset = end;
    }
    int *levels = xmalloc(xmul(lines.len, sizeof(*levels)));
    for (size_t i = 0; i < lines.len; ++i) levels[i] = -1;
    for (size_t i = 0; i < count; ++i) {
        if (indents[i].line < 1 || (size_t)indents[i].line > lines.len) continue;
        size_t index = (size_t)indents[i].line - 1;
        if (levels[index] < 0) levels[index] = indents[i].level;
    }

    Str out = STR_INIT;
    str_reserve(&out, source.len);
    for (size_t i = 0; i < lines.len; ++i) {
        StrView line = lines.items[i];
        size_t ws = 0;
        if (levels[i] >= 0) {
            while (ws < line.len && (line.ptr[ws] == ' ' || line.ptr[ws] == '\t' || line.ptr[ws] == '\f')) ++ws;
            if (sv_find_char(sv_sub(line, 0, ws), '\f', 0) == SV_NPOS) {
                size_t spaces = (size_t)levels[i] * (size_t)width;
                for (size_t j = 0; j < spaces; ++j) str_push(&out, ' ');
                line = sv_tail(line, ws);
            }
        }
        str_append(&out, line);
    }
    free(levels);
    array_free(&lines);
    return out;
}
