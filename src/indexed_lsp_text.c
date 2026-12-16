#include "indexed_lsp_text.h"
#include <ctype.h>

StrView indexed_keep(Arena *arena, StrView value) {
    return value.len ? sv_make(arena_strndup(arena, value.ptr, value.len), value.len) : SV_LIT("");
}
StrView indexed_take(Arena *arena, Str *value) {
    StrView result = indexed_keep(arena, str_view(value));
    str_free(value);
    return result;
}
StrView indexed_join(Arena *arena, const StrView *parts, size_t count) {
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        if (parts[i].len >= SIZE_MAX - n) abort();
        n += parts[i].len;
    }
    char *p = arena_alloc(arena, n + 1);
    n = 0;
    for (size_t i = 0; i < count; i++) {
        if (parts[i].len) memcpy(p + n, parts[i].ptr, parts[i].len);
        n += parts[i].len;
    }
    p[n] = 0;
    return sv_make(p, n);
}
StrView indexed_lower(Arena *arena, StrView text) {
    size_t i = 0;
    while (i < text.len && !isupper((unsigned char)text.ptr[i]))
        i++;
    if (i == text.len) return text;
    char *p = arena_strndup(arena, text.ptr, text.len);
    for (; i < text.len; i++)
        p[i] = (char)tolower((unsigned char)p[i]);
    return sv_make(p, text.len);
}
StrView indexed_collapse(Arena *arena, StrView text) {
    char *p = arena_alloc(arena, text.len + 1);
    bool space = false;
    size_t n = 0;
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        if (isspace((unsigned char)c)) {
            space = n > 0;
            continue;
        }
        if (space) p[n++] = ' ';
        space = false;
        p[n++] = c;
    }
    p[n] = 0;
    return sv_make(p, n);
}
IndexedStrings indexed_lines(Arena *arena, StrView source) {
    IndexedStrings lines = {0};
    StrView line;
    if (!source.ptr) source = SV_LIT("");
    while (sv_split_next(&source, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        arena_push(arena, &lines, line);
    }
    return lines;
}

Str indexed_format_diagnostic(const char *file, IndexedDiagnostic d) {
    const char *severity = d.severity == 1 ? "error" : d.severity == 2 ? "warning" : d.severity == 3 ? "info" : "hint";
    Str line = str_printf("%s:%d:%d: %s: ", file, d.range.line + 1, d.range.col + 1, severity);
    str_append(&line, d.message);
    str_append_cstr(&line, " [");
    str_append(&line, d.code);
    str_push(&line, ']');
    return line;
}
bool indexed_diagnostic_fails(IndexedDiagnostic d) {
    return d.severity == 1 || d.severity == 2;
}
