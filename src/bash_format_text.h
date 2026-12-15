#ifndef MEP_BASH_FORMAT_TEXT_H
#define MEP_BASH_FORMAT_TEXT_H

#include "base/array.h"
#include "base/str.h"
#include "bash_parse_source.h"
#include "bash_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(size_t) BashFormatLineStarts;

// Splits source without changing CR bytes. One final newline ends a line.
void bash_format_lines(StrView text, StrList *lines, BashFormatLineStarts *starts);
size_t bash_format_offset(const BashFormatLineStarts *starts, size_t source_length, int line, int column);
typedef struct BashFormatIndentVotes {
    size_t tabs;
    bool has_votes;
    size_t spaces[16];
} BashFormatIndentVotes;

typedef struct BashFormatCaseVotes {
    size_t indented, flat;
} BashFormatCaseVotes;

bool bash_format_at_line_indent(StrView line, int column);
void bash_format_vote_indent(BashFormatIndentVotes *votes, StrView line, int column);
Str bash_format_choose_indent(const BashFormatIndentVotes *votes, StrView fallback);
void bash_format_vote_case(BashFormatCaseVotes *votes, StrView opener, StrView item, int column);
typedef enum BashFormatIndentChild {
    BASH_INDENT_STATEMENT, BASH_INDENT_PIPELINE, BASH_INDENT_COMMAND,
    BASH_INDENT_BODY, BASH_INDENT_CASE_ITEM, BASH_INDENT_WORD,
    BASH_INDENT_SUBCOMMAND, BASH_INDENT_CASE_BODY
} BashFormatIndentChild;

typedef struct BashFormatIndentNode {
    const void *node;
    BashRange range;
    size_t statements, pipelines, commands, bodies, case_items, words, terminator_width;
    bool function, case_command, simple;
} BashFormatIndentNode;

typedef struct BashFormatIndentOps {
    BashFormatIndentNode (*child)(const void *, BashFormatIndentChild, size_t);
    StrView (*line)(const void *, size_t);
} BashFormatIndentOps;

Str bash_format_detect_indent(BashFormatIndentNode top, const BashFormatIndentOps *ops,
                              const void *source, size_t lines, StrView fallback);
bool bash_format_inline_range(BashRange body, int open_line, int close_line);
bool bash_format_input_blank(StrView text);
bool bash_format_input_supported(StrView text);

StrView bash_format_trim_right(StrView text);
int bash_format_indent_columns(StrView line);
Str bash_format_collapse(StrView text);
Str bash_format_arithmetic(StrView text, bool signature);
typedef struct BashFormatParseInfo {
    void *document;
    bool syntax_error;
    size_t diagnostic_count;
} BashFormatParseInfo;

typedef struct BashFormatDiagnosticView {
    StrView code, message;
    int line;
    bool warning;
} BashFormatDiagnosticView;

typedef struct BashFormatAstOps {
    BashFormatParseInfo (*parse)(StrView input);
    void (*free_document)(void *document);
    BashFormatDiagnosticView (*diagnostic)(const void *document, size_t index);
    Str (*render)(const void *document, const BashFormatOptions *options);
    bool (*same_script)(const void *before, const void *after, int *bad_line);
} BashFormatAstOps;

const BashFormatAstOps *bash_format_ast_ops(void);

typedef struct BashFormatSpanOps {
    BashRange (*range)(void *context, size_t index);
    Str (*signature)(void *context, size_t index);
} BashFormatSpanOps;

Str bash_format_span_signature(StrView source, const BashFormatLineStarts *starts, BashRange range,
                               size_t count, const BashFormatSpanOps *ops, void *context);
void bash_format_heredoc_signature(Str *out, StrView target, int first, int last, bool strip_tabs,
                                   size_t count, StrView (*line)(const void *, size_t), const void *context);

typedef void (*BashFormatSignatureChild)(void *context, size_t index, Str *out);
typedef StrView (*BashFormatSignatureSeparator)(const void *context, size_t index);

