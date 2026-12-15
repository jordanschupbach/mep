#include "objc_lsp_format_edits.h"
#include "objc_lsp_tools.h"

typedef ARRAY(StrView) LineViews;

static StrView without_cr(StrView line) {
    if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
    return line;
}

ObjcFormatEdits objc_format_edits(const StrView *original, size_t count, StrView formatted) {
    ObjcFormatEdits edits = ARRAY_INIT;
    LineViews lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&formatted, '\n', &line)) array_push(&lines, without_cr(line));
    if (lines.len && !lines.items[lines.len - 1].len && !(count && !original[count - 1].len)) --lines.len;
    if (!lines.len) array_push(&lines, SV_LIT(""));

    if (!count) {
        ObjcFormatEdit edit = {0};
        for (size_t i = 0; i < lines.len; ++i) {
            if (i) str_push(&edit.text, '\n');
            str_append(&edit.text, lines.items[i]);
        }
        if (edit.text.len) array_push(&edits, edit);
        else str_free(&edit.text);
        array_free(&lines);
        return edits;
    }

    const size_t common = lines.len < count ? lines.len : count;
    for (size_t i = 0; i < common; ++i) {
        const StrView old = without_cr(original[i]);
        if (sv_eq(old, lines.items[i])) continue;
        ObjcFormatEdit edit = {{(int)i, 0, (int)i, (int)old.len}, str_from(lines.items[i])};
        array_push(&edits, edit);
    }
    if (lines.len < count) {
        const int keep = (int)lines.len - 1;
        ObjcFormatEdit edit = {{keep, (int)lines.items[keep].len, (int)count - 1, (int)original[count - 1].len}, STR_INIT};
        array_push(&edits, edit);
    } else if (lines.len > count) {
        const int last = (int)count - 1;
        const int col = (int)original[count - 1].len;
        ObjcFormatEdit edit = {{last, col, last, col}, STR_INIT};
        for (size_t i = count; i < lines.len; ++i) {
            str_push(&edit.text, '\n');
            str_append(&edit.text, lines.items[i]);
        }
        array_push(&edits, edit);
    }
    array_free(&lines);
    return edits;
}

void objc_format_edits_free(ObjcFormatEdits *edits) {
    for (size_t i = 0; i < edits->len; ++i) str_free(&edits->items[i].text);
    array_free(edits);
}

ObjcFormatEdits objc_format_document(const StrView *lines, size_t count, StrView path, Str *error) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    Str formatted = objc_format_source(str_view(&text), path, error);
    ObjcFormatEdits edits = ARRAY_INIT;
    if (!error->len) edits = objc_format_edits(lines, count, str_view(&formatted));
    str_free(&formatted);
    str_free(&text);
    return edits;
}
