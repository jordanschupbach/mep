#include "c_ast_source.h"

#include "base/mem.h"

#include <stdlib.h>

static size_t continuation_end(StrView line) {
    size_t end = line.len;
    while (end > 0) {
        const char c = line.ptr[end - 1];
        if (c != ' ' && c != '\t' && c != '\r') break;
        end--;
    }
    return end > 0 && line.ptr[end - 1] == '\\' ? end - 1 : SV_NPOS;
}

CAstSource c_ast_source_splice(const StrView *lines, size_t count) {
    CAstSource result = {0};
    result.line_count = count;
    if (!count) return result;

    size_t total = 0;
    for (size_t i = 0; i < count; i++) total += lines[i].len + 1;
    str_reserve(&result.text, total);
    result.line_offsets = xmalloc(xmul(count, sizeof *result.line_offsets));

    for (size_t i = 0; i < count; i++) {
        const StrView line = lines[i];
        result.line_offsets[i] = result.text.len;
        // GCC accepts spaces, tabs, and carriage returns after the backslash.
        const size_t splice = i + 1 < count ? continuation_end(line) : SV_NPOS;
        const size_t keep = splice == SV_NPOS ? line.len : splice;
        str_append(&result.text, sv_sub(line, 0, keep));
        if (splice == SV_NPOS) str_push(&result.text, '\n');
    }
    return result;
}

void c_ast_source_position(const CAstSource *source, size_t offset, CPos *position) {
    if (!source->line_count) {
        *position = (CPos){0, 0};
        return;
    }
    if (offset > source->text.len) offset = source->text.len;
    // A fully spliced empty line shares the next line's offset. Use the last match.
    size_t lo = 0;
    size_t hi = source->line_count;
    while (lo + 1 < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (source->line_offsets[mid] <= offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    *position = (CPos){(int)lo, (int)(offset - source->line_offsets[lo])};
}

void c_ast_source_free(CAstSource *source) {
    str_free(&source->text);
    free(source->line_offsets);
    *source = (CAstSource){0};
}
