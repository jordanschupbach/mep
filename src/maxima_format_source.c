#include "maxima_format_source.h"

void mx_format_split_lines(StrView source, MxFormatLines *lines) {
    array_clear(lines);
    if (!source.len) source = SV_LIT("");
    size_t start = 0;
    for (size_t i = 0; i <= source.len; ++i) {
        if (i < source.len && source.ptr[i] != '\n') continue;
        size_t end = i;
        if (end > start && source.ptr[end - 1] == '\r') --end;
        array_push(lines, sv_sub(source, start, end - start));
        start = i + 1;
    }
}

static void collapse_space(StrView text, Str *out) {
    str_clear(out);
    bool space = false;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = true;
            continue;
        }
        if (space && out->len) str_push(out, ' ');
        space = false;
        str_push(out, c);
    }
}

static bool same_tokens(const MxLexResult *original, const MxLexResult *formatted) {
    if (original->tokens.len != formatted->tokens.len || original->comments.len != formatted->comments.len) return false;
    for (size_t i = 0; i < original->tokens.len; ++i) {
        const MxLexToken a = original->tokens.items[i], b = formatted->tokens.items[i];
        if (a.kind != b.kind || !sv_eq(a.text, b.text)) return false;
    }

    Str a = {0}, b = {0};
    bool match = true;
    for (size_t i = 0; i < original->comments.len && match; ++i) {
        collapse_space(original->comments.items[i].text, &a);
        collapse_space(formatted->comments.items[i].text, &b);
        match = sv_eq(str_view(&a), str_view(&b));
    }
    str_free(&a);
    str_free(&b);
    return match;
}

bool mx_format_preserves_tokens(const MxDocument *original, StrView formatted) {
    MxFormatLines lines = {0}, spellings = {0};
    mx_format_split_lines(formatted, &lines);
    for (size_t i = 0; i < original->operators.len; ++i)
        array_push(&spellings, original->operators.items[i].text);

    MxLexResult result = {0};
    mx_lex(lines.items, lines.len, spellings.items, spellings.len, true, false, &result);
    const bool match = same_tokens(&original->tokens, &result);
    mx_lex_free(&result);
    array_free(&spellings);
    array_free(&lines);
    return match;
}
