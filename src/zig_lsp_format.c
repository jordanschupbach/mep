#include "zig_lsp_entry.h"
#include "zig_format_driver.h"
#include "zig_lsp_text.h"

ZigLspFormatEdit zig_lsp_format_lines(const StrView *lines, size_t count, int width) {
    ZigLspFormatEdit edit = {0};
    Str input = zig_lsp_join_lines(lines, count);
    (void)width;  // Zig formatting uses a fixed layout.
    ZigFormatResult formatted = zig_format_source(str_view(&input), ZIG_FORMAT_AUTO);
    edit.ok = formatted.ok;
    if (edit.ok) {
        edit.text = formatted.text;
        formatted.text = (Str){0};
        edit.changed = zig_lsp_format_edit(lines, count, str_view(&input), str_view(&edit.text),
                                           &edit.end_line, &edit.end_column);
    } else {
        edit.error = zig_lsp_format_error(formatted.error_line, str_view(&formatted.error));
    }
    zig_format_result_free(&formatted);
    str_free(&input);
    return edit;
}

void zig_lsp_format_edit_free(ZigLspFormatEdit *edit) {
    str_free(&edit->text);
    str_free(&edit->error);
}
