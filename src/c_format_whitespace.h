#ifndef MEP_C_FORMAT_WHITESPACE_H
#define MEP_C_FORMAT_WHITESPACE_H

#include "c_format_replacements.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtTabStyle {
    CFMT_TAB_NEVER,
    CFMT_TAB_FOR_INDENTATION,
    CFMT_TAB_FOR_CONTINUATION_AND_INDENTATION,
    CFMT_TAB_ALIGN_WITH_SPACES,
    CFMT_TAB_ALWAYS
} CFmtTabStyle;

typedef struct CFmtWhitespace {
    StrView postfix, prefix;
    CFmtTabStyle tab_style;
    unsigned tab_width, indent_width, indent_level;
    unsigned spaces, start_column;
    unsigned newlines, previous_end_column, escaped_column;
    bool aligned, escaped, crlf;
} CFmtWhitespace;

Str cfmt_whitespace_render(const CFmtWhitespace *change);

typedef struct CFmtWhitespaceEdit {
    size_t start, end;
    CFmtWhitespace layout;
    bool replace;
} CFmtWhitespaceEdit;

// Edits are sorted by source start and end, preserving the order of ties.
CFmtReplacements cfmt_whitespace_edits(StrView source, const CFmtWhitespaceEdit *edits, size_t count);

typedef struct CFmtLineBreak {
    size_t start, end;
    size_t postfix_length, prefix_length;
    unsigned token_width, newlines, start_column;
    int spaces;
    bool inside_token, eof, comment, line_comment;

    unsigned token_length, previous_end_column;
    bool trailing_comment;
    size_t block_comment_start; // SV_NPOS when there is no preceding comment start.
    int indentation_offset;
    bool replace, continues_directive, skip_trailing_alignment;
    unsigned indent;
} CFmtLineBreak;

void cfmt_whitespace_measure(StrView source, CFmtLineBreak *changes, size_t count);
void cfmt_whitespace_align_comments(StrView source, CFmtLineBreak *changes, size_t count,
                                    unsigned column_limit, unsigned indent_width);

typedef enum CFmtAlignmentFlags {
    CFMT_ALIGN_COMMENT = 1u << 0,
    CFMT_ALIGN_STRING = 1u << 1,
    CFMT_ALIGN_COMMA = 1u << 2,
    CFMT_ALIGN_FUNCTION = 1u << 3,
    CFMT_ALIGN_LAMBDA_BRACE = 1u << 4,
    CFMT_ALIGN_IDENTIFIER = 1u << 5,
    CFMT_ALIGN_TEMPLATE_CLOSE = 1u << 6,
    CFMT_ALIGN_LEFT_PAREN = 1u << 7,
    CFMT_ALIGN_LAMBDA_SQUARE = 1u << 8,
    CFMT_ALIGN_MATCHING_LAMBDA_BRACE = 1u << 9,
    CFMT_ALIGN_INITIALIZER_BRACE = 1u << 10,
    CFMT_ALIGN_CONDITIONAL = 1u << 11,
    CFMT_ALIGN_DESIGNATOR = 1u << 12,
    CFMT_ALIGN_FOLLOWS_CONDITIONAL = 1u << 13,
    CFMT_ALIGN_LEFT_BRACE = 1u << 14,
    CFMT_ALIGN_RIGHT_BRACE = 1u << 15,
    CFMT_ALIGN_TEMPLATE_OPEN = 1u << 16,
    CFMT_ALIGN_EQUAL = 1u << 17,
    CFMT_ALIGN_RIGHT_PAREN = 1u << 18,
    CFMT_ALIGN_POINTER = 1u << 19,
    CFMT_ALIGN_MATCH = 1u << 20
} CFmtAlignmentFlags;

typedef struct CFmtAlignmentChange {
    unsigned flags, indent, nesting;
    int conditional_level;
    unsigned newlines, token_length, min_spaces;
    bool inside_token;
    unsigned column, previous_end_column;
    int spaces;
} CFmtAlignmentChange;

typedef struct CFmtConditionalNesting {
    ARRAY(bool) open;
    int level;
} CFmtConditionalNesting;

// Pushes all opening scopes, reports the current conditional depth, then closes scopes.
int cfmt_whitespace_conditional_level(CFmtConditionalNesting *nesting, const bool *opens,
                                      size_t open_count, unsigned close_count);
void cfmt_whitespace_conditional_push(CFmtConditionalNesting *nesting, bool conditional);
void cfmt_whitespace_conditional_free(CFmtConditionalNesting *nesting);

void cfmt_whitespace_align_conditionals(CFmtAlignmentChange *changes, size_t count, unsigned column_limit,
                                        bool bin_pack_arguments, bool align_pointers_right);

typedef struct CFmtMacroLine {
    unsigned previous_end_column;
    unsigned escaped_column;
    bool continues_directive;
} CFmtMacroLine;

// Lines are in source order and exclude the first token's leading whitespace.
void cfmt_whitespace_align_macros(CFmtMacroLine *lines, size_t count, unsigned right_column);

typedef struct CFmtWhitespaceChange {
    const void *token;
    size_t start, end, order;
    Str postfix, prefix;
    unsigned column, newlines;
    int spaces;
    bool replace, aligned, continued, inside_token;
} CFmtWhitespaceChange;

typedef ARRAY(CFmtWhitespaceChange) CFmtWhitespaceChanges;

typedef struct CFmtWhitespaceToken {
    unsigned width, indent, nesting, min_spaces, flags;
    int conditional_level;
    bool eof, line_comment, skip_comment_alignment;
} CFmtWhitespaceToken;

// Supplies token metadata after sorting, when annotation and layout are complete.
typedef CFmtWhitespaceToken (*CFmtWhitespaceDescribe)(const CFmtWhitespaceChange *change,
                                                      const void *previous_token,
                                                      CFmtConditionalNesting *scopes);

typedef struct CFmtWhitespaceStyle {
    CFmtTabStyle tab_style;
    unsigned tab_width, indent_width, column_limit;
    bool crlf, align_conditionals, align_comments, align_macros_right, bin_pack_arguments, align_pointers_right;
} CFmtWhitespaceStyle;

void cfmt_whitespace_record(CFmtWhitespaceChanges *changes, CFmtWhitespaceChange change,
                            StrView postfix, StrView prefix);
void cfmt_whitespace_changes_free(CFmtWhitespaceChanges *changes);
CFmtReplacements cfmt_whitespace_generate(StrView source, CFmtWhitespaceChanges *changes,
                                          CFmtWhitespaceStyle style, CFmtWhitespaceDescribe describe);

#ifdef __cplusplus
}
#endif

#endif
