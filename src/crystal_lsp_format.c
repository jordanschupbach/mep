#include "crystal_lsp_format.h"

#include "base/array.h"
#include "crystal_format_api.h"

typedef ARRAY(StrView) CrFormatLines;

bool crystal_lsp_format(size_t count, CrLspFormatLine line_at, const void* context,
                        CrLspFormatEdit* edit) {
    *edit = (CrLspFormatEdit){0};
    Str input = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&input, '\n');
        str_append(&input, line_at(context, i));
    }

    CrystalFormatResult result = crystal_format_source(str_view(&input), true);
    StrView formatted = str_view(&result.text);
    str_free(&result.error);
    if (!result.ok || sv_eq(formatted, str_view(&input))) {
        str_free(&result.text);
        str_free(&input);
        return false;
    }

    CrFormatLines lines = ARRAY_INIT;
    StrView remaining = formatted.len ? formatted : SV_LIT("");
    StrView line;
    while (sv_split_next(&remaining, '\n', &line)) array_push(&lines, line);

    size_t head = 0;
    while (head < count && head < lines.len && sv_eq(line_at(context, head), lines.items[head])) ++head;
    size_t tail = 0;
    while (tail < count - head && tail < lines.len - head &&
           sv_eq(line_at(context, count - 1 - tail), lines.items[lines.len - 1 - tail])) ++tail;

    edit->start_line = head;
    edit->end_line = count - tail;
    for (size_t i = head; i < lines.len - tail; ++i) {
        str_append(&edit->replacement, lines.items[i]);
        str_push(&edit->replacement, '\n');
    }
    array_free(&lines);
    str_free(&result.text);
    str_free(&input);
    return true;
}
