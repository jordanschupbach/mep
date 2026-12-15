#include "julia_lsp_format.h"

#include "julia_format.h"

typedef ARRAY(StrView) FormattedLines;

static StrView keep(Arena *arena, StrView text) {
    if (!text.len) return SV_LIT("");
    return sv_make(arena_strndup(arena, text.ptr, text.len), text.len);
}

static FormattedLines split_formatted(StrView text) {
    FormattedLines lines = ARRAY_INIT;
    size_t start = 0;
    for (;;) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) {
            array_push(&lines, sv_tail(text, start));
            return lines;
        }
        array_push(&lines, sv_sub(text, start, end - start));
        start = end + 1;
    }
}

static JuliaWireEdit format_edit(const JuliaLspSource *source, const FormattedLines *after, Arena *arena) {
    size_t count = source->lines.len;
    size_t first = 0;
    while (first < count && first < after->len &&
           sv_eq(julia_lsp_source_line(source, first), after->items[first])) ++first;

    size_t suffix = 0;
    while (suffix < count - first && suffix < after->len - first &&
           sv_eq(julia_lsp_source_line(source, count - 1 - suffix), after->items[after->len - 1 - suffix]))
        ++suffix;

    JuliaWireEdit edit = {.range = {.line = (int)first}, .text = SV_LIT("")};
    if (suffix) {
        edit.range.end_line = (int)(count - suffix);
    } else if (count) {
        edit.range.end_line = (int)(count - 1);
        edit.range.end_column = (int)source->lines.items[count - 1].length;
    }

    size_t end = after->len - suffix;
    if (first < end) {
        const char *begin = after->items[first].ptr;
        StrView last = after->items[end - 1];
        // When replacing through EOF, there is no separator after the last line.
        size_t bytes = (size_t)(last.ptr + last.len - begin) + (suffix != 0);
        edit.text = keep(arena, sv_make(begin, bytes));
    }
    return edit;
}

void julia_lsp_format_edits(const JuliaLspSource *source, JuliaWireResult *result) {
    result->count = 0;
    result->data.edits = NULL;
    result->error = SV_LIT("");

    StrView original = str_view(&source->text);
    JuliaFormatResult formatted;
    julia_format(original, NULL, &formatted);
    if (!formatted.ok) {
        if (formatted.error_line > 0) {
            Str message = str_printf("line %d: ", formatted.error_line);
            str_append(&message, str_view(&formatted.error));
            result->error = keep(&result->arena, str_view(&message));
            str_free(&message);
        } else {
            result->error = keep(&result->arena, str_view(&formatted.error));
        }
    } else if (!sv_eq(original, str_view(&formatted.text))) {
        FormattedLines lines = split_formatted(str_view(&formatted.text));
        result->data.edits = arena_alloc(&result->arena, sizeof(*result->data.edits));
        result->data.edits[0] = format_edit(source, &lines, &result->arena);
        result->count = 1;
        array_free(&lines);
    }
    julia_format_free(&formatted);
}
