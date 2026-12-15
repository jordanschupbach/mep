#include "go_lsp_format.h"

#include "base/array.h"
#include "go_format.h"
#include "go_lsp_source.h"

typedef ARRAY(StrView) LineViews;

GoLspFormatRange go_lsp_format_edit(const StrView *original, size_t count, StrView formatted, Str *replacement) {
    str_clear(replacement);
    if (!count) {
        str_append(replacement, formatted);
        return (GoLspFormatRange){0};
    }

    LineViews lines = ARRAY_INIT;
    StrView line;
    if (!formatted.len) formatted = SV_LIT("");
    while (sv_split_next(&formatted, '\n', &line)) array_push(&lines, line);

    size_t prefix = 0;
    while (prefix < count && prefix < lines.len && sv_eq(original[prefix], lines.items[prefix])) ++prefix;
    size_t suffix = 0;
    while (suffix < count - prefix && suffix < lines.len - prefix &&
           sv_eq(original[count - 1 - suffix], lines.items[lines.len - 1 - suffix])) ++suffix;

    GoLspFormatRange range = {.line = (int)prefix};
    const size_t old_end = count - suffix;
    const size_t new_end = lines.len - suffix;
    if (old_end < count) {
        range.end_line = (int)old_end;
        for (size_t i = prefix; i < new_end; ++i) {
            str_append(replacement, lines.items[i]);
            str_push(replacement, '\n');
        }
    } else {
        range.end_line = (int)(count - 1);
        range.end_col = (int)original[count - 1].len;
        if (prefix == count && new_end > prefix) {
            range.line = range.end_line;
            range.col = range.end_col;
            str_push(replacement, '\n');
        }
        for (size_t i = prefix; i < new_end; ++i) {
            if (i > prefix) str_push(replacement, '\n');
            str_append(replacement, lines.items[i]);
        }
    }
    array_free(&lines);
    return range;
}

bool go_lsp_format_lines(const StrView *lines, size_t count, GoLspFormatRange *range, Str *replacement, Str *error) {
    Str joined = STR_INIT;
    go_lsp_join_lines(lines, count, &joined);
    StrView input = str_view(&joined);
    GoFormatResult result = {0};
    go_format(input, &result);
    bool modified = result.ok && !sv_eq(str_view(&result.text), input);
    if (!result.ok) {
        str_clear(error);
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append(error, str_view(&result.error));
    } else if (modified) {
        *range = go_lsp_format_edit(lines, count, str_view(&result.text), replacement);
    }
    go_format_result_free(&result);
    str_free(&joined);
    return modified;
}
