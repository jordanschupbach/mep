#include "vb_lsp_edits.h"

#include "vb_format.h"

static StrView strip_cr(StrView line) {
    if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
    return line;
}

bool vb_lsp_format_edits(const StrView *lines, size_t count, int indent,
                         int first_line, int last_line, VbLspFormatEdits *edits, Str *error) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    VbFormatOptions options = {100, indent > 0 && indent <= 16 ? indent : 4};
    VbFormatResult result = vb_format_source(str_view(&text), &options);
    str_free(&text);
    if (!result.ok) {
        str_clear(error);
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append(error, str_view(&result.error));
        vb_format_result_free(&result);
        return false;
    }
    StrView rest = str_view(&result.text), row;
    size_t formatted_count = 0;
    while (sv_split_next(&rest, '\n', &row)) formatted_count++;
    if (formatted_count != count) {
        str_set(error, SV_LIT("the formatter changed the number of lines"));
        vb_format_result_free(&result);
        return false;
    }
    rest = str_view(&result.text);
    for (size_t i = 0; sv_split_next(&rest, '\n', &row); i++) {
        if (first_line >= 0 && ((int)i < first_line || (int)i > last_line)) continue;
        StrView old = strip_cr(lines[i]);
        row = strip_cr(row);
        if (sv_eq(row, old)) continue;
        VbLspFormatEdit edit = {(int)i, (int)old.len, str_from(row)};
        array_push(edits, edit);
    }
    vb_format_result_free(&result);
    return true;
}

void vb_lsp_format_edits_free(VbLspFormatEdits *edits) {
    for (size_t i = 0; i < edits->len; i++) str_free(&edits->items[i].new_text);
    array_free(edits);
}
