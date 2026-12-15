#ifndef MEP_TCL_LSP_TEXT_H
#define MEP_TCL_LSP_TEXT_H

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TclLspTextRange {
#ifdef __cplusplus
    int line = 0, col = 0, end_line = 0, end_col = 0;
#else
    int line, col, end_line, end_col;
#endif
} TclLspTextRange;

typedef struct TclLspSpan {
#ifdef __cplusplus
    int start = 0, end = 0;
#else
    int start, end;
#endif
} TclLspSpan;

typedef struct TclLspRegion {
    int start, end, scope;
} TclLspRegion;

typedef struct TclLspFoldRow {
    int start_line, end_line;
    bool comment;
} TclLspFoldRow;

typedef ARRAY(TclLspFoldRow) TclLspFoldRows;

void tcl_lsp_text_pos(const int *starts, size_t count, int offset, int *line, int *col);
int tcl_lsp_text_offset(const int *starts, size_t count, int size, int line, int col);
void tcl_lsp_text_range(const int *starts, size_t count, int start, int end, TclLspTextRange *range);
int tcl_lsp_text_scope(const TclLspRegion *regions, size_t count, int offset);
void tcl_lsp_text_folds(const int *starts, size_t starts_count, const TclLspSpan *spans,
                        size_t span_count, const StrView *lines, size_t line_count,
                        TclLspFoldRows *out);
bool tcl_lsp_text_format(const StrView *lines, size_t count, int width,
                         TclLspTextRange *range, Str *replacement, Str *error);

typedef struct TclLspCompletionCursor {
    StrView prefix, ensemble;
    int start, end;
    bool variable, command;
} TclLspCompletionCursor;

typedef ARRAY(StrView) TclLspWordViews;

void tcl_lsp_completion_cursor(StrView line, int col, TclLspCompletionCursor *out);
bool tcl_lsp_completion_accept(StrMap *seen, StrView prefix, StrView label);
void tcl_lsp_completion_words(const StrView *lines, size_t count, size_t line,
                              const TclLspCompletionCursor *cursor, StrMap *seen, TclLspWordViews *out);
int tcl_lsp_signature_argument(const TclLspSpan *words, size_t count, int offset);

size_t tcl_lsp_name_tail(StrView name);
StrView tcl_lsp_builtin_name(StrView written);
bool tcl_lsp_plain_name(StrView name);
bool tcl_lsp_command_position(StrView line, int start);
StrView tcl_lsp_simple_var(StrView word);
StrView tcl_lsp_constructor_class(StrView word);
void tcl_lsp_usage_params(StrView usage, int skip, StrList *out);
void tcl_lsp_name_candidates(StrView name, StrView ns, bool allow_empty_ns, StrList *out);
bool tcl_lsp_ends_with_tail(StrView qname, StrView name);
bool tcl_lsp_accepts_arity(unsigned mask, bool more, int count);
bool tcl_lsp_new_subcommand(StrView name);
void tcl_lsp_uri_path(StrView uri, Str *out);

#ifdef __cplusplus
}
#endif

#endif
