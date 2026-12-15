#ifndef MEP_CRYSTAL_FORMAT_TEXT_H
#define MEP_CRYSTAL_FORMAT_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

size_t crystal_format_byte_of_char(const char* text, size_t size, size_t index, bool* found);
uint32_t crystal_format_char_at(const char* text, size_t size, size_t index);
size_t crystal_format_lstrip(const char* text, size_t size);
size_t crystal_format_rstrip(const char* text, size_t size);

bool crystal_format_same_nonspace(const char* left, size_t left_size, const char* right, size_t right_size);
bool crystal_format_text_at(const char* text, size_t size, int line, int column, const char* word, size_t word_size);

typedef struct {
    const char* data;
    size_t size;
} CrystalFormatView;

typedef enum {
    CRYSTAL_FORMAT_OK, CRYSTAL_FORMAT_SOURCE_ERROR, CRYSTAL_FORMAT_LAYOUT_ERROR,
    CRYSTAL_FORMAT_OUTPUT_ERROR, CRYSTAL_FORMAT_TREE_CHANGED, CRYSTAL_FORMAT_COMMENTS_CHANGED
} CrystalFormatStatus;

typedef struct {
    CrystalFormatView text;
    const char* error;
    int error_line;
} CrystalFormatStep;

typedef struct {
    CrystalFormatStatus (*layout)(void* context, CrystalFormatView source, CrystalFormatStep* result);
    bool (*parse)(void* context, CrystalFormatView text, bool formatted, CrystalFormatStep* result);
    bool (*same_tree)(void* context, CrystalFormatView source, CrystalFormatView formatted);
    bool (*same_comments)(void* context);
} CrystalFormatOps;

CrystalFormatStatus crystal_format_run(CrystalFormatView source, bool verify, const CrystalFormatOps* ops,
                                      void* context, CrystalFormatStep* result);

typedef void (*CrystalFormatWriteText)(void* context, const char* text, size_t size);
void crystal_format_proof_comment(const char* text, size_t size, bool* in_fence,
                                  CrystalFormatWriteText write_text, void* context);

typedef const char* (*CrystalFormatOutputLine)(const void* context, size_t index, size_t* size, bool* preserve);
void crystal_format_write_lines(size_t count, CrystalFormatOutputLine line_at, const void* lines,
                                CrystalFormatWriteText write_text, void* output);

typedef void (*CrystalFormatLineSink)(void* context, size_t offset, size_t length);
/* Chomped lines drop CR before LF and omit the final empty segment. */
void crystal_format_lines(const char* text, size_t size, bool chomp, CrystalFormatLineSink emit, void* context);

typedef struct {
    int start_line;
    int end_line;
    int difference;
} CrystalFormatHeredocFix;

typedef const char* (*CrystalFormatReadLine)(const void* context, int index, size_t* size);
typedef void (*CrystalFormatTrimLine)(void* context, int index, size_t count);
bool crystal_format_fix_heredocs(const CrystalFormatHeredocFix* fixes, size_t count,
                                 CrystalFormatReadLine read_line, CrystalFormatTrimLine trim_line, void* context);

typedef struct {
    uint64_t id;
    int line;
    int start_column;
    int middle_column;
    int end_column;
    bool number;
} CrystalFormatAlignInfo;

typedef void (*CrystalFormatPadLine)(void* context, int line, int column, int gap);
void crystal_format_align_infos(const CrystalFormatAlignInfo* infos, size_t count, int* comments,
                                size_t comment_count, int no_column, CrystalFormatPadLine pad, void* context);
void crystal_format_align_comments(size_t lines, const int* comments, size_t comment_count,
                                   int no_column, CrystalFormatPadLine pad, void* context);

typedef void (*CrystalFormatPreserveLine)(void* context, int line);
size_t crystal_format_macro_literal_size(CrystalFormatView raw, int line, size_t nesting,
                                        CrystalFormatPreserveLine preserve, void* context);
void crystal_format_macro_literal_escape(CrystalFormatView raw, size_t nesting, char* output);

void crystal_format_escape_bidi(CrystalFormatView raw, CrystalFormatWriteText write, void* context);

typedef uint32_t (*CrystalFormatCurrentChar)(const void* context);
typedef void (*CrystalFormatAdvanceChar)(void* context);
bool crystal_format_space_then(uint32_t expected, CrystalFormatCurrentChar current,
                               CrystalFormatAdvanceChar advance, void* context);
void crystal_format_regex_modifiers(CrystalFormatCurrentChar current, CrystalFormatAdvanceChar advance,
                                    CrystalFormatWriteText write, void* context);

typedef struct {
    CrystalFormatView prefix, body;
    bool fence, bare_fence, format_fence;
} CrystalFormatComment;
CrystalFormatComment crystal_format_comment(CrystalFormatView raw, bool standalone);

typedef struct {
    bool (*is_comment)(const void* context);
    bool (*empty_line)(const void* context);
    void (*indent)(void* context);
    CrystalFormatView (*raw)(void* context);
    bool (*needs_space)(const void* context);
    void (*space)(void* context);
    void (*align)(void* context);
    void (*fence)(void* context, bool bare, bool format);
    void (*write)(void* context, CrystalFormatComment text);
    void (*advance)(void* context);
    void (*next_line)(void* context, bool next_end);
} CrystalFormatCommentOps;
void crystal_format_comments(bool indent, bool consume_newline, bool next_end,
                             const CrystalFormatCommentOps* ops, void* context);

typedef CrystalFormatView (*CrystalFormatDocLine)(const void* context, int index);
typedef enum {
    CRYSTAL_DOC_OK, CRYSTAL_DOC_MISSING_MARKER, CRYSTAL_DOC_EMPTY_LINE
} CrystalFormatDocStatus;
CrystalFormatDocStatus crystal_format_extract_doc(int first, int last, CrystalFormatDocLine line_at,
    const void* lines, CrystalFormatWriteText write, void* output, size_t* column);

typedef struct {
    void (*range)(const void* context, size_t index, int* first, int* last);
    CrystalFormatDocLine line_at;
    void (*reset)(void* context);
    CrystalFormatWriteText write;
    bool (*format)(void* context, CrystalFormatView* formatted);
    void (*render)(void* context, size_t column, CrystalFormatView line);
    void (*replace)(void* context, int first, int last);
} CrystalFormatDocsOps;
CrystalFormatDocStatus crystal_format_docs(size_t count, const CrystalFormatDocsOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
