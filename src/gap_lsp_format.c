#include "gap_lsp_format.h"

#include "base/array.h"
#include "gap_format.h"

bool gap_lsp_format_edit(const StrView *lines, size_t count, GapLspFormatEdit *edit, Str *error) {
    *edit = (GapLspFormatEdit){0};
    Str source = {0};
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&source, '\n');
        str_append(&source, lines[i]);
    }
    GapFormatResult format = gap_format(str_view(&source), 4);
    if (!format.ok) {
        if (error) {
            str_clear(error);
            if (format.error_line > 0) str_appendf(error, "line %d: ", format.error_line);
            str_append(error, str_view(&format.error));
        }
        gap_format_result_free(&format);
        str_free(&source);
        return false;
    }

    StrView formatted = str_view(&format.text);
    if (formatted.len && formatted.ptr[formatted.len - 1] == '\n' &&
        (!source.len || source.ptr[source.len - 1] != '\n')) formatted.len--;
    bool changed = !sv_eq(formatted, str_view(&source));
    str_free(&source);
    if (!changed) {
        gap_format_result_free(&format);
        return false;
    }

    ARRAY(StrView) output = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&formatted, '\n', &line)) array_push(&output, line);
    size_t first = 0;
    while (first < count && first < output.len && sv_eq(lines[first], output.items[first])) first++;
    size_t old_end = count, new_end = output.len;
    while (old_end > first && new_end > first && sv_eq(lines[old_end - 1], output.items[new_end - 1])) {
        old_end--;
        new_end--;
    }
    edit->line = (int)first;
    if (old_end < count) {
        edit->end_line = (int)old_end;
        for (size_t i = first; i < new_end; i++) {
            str_append(&edit->text, output.items[i]);
            str_push(&edit->text, '\n');
        }
    } else {
        if (count) {
            edit->end_line = (int)count - 1;
            edit->end_col = (int)lines[count - 1].len;
        }
        if (first > 0 && first == count && new_end > first) {
            edit->line = edit->end_line;
            edit->col = edit->end_col;
            str_push(&edit->text, '\n');
        }
        for (size_t i = first; i < new_end; i++) {
            if (i > first) str_push(&edit->text, '\n');
            str_append(&edit->text, output.items[i]);
        }
    }
    array_free(&output);
    gap_format_result_free(&format);
    return true;
}
