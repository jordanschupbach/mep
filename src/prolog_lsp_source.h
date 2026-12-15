#ifndef MEP_PROLOG_LSP_SOURCE_H
#define MEP_PROLOG_LSP_SOURCE_H

#include "prolog_lsp_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str text;
    size_t *line_starts;
    size_t line_count;
    TSTree *tree;
} PrologSource;

typedef struct { int line, col, end_line, end_col; } PrologRange;
PrologRange prolog_lsp_node_range(TSNode node);

TSTree *prolog_lsp_parse(StrView text);
void prolog_lsp_source_init(PrologSource *source, const StrView *lines, size_t count);
void prolog_lsp_source_free(PrologSource *source);
size_t prolog_lsp_source_offset(const PrologSource *source, int line, int col);
StrView prolog_lsp_source_line(const PrologSource *source, size_t row);

typedef struct {
    Str name;
    StrView qualifier;
    int argument;
} PrologCall;

PrologCall prolog_lsp_call_at(const PrologSource *source, int line, int col);

typedef struct {
    TSNode node;
    Str name, qualifier;
    int arity;
    bool found, head, indicator;
} PrologFoundOccurrence;

typedef struct {
    TSNode node;
    bool definition;
} PrologReference;
typedef ARRAY(PrologReference) PrologReferences;

bool prolog_lsp_occurrence_at(const PrologSource *source, TSNode node, PrologFoundOccurrence *out);
void prolog_lsp_occurrence_free(PrologFoundOccurrence *occurrence);
PrologNodes prolog_lsp_variable_occurrences(const PrologSource *source, TSNode variable);
PrologReferences prolog_lsp_source_references(const PrologSource *source, TSNode node, StrView module);
void prolog_lsp_references_free(PrologReferences *refs);

typedef struct {
    StrView prefix, qualifier, library_path;
    int start, end;
    bool library, variable;
} PrologCompletionContext;

bool prolog_lsp_completion_context(const PrologSource *source, int line, int col, PrologCompletionContext *out);
bool prolog_lsp_completion_matches(StrView name, StrView prefix);
StrList prolog_lsp_completion_variables(const PrologSource *source, int line, const PrologCompletionContext *context);

#ifdef __cplusplus
}
#endif
#endif
