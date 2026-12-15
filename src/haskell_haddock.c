#include "haskell_haddock.h"

#include <ctype.h>
#include <string.h>

#include "base/array.h"
#include "haskell_lsp_lex.h"

static StrView trim(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
    return text;
}

static void unescape(Str *out, StrView text) {
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\\' && i + 1 < text.len && strchr("\\/'`\"@<>*_#$", text.ptr[i + 1])) i++;
        str_push(out, text.ptr[i]);
    }
}

static void code_span(Str *out, StrView text) {
    bool backtick = sv_find_char(text, '`', 0) != SV_NPOS;
    str_append_cstr(out, backtick ? "`` " : "`");
    str_append(out, text);
    str_append_cstr(out, backtick ? " ``" : "`");
}

static bool identifier_char(char ch) {
    return haskell_id_char((unsigned char)ch);
}

static void inline_markdown(Str *out, StrView text) {
    const char *s = text.ptr;
    const size_t n = text.len;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '\\' && i + 1 < n) {
            char next = s[i + 1];
            if (next == '(' || next == '[') {
                size_t end = sv_find(text, next == '(' ? SV_LIT("\\)") : SV_LIT("\\]"), i + 2);
                if (end != SV_NPOS) {
                    code_span(out, trim(sv_sub(text, i + 2, end - i - 2)));
                    i = end + 1;
                    continue;
                }
            }
            if (strchr("\\/'`\"@<>_#$", next) || next == '*') {
                if (next == '`' || next == '_' || next == '*') str_push(out, '\\');
                str_push(out, next);
                i++;
            } else {
                str_push(out, ch);
            }
            continue;
        }
        if (ch == '@') {
            size_t end = i + 1;
            while (end < n && !(s[end] == '@' && s[end - 1] != '\\')) end++;
            if (end < n) {
                Str literal = STR_INIT;
                unescape(&literal, sv_sub(text, i + 1, end - i - 1));
                code_span(out, str_view(&literal));
                str_free(&literal);
                i = end;
                continue;
            }
        }
        if (ch == '\'' || ((ch == 't' || ch == 'v') && i + 1 < n && s[i + 1] == '\'' &&
                            (!i || !identifier_char(s[i - 1])))) {
            if (ch == '\'' && i && identifier_char(s[i - 1])) {
                str_push(out, ch);
                continue;
            }
            size_t quote = ch == '\'' ? i : i + 1, end = quote + 1;
            while (end < n && s[end] != '\'' &&
                   (identifier_char(s[end]) || s[end] == '.' || haskell_symbol_char((unsigned char)s[end]))) end++;
            if (end < n && s[end] == '\'' && end > quote + 1) {
                code_span(out, sv_sub(text, quote + 1, end - quote - 1));
                i = end;
            } else {
                str_push(out, ch);
            }
            continue;
        }
        if (ch == '"') {
            size_t end = i + 1;
            while (end < n && (identifier_char(s[end]) || s[end] == '.')) end++;
            if (end < n && s[end] == '"' && end > i + 1 && isupper((unsigned char)s[i + 1])) {
                code_span(out, sv_sub(text, i + 1, end - i - 1));
                i = end;
                continue;
            }
        }
        if (ch == '_' && i + 1 < n && s[i + 1] == '_') {
            size_t end = sv_find(text, SV_LIT("__"), i + 2);
            if (end != SV_NPOS && end > i + 2) {
                str_append_cstr(out, "**");
                inline_markdown(out, sv_sub(text, i + 2, end - i - 2));
                str_append_cstr(out, "**");
                i = end + 1;
                continue;
            }
        }
        if (ch == '/' && i + 1 < n && !isspace((unsigned char)s[i + 1]) && (!i || !identifier_char(s[i - 1]))) {
            size_t end = sv_find_char(text, '/', i + 1);
            if (end != SV_NPOS && end > i + 1 && (end + 1 >= n || !identifier_char(s[end + 1]))) {
                StrView inner = sv_sub(text, i + 1, end - i - 1);
                if (sv_find_char(inner, '\n', 0) == SV_NPOS) {
                    str_push(out, '*');
                    inline_markdown(out, inner);
                    str_push(out, '*');
                    i = end;
                    continue;
                }
            }
        }
        if (ch == '<' && i + 1 < n && isalpha((unsigned char)s[i + 1])) {
            size_t end = sv_find_char(text, '>', i + 1);
            StrView inner = end == SV_NPOS ? (StrView){0} : sv_sub(text, i + 1, end - i - 1);
            if (sv_find(inner, SV_LIT("://"), 0) != SV_NPOS) {
                size_t space = sv_find_char(inner, ' ', 0);
                if (space == SV_NPOS) {
                    str_push(out, '<');
                    str_append(out, inner);
                    str_push(out, '>');
                } else {
                    str_push(out, '[');
                    str_append(out, trim(sv_tail(inner, space + 1)));
                    str_append_cstr(out, "](");
                    str_append(out, sv_sub(inner, 0, space));
                    str_push(out, ')');
                }
                i = end;
                continue;
            }
        }
        if (ch == '#' && i + 1 < n) {
            size_t end = sv_find_char(text, '#', i + 1);
            if (end != SV_NPOS && end > i + 1 &&
                sv_find_any(sv_sub(text, i + 1, end - i - 1), " \n", 0) == SV_NPOS) {
                i = end;
                continue;
            }
        }
        if (ch == '*') str_push(out, '\\');
        str_push(out, ch);
    }
}

