#include "fortran_lsp_format.h"

#include "fortran_format.h"
#include "fortran_parse_tokens.h"

bool fortran_lsp_format_edit(const StrList *lines, StrView path, FortranFormatEdit *edit, Str *error) {
    *edit = (FortranFormatEdit){0};
    if (fortran_path_fixed_form(path)) {
        str_set(error, SV_LIT("fixed-form source is not formatted (fprettify's rules are for free form)"));
        return false;
    }
    Str text = STR_INIT;
    for (size_t i = 0; i < lines->len; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, str_view(&lines->items[i]));
    }
    str_push(&text, '\n');
    const FortranFormatOptions options = {.width = 132, .indent = 3};
    FortranFormatResult format = fortran_format(str_view(&text), &options);
    if (!format.ok) {
        str_clear(error);
        if (format.error_line > 0) str_appendf(error, "line %d: ", format.error_line);
        str_append(error, str_view(&format.error));
        fortran_format_result_free(&format);
        str_free(&text);
        return false;
    }
    StrView formatted = str_view(&format.text);
    if (formatted.len && formatted.ptr[formatted.len - 1] == '\n') formatted.len--;
    bool changed = !sv_eq(formatted, sv_sub(str_view(&text), 0, text.len - 1));
    str_free(&text);
    if (!changed) {
        fortran_format_result_free(&format);
        return false;
    }
    StrList output = fortran_source_lines(formatted);
    fortran_format_result_free(&format);
    size_t first = 0;
    while (first < lines->len && first < output.len &&
           sv_eq(str_view(&lines->items[first]), str_view(&output.items[first]))) first++;
    size_t old_end = lines->len, new_end = output.len;
    while (old_end > first && new_end > first &&
           sv_eq(str_view(&lines->items[old_end - 1]), str_view(&output.items[new_end - 1]))) {
        old_end--;
        new_end--;
    }
    edit->start = (FortranSourcePos){(int)first, 0};
    if (old_end < lines->len) {
        edit->end = (FortranSourcePos){(int)old_end, 0};
        for (size_t i = first; i < new_end; i++) {
            str_append(&edit->text, str_view(&output.items[i]));
            str_push(&edit->text, '\n');
        }
    } else {
        edit->end = lines->len ? (FortranSourcePos){(int)lines->len - 1, (int)lines->items[lines->len - 1].len}
                               : (FortranSourcePos){0, 0};
        if (first > 0 && first == lines->len && new_end > first) {
            edit->start = (FortranSourcePos){(int)first - 1, (int)lines->items[first - 1].len};
            str_push(&edit->text, '\n');
        }
        for (size_t i = first; i < new_end; i++) {
            if (i > first) str_push(&edit->text, '\n');
            str_append(&edit->text, str_view(&output.items[i]));
        }
    }
    strlist_free(&output);
    return true;
}
