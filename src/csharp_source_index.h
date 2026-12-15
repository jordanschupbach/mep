#ifndef MEP_CSHARP_SOURCE_INDEX_H
#define MEP_CSHARP_SOURCE_INDEX_H

#include <stdbool.h>
#include <stddef.h>
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int* utf8_offsets;
    int* line_starts;
    int text_length;
    int line_count;
} CsSourceIndex;

typedef struct {
    int start_line;
    int start_col;
    int end_line;
    int end_col;
} CsSourceRange;

/* Initialize an empty index. The index owns its two arrays. */
bool cs_source_index_init(CsSourceIndex* index, const char16_t* text, size_t length);
void cs_source_index_free(CsSourceIndex* index);
int cs_source_utf8_offset(const CsSourceIndex* index, int utf16);
int cs_source_utf16_offset(const CsSourceIndex* index, int utf8);
void cs_source_line_col(const CsSourceIndex* index, int utf16, int* line, int* column);
CsSourceRange cs_source_range(const CsSourceIndex* index, int start, int end);
int cs_source_offset_of(const CsSourceIndex* index, int line, int column);

#ifdef __cplusplus
}
#endif

#endif