Str haskell_haddock_code(StrView raw) {
    Str out = STR_INIT;
    code_span(&out, raw);
    return out;
}

Str haskell_haddock_inline(StrView raw) {
    Str out = STR_INIT;
    inline_markdown(&out, raw);
    return out;
}

static void flush_paragraph(Str *out, Str *paragraph) {
    StrView text = trim(str_view(paragraph));
    if (text.len) {
        if (out->len) str_append_cstr(out, "\n\n");
        inline_markdown(out, text);
    }
    str_clear(paragraph);
}

static void fenced(Str *out, Str *paragraph, StrView code, const char *language) {
    flush_paragraph(out, paragraph);
    if (out->len) str_append_cstr(out, "\n\n");
    str_append_cstr(out, "```");
    str_append_cstr(out, language);
    str_push(out, '\n');
    str_append(out, code);
    str_append_cstr(out, "```");
}

static bool bird_track(StrView line) {
    return line.len && line.ptr[0] == '>' && (line.len == 1 || line.ptr[1] == ' ');
}

Str haskell_haddock_markdown(StrView raw) {
    typedef ARRAY(StrView) Lines;
    Lines lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&raw, '\n', &line)) array_push(&lines, line);
    Str out = STR_INIT, paragraph = STR_INIT, code = STR_INIT;
    for (size_t i = 0; i < lines.len;) {
        StrView text = trim(lines.items[i]);
        if (!text.len) {
            flush_paragraph(&out, &paragraph);
        } else if (sv_starts_with(text, SV_LIT(">>>"))) {
            while (i < lines.len && (text = trim(lines.items[i])).len) {
                str_append(&code, text);
                str_push(&code, '\n');
                i++;
            }
            fenced(&out, &paragraph, str_view(&code), "haskell");
            str_clear(&code);
            continue;
        } else if (bird_track(text)) {
            while (i < lines.len && bird_track(text = trim(lines.items[i]))) {
                str_append(&code, sv_tail(text, 2));
                str_push(&code, '\n');
                i++;
            }
            fenced(&out, &paragraph, str_view(&code), "haskell");
            str_clear(&code);
            continue;
        } else if (sv_eq_cstr(text, "@")) {
            for (i++; i < lines.len && !sv_eq_cstr(trim(lines.items[i]), "@"); i++) {
                unescape(&code, lines.items[i]);
                str_push(&code, '\n');
            }
            fenced(&out, &paragraph, str_view(&code), "");
            str_clear(&code);
        } else {
            size_t heading = 0;
            while (heading < text.len && text.ptr[heading] == '=') heading++;
            if (heading && heading < text.len && text.ptr[heading] == ' ') {
                flush_paragraph(&out, &paragraph);
                if (out.len) str_append_cstr(&out, "\n\n");
                str_append_cstr(&out, "**");
                inline_markdown(&out, trim(sv_tail(text, heading)));
                str_append_cstr(&out, "**");
            } else if ((text.ptr[0] == '*' || text.ptr[0] == '-') && text.len > 1 && text.ptr[1] == ' ') {
                flush_paragraph(&out, &paragraph);
                if (out.len) str_push(&out, '\n');
                str_append_cstr(&out, "- ");
                inline_markdown(&out, trim(sv_tail(text, 2)));
            } else {
                if (paragraph.len) str_push(&paragraph, '\n');
                str_append(&paragraph, text);
            }
        }
        i++;
    }
    flush_paragraph(&out, &paragraph);
    str_free(&paragraph);
    str_free(&code);
    array_free(&lines);
    return out;
}

Str haskell_haddock_first_sentence(StrView raw) {
    Str text = STR_INIT;
    bool space = false;
    char previous = '\0';
    for (size_t i = 0; i < raw.len; i++) {
        char ch = raw.ptr[i];
        if (ch == '\n' && i && previous == ' ') break;
        previous = ch == '\n' ? ' ' : ch;
        if (isspace((unsigned char)ch)) {
            space = text.len != 0;
        } else {
            if (space) str_push(&text, ' ');
            space = false;
            str_push(&text, ch);
        }
    }
    size_t stop = sv_find(str_view(&text), SV_LIT(". "), 0);
    if (stop != SV_NPOS) str_erase(&text, stop + 1, text.len - stop - 1);
    if (text.len > 200) {
        str_erase(&text, 197, text.len - 197);
        str_append_cstr(&text, "...");
    }
    Str out = haskell_haddock_inline(str_view(&text));
    str_free(&text);
    return out;
}

char haskell_haddock_marker(StrView token, Str *body) {
    bool block = sv_starts_with(token, SV_LIT("{-"));
    StrView text;
    if (block) {
        text = sv_sub(token, 2, token.len >= 4 ? token.len - 4 : 0);
    } else {
        size_t start = 0;
        while (start < token.len && token.ptr[start] == '-') start++;
        text = sv_tail(token, start);
    }
    StrView stripped = trim(text);
    char marker = stripped.len ? stripped.ptr[0] : 0;
    if (marker == '|' || marker == '^' || marker == '$' || (!block && marker == '*')) {
        str_set(body, trim(sv_tail(stripped, 1)));
        return marker;
    }
    if (!block) {
        if (text.len && text.ptr[0] == ' ') text = sv_tail(text, 1);
        while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
    }
    str_set(body, block ? stripped : text);
    return 0;
}
