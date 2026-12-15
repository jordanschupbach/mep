#include "apl_lsp_edits.h"

#include "apl_format.h"
#include "base/array.h"

static void changed_lines(AplLspFormatEdit *edit, const StrView *before, size_t count, StrView after) {
    ARRAY(StrView) out = {0};
    StrView line;
    while (sv_split_next(&after, '\n', &line)) array_push(&out, line);

    size_t first = 0;
    while (first < count && first < out.len && sv_eq(before[first], out.items[first])) first++;
    size_t end_before = count, end_after = out.len;
    while (end_before > first && end_after > first && sv_eq(before[end_before - 1], out.items[end_after - 1])) {
        end_before--;
        end_after--;
    }

    edit->has_edit = true;
    edit->line = (int)first;
    if (end_before < count) {
        edit->end_line = (int)end_before;
        for (size_t i = first; i < end_after; i++) {
            str_append(&edit->new_text, out.items[i]);
            str_push(&edit->new_text, '\n');
        }
    } else {
        edit->end_line = (int)(count - 1);
        edit->end_col = (int)before[count - 1].len;
        for (size_t i = first; i < end_after; i++) {
            if (i > first) str_push(&edit->new_text, '\n');
            str_append(&edit->new_text, out.items[i]);
        }
        if (first > 0 && first >= end_after) {
            edit->line = (int)(first - 1);
            edit->col = (int)before[first - 1].len;
        }
    }
    array_free(&out);
}

AplLspFormatEdit apl_lsp_format_edit(const StrView *lines, size_t count, int width) {
    AplLspFormatEdit edit = {0};
    if (!count) return edit;
    Str text = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    const AplFormatOptions options = {.width = width > 0 ? width : 100, .indent = 4};
    AplFormatResult formatted = apl_format(str_view(&text), &options);
    if (!formatted.ok) {
        if (formatted.error_line > 0) str_appendf(&edit.error, "line %d: ", formatted.error_line);
        str_append(&edit.error, str_view(&formatted.error));
    } else if (!sv_eq(str_view(&text), str_view(&formatted.text))) {
        changed_lines(&edit, lines, count, sv_make(str_cstr(&formatted.text), formatted.text.len));
    }
    apl_format_result_free(&formatted);
    str_free(&text);
    return edit;
}

void apl_lsp_format_edit_free(AplLspFormatEdit *edit) {
    str_free(&edit->new_text);
    str_free(&edit->error);
    *edit = (AplLspFormatEdit){0};
}
