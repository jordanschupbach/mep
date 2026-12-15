#include "zig_lsp_text.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/mem.h"

struct ZigLspSource {
    Arena arena;
    StrView *lines;
    size_t count;
};

ZigLspSource *zig_lsp_source_create(const StrView *lines, size_t count) {
    ZigLspSource *source = xmalloc(sizeof(*source));
    arena_init(&source->arena);
    source->lines = arena_calloc(&source->arena, count, sizeof(*source->lines));
    source->count = count;
    for (size_t i = 0; i < count; i++) {
        char *text = arena_strndup(&source->arena, lines[i].ptr, lines[i].len);
        source->lines[i] = sv_make(text, lines[i].len);
    }
    return source;
}

void zig_lsp_source_free(ZigLspSource *source) {
    arena_free(&source->arena);
    free(source);
}

const StrView *zig_lsp_source_lines(const ZigLspSource *source, size_t *count) {
    *count = source->count;
    return source->lines;
}

static bool is_word_char(char byte) {
    return isalnum((unsigned char)byte) || byte == '_';
}

static int compare_words(const void *lhs, const void *rhs) {
    return sv_cmp(*(const StrView *)lhs, *(const StrView *)rhs);
}

ZigLspWords zig_lsp_complete_words(const ZigLspSource *source, int line, int column) {
    ZigLspWords result = {0};
    if (line < 0 || (size_t)line >= source->count) return result;
    StrView current = source->lines[line];
    size_t end = column > 0 ? (size_t)column : 0;
    if (end > current.len) end = current.len;
    size_t start = end;
    while (start > 0 && is_word_char(current.ptr[start - 1])) start--;
    StrView prefix = sv_sub(current, start, end - start);
    result.replace_start = (int)start;
    result.replace_end = (int)end;

    for (size_t row = 0; row < source->count; row++) {
        StrView text = source->lines[row];
        for (size_t i = 0; i < text.len;) {
            if (!is_word_char(text.ptr[i]) || isdigit((unsigned char)text.ptr[i])) {
                i++;
                continue;
            }
            size_t word_start = i++;
            while (i < text.len && is_word_char(text.ptr[i])) i++;
            if (row == (size_t)line && word_start == start) continue;
            StrView word = sv_sub(text, word_start, i - word_start);
            if (sv_starts_with(word, prefix)) array_push(&result.words, word);
        }
    }

    if (result.words.len > 1) {
        qsort(result.words.items, result.words.len, sizeof(*result.words.items), compare_words);
        size_t unique = 1;
        for (size_t i = 1; i < result.words.len; i++) {
            if (sv_cmp(result.words.items[unique - 1], result.words.items[i]) != 0)
                result.words.items[unique++] = result.words.items[i];
        }
        result.words.len = unique;
    }
    return result;
}

Str zig_lsp_join_lines(const StrView *lines, size_t count) {
    Str text = {0};
    for (size_t i = 0; i < count; i++) {
        if (i) str_append_cstr(&text, "\n");
        str_append(&text, lines[i]);
    }
    return text;
}

Str zig_lsp_format_diagnostic(StrView path, int line, int column, int severity, StrView message, StrView code) {
    const char *label = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    Str text = {0};
    str_append(&text, path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)line + 1, (long long)column + 1, label);
    str_append(&text, message);
    str_append_cstr(&text, " [");
    str_append(&text, code);
    str_append_cstr(&text, "]");
    return text;
}

bool zig_lsp_diagnostic_fails(int severity) {
    return severity == 1 || severity == 2;
}


ZigLspLines zig_lsp_split_lines(StrView text) {
    ZigLspLines lines = {0};
    size_t start = 0;
    for (size_t i = 0;; i++) {
        if (i != text.len && text.ptr[i] != '\n') continue;
        size_t end = i;
        if (end > start && text.ptr[end - 1] == '\r') end--;
        array_push(&lines, sv_sub(text, start, end - start));
        if (i == text.len) return lines;
        start = i + 1;
    }
}

bool zig_lsp_format_edit(const StrView *lines, size_t count, StrView before, StrView after,
                         int *end_line, int *end_column) {
    if (sv_eq(before, after)) return false;
    *end_line = count ? (int)(count - 1) : 0;
    *end_column = count ? (int)lines[count - 1].len : 0;
    return true;
}

Str zig_lsp_format_error(int line, StrView message) {
    Str text = {0};
    if (line > 0) str_appendf(&text, "line %d: ", line);
    str_append(&text, message);
    return text;
}
