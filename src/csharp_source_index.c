#include "csharp_source_index.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

static bool is_pair(const char16_t* text, size_t length, size_t i) {
    return text[i] >= 0xD800 && text[i] <= 0xDBFF && i + 1 < length &&
           text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF;
}

bool cs_source_index_init(CsSourceIndex* index, const char16_t* text, size_t length) {
    if (length >= INT_MAX || length >= SIZE_MAX / sizeof(int)) return false;
    int* offsets = malloc((length + 1) * sizeof(*offsets));
    if (!offsets) return false;

    int utf8 = 0;
    int line_count = 1;
    for (size_t i = 0; i < length; ++i) {
        const char16_t c = text[i];
        offsets[i] = utf8;
        if (c == u'\n' || (c == u'\r' && (i + 1 == length || text[i + 1] != u'\n'))) ++line_count;
        const bool pair = is_pair(text, length, i);
        const int width = pair ? 4 : c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
        if (utf8 > INT_MAX - width) {
            free(offsets);
            return false;
        }
        if (pair) offsets[++i] = utf8 + 2;  /* Inside the pair, not a character boundary. */
        utf8 += width;
    }
    offsets[length] = utf8;

    int* starts = malloc((size_t)line_count * sizeof(*starts));
    if (!starts) {
        free(offsets);
        return false;
    }
    int line = 0;
    starts[line++] = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == u'\r' && i + 1 < length && text[i + 1] == u'\n') ++i;
        if (text[i] == u'\r' || text[i] == u'\n') starts[line++] = (int)(i + 1);
    }
    *index = (CsSourceIndex){offsets, starts, (int)length, line_count};
    return true;
}

void cs_source_index_free(CsSourceIndex* index) {
    free(index->utf8_offsets);
    free(index->line_starts);
    *index = (CsSourceIndex){0};
}

static int clamp_offset(const CsSourceIndex* index, int offset) {
    if (offset < 0) return 0;
    return offset > index->text_length ? index->text_length : offset;
}

int cs_source_utf8_offset(const CsSourceIndex* index, int utf16) {
    return index->utf8_offsets[clamp_offset(index, utf16)];
}

int cs_source_utf16_offset(const CsSourceIndex* index, int utf8) {
    int first = 0;
    int last = index->text_length + 1;
    while (first < last) {
        const int mid = first + (last - first) / 2;
        if (index->utf8_offsets[mid] < utf8) first = mid + 1;
        else last = mid;
    }
    return first;
}

void cs_source_line_col(const CsSourceIndex* index, int utf16, int* line, int* column) {
    utf16 = clamp_offset(index, utf16);
    int first = 0;
    int last = index->line_count;
    while (first < last) {
        const int mid = first + (last - first) / 2;
        if (index->line_starts[mid] <= utf16) first = mid + 1;
        else last = mid;
    }
    *line = first - 1;
    *column = index->utf8_offsets[utf16] - index->utf8_offsets[index->line_starts[*line]];
}

int cs_source_offset_of(const CsSourceIndex* index, int line, int column) {
    if (line < 0) return 0;
    if (line >= index->line_count) return index->text_length;
    const int start = index->line_starts[line];
    const int end = line + 1 < index->line_count ? index->line_starts[line + 1] : index->text_length;
    const int start_utf8 = index->utf8_offsets[start];
    if (column <= 0) return start;
    if (column >= index->utf8_offsets[end] - start_utf8) return end;
    return cs_source_utf16_offset(index, start_utf8 + column);
}

CsSourceRange cs_source_range(const CsSourceIndex* index, int start, int end) {
    CsSourceRange range;
    cs_source_line_col(index, start, &range.start_line, &range.start_col);
    cs_source_line_col(index, end, &range.end_line, &range.end_col);
    return range;
}
