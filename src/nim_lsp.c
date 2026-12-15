#include "nim_lsp.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>

#include "base/map.h"
#include "nim_format.h"

static bool is_word_char(char c) { return isalnum((unsigned char)c) != 0 || c == '_'; }

NimLspCompletion nim_lsp_complete(const StrList *lines, int line, int col) {
    NimLspCompletion out = {0};
    if (line < 0 || (size_t)line >= lines->len) return out;
    const StrView current = str_view(&lines->items[line]);
    const int length = current.len > INT_MAX ? INT_MAX : (int)current.len;
    col = col < 0 ? 0 : col > length ? length : col;
    int start = col;
    while (start > 0 && is_word_char(current.ptr[start - 1])) --start;
    out.replace_start = start;
    out.replace_end = col;
    const StrView prefix = sv_sub(current, (size_t)start, (size_t)(col - start));

    StrMap words;
    strmap_init(&words, 1);
    for (size_t li = 0; li < lines->len; ++li) {
        const StrView text = str_view(&lines->items[li]);
        for (size_t i = 0; i < text.len;) {
            if (!is_word_char(text.ptr[i]) || isdigit((unsigned char)text.ptr[i])) {
                ++i;
                continue;
            }
            size_t end = i + 1;
            while (end < text.len && is_word_char(text.ptr[end])) ++end;
            if (!(li == (size_t)line && i == (size_t)start) && sv_starts_with(sv_tail(text, i), prefix))
                strmap_put(&words, sv_sub(text, i, end - i), NULL);
            i = end;
        }
    }

    size_t *order = strmap_sorted_order(&words);
    for (size_t i = 0; i < strmap_len(&words); ++i) strlist_push(&out.labels, strmap_key_at(&words, order[i]));
    free(order);
    strmap_free(&words);
    return out;
}

NimLspFormat nim_lsp_format(const StrList *lines, int width) {
    NimLspFormat out = {0};
    Str source = STR_INIT;
    for (size_t i = 0; i < lines->len; ++i) {
        if (i != 0) str_push(&source, '\n');
        str_append(&source, str_view(&lines->items[i]));
    }
    NimFormatOptions options = nim_format_defaults();
    if (width > 0) options.width = width;
    const NimFormatResult result = nim_format(str_view(&source), options);
    if (!result.ok) {
        if (result.error_line > 0) str_appendf(&out.error, "line %d: ", result.error_line);
        str_append(&out.error, result.error);
    } else if (!sv_eq(result.text, str_view(&source))) {
        out.changed = true;
        out.text = str_from(result.text);
        if (lines->len != 0) {
            out.end_line = (int)(lines->len - 1);
            out.end_col = (int)lines->items[lines->len - 1].len;
        }
    }
    str_free(&source);
    return out;
}
