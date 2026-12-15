// Line-based adapters for Common Lisp indentation in the editor.
#include "lisp_indent.h"

#include "lisp_format.h"

static int leading_blanks(StrView line) {
    size_t count = 0;
    while (count < line.len && (line.ptr[count] == ' ' || line.ptr[count] == '\t')) ++count;
    return (int)count;
}

int lisp_indent_for_line(const StrView *lines, size_t count, int line) {
    if (line <= 0 || !count) return 0;
    size_t stop = (size_t)line < count ? (size_t)line : count;
    Str text = {0};
    for (size_t i = 0; i < stop; ++i) {
        str_append(&text, lines[i]);
        str_push(&text, '\n');
    }
    if (stop < count) str_append(&text, lines[stop]);
    int col = lisp_format_indent_line(str_view(&text), (int)stop, NULL, 0);
    str_free(&text);
    return col >= 0 ? col : leading_blanks(lines[stop - 1]);
}

StrList lisp_reindent_lines(const StrView *lines, size_t count) {
    StrList result = {0};
    if (!count) return result;
    Str text = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }

    Str fixed = lisp_format_reindent(str_view(&text), NULL, 0);
    str_free(&text);
    StrView rest = str_view(&fixed);
    while (result.len < count) {
        StrView line = {0};
        sv_split_next(&rest, '\n', &line);
        strlist_push(&result, line);
    }
    str_free(&fixed);
    return result;
}
