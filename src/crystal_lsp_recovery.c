#include "crystal_lsp_recovery.h"

#include <limits.h>
#include <string.h>

#include "base/array.h"

CrystalRecoveryResult crystal_lsp_parse_recover(size_t line_count, CrystalPositionLine line_at,
                                                CrystalRecoveryParse parse, void* context) {
    Str source = {0};
    for (size_t i = 0; i < line_count; ++i) {
        if (i) str_push(&source, '\n');
        str_append(&source, line_at(context, i));
    }
    CrystalRecoveryResult result = {0};
    CrystalParseFailure error = {0};
    result.ok = parse(context, str_view(&source), true, &error);
    if (result.ok) {
        str_free(&source);
        return result;
    }

    StrView first_line = error.message;
    if (first_line.len) {
        const char* newline = memchr(first_line.ptr, '\n', first_line.len);
        if (newline) first_line.len = (size_t)(newline - first_line.ptr);
    }
    str_set(&result.error, first_line);
    if (error.line > 0) {
        result.line = error.line - 1;
        const size_t index = (size_t)result.line;
        const StrView line = index < line_count ? line_at(context, index) : (StrView){0};
        result.column = crystal_lsp_byte_column(line, error.column);
    }

    ARRAY(size_t) offsets = ARRAY_INIT;
    size_t offset = 0;
    for (size_t i = 0; i < line_count; ++i) {
        array_push(&offsets, offset);
        offset += line_at(context, i).len;
        if (i + 1 < line_count) ++offset;
    }
    int appended = 0;
    for (int attempt = 0; attempt < 40 && error.line > 0; ++attempt) {
        const size_t index = (size_t)(error.line - 1);
        bool append = index >= offsets.len;
        if (!append) {
            const size_t start = offsets.items[index];
            const size_t end = index + 1 < offsets.len ? offsets.items[index + 1] - 1 : source.len;
            size_t first = start;
            while (first < end && (source.ptr[first] == ' ' || source.ptr[first] == '\t')) ++first;
            append = first == end;
            if (!append) memset(source.ptr + start, ' ', end - start);
        }
        if (append) {
            if (appended == 12) break;
            if (offsets.len) str_push(&source, '\n');
            array_push(&offsets, source.len);
            str_append(&source, SV_LIT("end"));
            ++appended;
        }
        if (parse(context, str_view(&source), false, &error)) {
            result.repaired = true;
            break;
        }
    }
    array_free(&offsets);
    str_free(&source);
    return result;
}

bool crystal_lsp_parse_warning(StrView warning, size_t line_count, CrystalPositionLine line_at,
                               const void* context, CrystalDiagSite* result) {
    const size_t first = sv_find_char(warning, ':', 0);
    if (first == SV_NPOS) return false;
    const size_t second = sv_find(warning, SV_LIT(": "), first + 1);
    if (second == SV_NPOS) return false;
    int64_t line, column;
    if (!sv_parse_i64(sv_make(warning.ptr, first), &line) ||
        !sv_parse_i64(sv_make(warning.ptr + first + 1, second - first - 1), &column) ||
        line < 0 || line > INT_MAX || column < 0 || column >= INT_MAX) return false;
    result->range = crystal_lsp_range_at((CrystalAstLocation){(int)line, (int)column},
                                         1, line_count, line_at, context);
    result->text = sv_make(warning.ptr + second + 2, warning.len - second - 2);
    return true;
}
