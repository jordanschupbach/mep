#include "octave_lsp_format.h"

#include "octave_format.h"

typedef ARRAY(StrView) FormatLines;

static void changed_lines(const StrView *lines, size_t count, const FormatLines *after, OctaveLspNativeEdit *edit) {
    size_t top = 0, bottom = 0;
    while (top < count && top < after->len && sv_eq(lines[top], after->items[top])) ++top;
    while (bottom < count - top && bottom < after->len - top &&
           sv_eq(lines[count - bottom - 1], after->items[after->len - bottom - 1])) ++bottom;

    edit->range.line = (int)top;
    const size_t old_end = count - bottom;
    for (size_t i = top; i < after->len - bottom; ++i) {
        str_append(&edit->replacement, after->items[i]);
        str_push(&edit->replacement, '\n');
    }
    if (old_end < count) {
        edit->range.end_line = (int)old_end;
    } else if (count) {
        const int last_col = (int)lines[count - 1].len;
        edit->range.end_line = (int)count - 1;
        edit->range.end_col = last_col;
        if (edit->replacement.len) str_erase(&edit->replacement, edit->replacement.len - 1, 1);
        if (top == count) {
            edit->range.line = (int)count - 1;
            edit->range.col = last_col;
            str_insert(&edit->replacement, 0, SV_LIT("\n"));
        }
    }
    edit->changed = true;
}

bool octave_lsp_format(const StrView *lines, size_t count, int width, OctaveLspNativeEdit *edit, Str *error) {
    *edit = (OctaveLspNativeEdit){0};
    Str source = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&source, '\n');
        str_append(&source, lines[i]);
    }
    OctaveFormatOptions options;
    octave_format_options_init(&options);
    if (width > 0) options.width = width;
    OctaveFormatResult formatted;
    octave_format(str_view(&source), &options, &formatted);
    if (!formatted.ok) {
        str_clear(error);
        if (formatted.error_line > 0) str_appendf(error, "line %d: ", formatted.error_line);
        str_append(error, str_view(&formatted.error));
    } else {
        StrView desired = sv_make(str_cstr(&formatted.text), formatted.text.len);
        if (sv_ends_with(desired, SV_LIT("\n")) && !sv_ends_with(str_view(&source), SV_LIT("\n"))) --desired.len;
        if (!sv_eq(desired, str_view(&source))) {
            FormatLines after = {0};
            StrView line;
            while (sv_split_next(&desired, '\n', &line)) array_push(&after, line);
            changed_lines(lines, count, &after, edit);
            array_free(&after);
        }
    }
    const bool ok = formatted.ok;
    octave_format_result_free(&formatted);
    str_free(&source);
    return ok;
}
