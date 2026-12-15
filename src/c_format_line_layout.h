#ifndef MEP_C_FORMAT_LINE_LAYOUT_H
#define MEP_C_FORMAT_LINE_LAYOUT_H

#include "base/array.h"
#include "c_format_line_join.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtLevelIndent {
    ARRAY(int) levels;
    unsigned indent, width, continuation_width;
} CFmtLevelIndent;

void cfmt_level_indent_init(CFmtLevelIndent *tracker, unsigned width, unsigned continuation_width,
                            unsigned start_level, int additional_indent);
void cfmt_level_indent_next(CFmtLevelIndent *tracker, unsigned level, bool directive, bool continuation);
void cfmt_level_indent_unmodified(CFmtLevelIndent *tracker, unsigned level, unsigned original_column,
                                  bool directive, bool continuation, bool comment);
void cfmt_level_indent_free(CFmtLevelIndent *tracker);

typedef struct CFmtFirstTokenLayout {
    unsigned original_newlines, max_empty_lines, level, indent, newline_indent;
    int cached_newlines;
    bool eof, closing_brace_at_end, has_previous_line, first, unescaped_newline;
    bool keep_empty_lines_at_start, previous_opens_block, directive_or_import, directive;
} CFmtFirstTokenLayout;

typedef struct CFmtFirstTokenEdit {
    unsigned newlines, indent;
    int cached_newlines;
    bool continues_directive;
} CFmtFirstTokenEdit;

CFmtFirstTokenEdit cfmt_line_first_token(const CFmtFirstTokenLayout *layout);
unsigned cfmt_line_column_limit(unsigned limit, bool directive, bool has_next,
                                bool next_directive, bool next_unescaped_newline);
unsigned cfmt_line_merge_column_limit(unsigned limit, bool directive, bool has_next,
                                      bool next_unescaped_newline, bool next_eof);

typedef struct CFmtLinePass {
    void *context;
    const CFmtJoinRules *join;
    unsigned indent_width, continuation_width, max_empty_lines;
    bool keep_empty_lines_at_start;
    void (*edit_first)(void *context, void *token, CFmtFirstTokenEdit edit);
    void (*preserve)(void *context, void *token, bool directive);
    void (*finalize)(void *token);
    unsigned (*format)(void *context, const void *lines, size_t index, unsigned indent,
                       bool search, bool dry_run);
} CFmtLinePass;

void cfmt_line_finalize(CFmtJoinToken (*describe)(const void *), void (*finalize)(void *), void *first);

typedef struct CFmtChildLayout {
    unsigned column, column_limit, length, level, indent, indent_width;
    size_t count;
    bool newline, must_break, previous_comment, trailing_comment;
} CFmtChildLayout;

typedef enum CFmtChildAction {
    CFMT_CHILD_REJECT,
    CFMT_CHILD_INLINE,
    CFMT_CHILD_BLOCK,
} CFmtChildAction;

typedef struct CFmtChildEdit {
    CFmtChildAction action;
    int additional_indent;
    unsigned inline_indent;
} CFmtChildEdit;

CFmtChildEdit cfmt_line_child_edit(CFmtChildLayout layout);
unsigned cfmt_format_line_pass(const CFmtLinePass *pass, bool dry_run, int additional_indent);

#ifdef __cplusplus
}
#endif

#endif
