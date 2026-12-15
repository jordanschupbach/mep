#include "fish_lsp_format.h"

#include "base/array.h"
#include "fish_format.h"

typedef ARRAY(StrView) Lines;

static Lines split_lines(StrView text) {
    Lines lines = ARRAY_INIT;
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] != '\n') continue;
        array_push(&lines, sv_sub(text, start, i - start));
        start = i + 1;
    }
    array_push(&lines, sv_tail(text, start));
    return lines;
}

static void changed_lines(FishLspFormatEdit *edit, const StrView *before, size_t count, const Lines *after) {
    size_t prefix = 0, suffix = 0;
    while (prefix < count && prefix < after->len && sv_eq(before[prefix], after->items[prefix])) prefix++;
    while (suffix < count - prefix && suffix < after->len - prefix &&
           sv_eq(before[count - suffix - 1], after->items[after->len - suffix - 1])) suffix++;

    edit->found = true;
    edit->line = (int)prefix;
    size_t before_end = count - suffix, after_end = after->len - suffix;
    if (before_end < count) {
        edit->end_line = (int)before_end;
        for (size_t i = prefix; i < after_end; i++) {
            str_append(&edit->replacement, after->items[i]);
            str_push(&edit->replacement, '\n');
        }
        return;
    }
    if (count) {
        edit->end_line = (int)count - 1;
        edit->end_col = (int)before[count - 1].len;
    }
    if (prefix && prefix == count && after_end > prefix) {
        edit->line = (int)prefix - 1;
        edit->col = (int)before[prefix - 1].len;
        str_push(&edit->replacement, '\n');
    }
    for (size_t i = prefix; i < after_end; i++) {
        if (i > prefix) str_push(&edit->replacement, '\n');
        str_append(&edit->replacement, after->items[i]);
    }
}

FishLspFormatEdit fish_lsp_format_lines(const StrView *lines, size_t count) {
    FishLspFormatEdit edit = {0};
    Str input = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&input, '\n');
        str_append(&input, lines[i]);
    }
    FishFormatResult result = fish_format(str_view(&input), 4);
    if (!result.ok) {
        if (result.error_line > 0) str_appendf(&edit.error, "line %d: ", result.error_line);
        str_append(&edit.error, str_view(&result.error));
    } else {
        StrView formatted = str_view(&result.text);
        if (formatted.len && formatted.ptr[formatted.len - 1] == '\n') formatted.len--;
        if (!sv_eq(formatted, str_view(&input))) {
            Lines after = split_lines(formatted);
            changed_lines(&edit, lines, count, &after);
            array_free(&after);
        }
    }
    fish_format_result_free(&result);
    str_free(&input);
    return edit;
}

void fish_lsp_format_edit_free(FishLspFormatEdit *edit) {
    str_free(&edit->replacement);
    str_free(&edit->error);
}
