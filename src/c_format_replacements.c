#include "c_format_replacements.h"

bool cfmt_input_uses_crlf(StrView source) {
    size_t cr = 0, lf = 0;
    for (size_t i = 0; i < source.len; i++) {
        cr += source.ptr[i] == '\r';
        lf += source.ptr[i] == '\n';
    }
    return cr > lf / 2;
}

static bool overlaps(const CFmtReplacement *a, CFmtReplacementView b) {
    if (!a->length && !b.length) return a->offset == b.offset;
    if (a->offset < b.offset) return b.offset - a->offset < a->length;
    if (b.offset < a->offset) return a->offset - b.offset < b.length;
    return a->length && b.length;
}

static bool commute(StrView a, StrView b) {
    // Insertions at the same offset can combine if their ordering is immaterial.
    for (size_t i = 0; i < a.len + b.len; i++) {
        const char ab = i < a.len ? a.ptr[i] : b.ptr[i - a.len];
        const char ba = i < b.len ? b.ptr[i] : a.ptr[i - b.len];
        if (ab != ba) return false;
    }
    return true;
}

static CFmtReplacement copy_edit(CFmtReplacementView edit) {
    return (CFmtReplacement){edit.offset, edit.length, str_from(edit.text)};
}

bool cfmt_replacements_merge(CFmtReplacements *merged, const CFmtReplacementView *run, size_t count) {
    if (!count) return true;
    CFmtReplacements result = ARRAY_INIT;
    array_reserve(&result, merged->len + count);
    size_t next = 0;
    for (size_t i = 0; i < count; i++) {
        const CFmtReplacementView edit = run[i];
        while (next < merged->len && merged->items[next].offset < edit.offset) {
            array_push(&result, merged->items[next++]);
        }
        CFmtReplacement *same_or_next = next < merged->len ? &merged->items[next] : NULL;
        // Previous incoming edits with the same key live at the end of result.
        if (result.len && array_last(&result).offset == edit.offset) {
            same_or_next = &array_last(&result);
        }
        if (same_or_next && same_or_next->offset == edit.offset &&
            same_or_next->length == edit.length && sv_eq(str_view(&same_or_next->text), edit.text)) continue;
        if (same_or_next && overlaps(same_or_next, edit)) {
            if (same_or_next->length || edit.length || !commute(str_view(&same_or_next->text), edit.text)) goto conflict;
            str_append(&same_or_next->text, edit.text);
            continue;
        }
        if (result.len && &array_last(&result) != same_or_next && overlaps(&array_last(&result), edit)) goto conflict;
        if (same_or_next && same_or_next->offset == edit.offset) continue;
        array_push(&result, copy_edit(edit));
    }
    while (next < merged->len) array_push(&result, merged->items[next++]);
    free(merged->items);
    *merged = result;
    return true;

conflict:
    // The caller discards the merged batch after a conflict. Result owns
    // every edit already moved into it, so transfer the remaining entries.
    while (next < merged->len) array_push(&result, merged->items[next++]);
    free(merged->items);
    *merged = result;
    return false;
}

Str cfmt_replacements_apply(const CFmtReplacements *merged, StrView source) {
    Str output = {0};
    str_reserve(&output, source.len + source.len / 8);
    size_t position = 0;
    for (size_t i = 0; i < merged->len; i++) {
        const CFmtReplacement *edit = &merged->items[i];
        str_append(&output, sv_sub(source, position, edit->offset - position));
        str_append(&output, str_view(&edit->text));
        position = edit->offset + edit->length;
    }
    str_append(&output, sv_tail(source, position));
    return output;
}

void cfmt_replacements_free(CFmtReplacements *merged) {
    for (size_t i = 0; i < merged->len; i++) str_free(&merged->items[i].text);
    array_free(merged);
}