void bash_format_signature_sequence(Str *out, StrView open, StrView close, size_t count,
                                    BashFormatSignatureChild child, BashFormatSignatureSeparator separator,
                                    void *context);
void bash_format_assignment_signature(Str *out, StrView name, const StrView *subscript, bool append,
                                      bool declaration, bool array, size_t count,
                                      BashFormatSignatureChild word, void *context);

typedef enum BashFormatCommandChild {
    BASH_SIG_ASSIGNMENT, BASH_SIG_WORD, BASH_SIG_REDIRECT, BASH_SIG_BODY, BASH_SIG_ITEM,
    BASH_SIG_ARITH, BASH_SIG_SUBJECT, BASH_SIG_CASE_ITEM, BASH_SIG_COMMAND, BASH_SIG_CONDITION,
    BASH_SIG_CHILD_COUNT
} BashFormatCommandChild;

typedef struct BashFormatCommandSignature {
    int kind;
    bool has_else, loop, has_in, function_like, function_keyword;
    StrView variable, name;
    size_t counts[BASH_SIG_CHILD_COUNT];
} BashFormatCommandSignature;

void bash_format_command_signature(Str *out, const BashFormatCommandSignature *command,
    void (*child)(void *, BashFormatCommandChild, size_t, Str *), void *context);
Str bash_format_substitution_signature(StrView text, bool process, bool backquoted, bool has_body,
    bool (*parse_body)(void *, StrView, Str *), Str (*body)(void *), void *context);
Str bash_format_arithmetic_signature(StrView text);

typedef struct BashFormatSignatureOps {
    Str (*statement)(void *context, size_t index);
    int (*line)(const void *context, size_t index, bool comment);
    StrView (*comment)(const void *context, size_t index);
} BashFormatSignatureOps;

typedef struct BashFormatSignatureInput {
    void *context;
    size_t statements, comments;
} BashFormatSignatureInput;

bool bash_format_same_script(BashFormatSignatureInput before, BashFormatSignatureInput after,
                             const BashFormatSignatureOps *ops, int *error_line);

typedef struct BashFormatOutputLine {
    StrView text;
    bool raw;
} BashFormatOutputLine;

Str bash_format_join_output(const BashFormatOutputLine *lines, size_t count);
typedef struct BashFormatHeredoc {
    int first, last;
    bool strip_tabs;
    int indent;
} BashFormatHeredoc;
typedef ARRAY(BashFormatHeredoc) BashFormatHeredocs;

typedef struct BashFormatRow {
    Str text;
    bool raw;
} BashFormatRow;
typedef ARRAY(BashFormatRow) BashFormatRows;

typedef struct BashFormatOutput {
    StrView unit;
    BashFormatRows lines;
    Str current;
    BashFormatHeredocs pending;
    int indent, next_indent, line_indent, last_source_line;
} BashFormatOutput;

typedef struct BashFormatTrial {
    size_t line_count;
    Str current;
    BashFormatHeredocs pending;
    int indent, next_indent, line_indent, last_source_line;
} BashFormatTrial;

void bash_format_output_init(BashFormatOutput *output, StrView unit);
void bash_format_output_free(BashFormatOutput *output);
void bash_format_output_emit(BashFormatOutput *output, StrView text);
void bash_format_output_comment(BashFormatOutput *output, StrView comment);
int bash_format_output_indent(const BashFormatOutput *output);
void bash_format_output_heredoc(BashFormatOutput *output, int first, int last, bool strip_tabs);
void bash_format_output_newline(BashFormatOutput *output, size_t source_lines,
    StrView (*line_at)(const void *context, size_t line), const void *context);
void bash_format_output_gap(BashFormatOutput *output);
BashFormatTrial bash_format_output_begin_trial(const BashFormatOutput *output);
bool bash_format_output_finish_trial(BashFormatOutput *output, BashFormatTrial *trial);
Str bash_format_output_finish(BashFormatOutput *output);

Str bash_format_unescape_backquote(StrView text);

#ifdef __cplusplus
}
#endif

#endif
