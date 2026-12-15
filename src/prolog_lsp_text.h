#ifndef MEP_PROLOG_LSP_TEXT_H
#define MEP_PROLOG_LSP_TEXT_H

#include "base/str.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrList modes;
    Str body, title;
    int start_line, end_line;
    bool structured, module_doc;
} PrologDocBlock;
typedef ARRAY(PrologDocBlock) PrologDocBlocks;

PrologDocBlocks prolog_lsp_scan_docs(const StrView *lines, size_t count);
void prolog_lsp_doc_blocks_free(PrologDocBlocks *blocks);
int prolog_lsp_adjacent_doc(const PrologDocBlocks *blocks, const StrView *lines, size_t count, int line, StrView name);

typedef struct {
    StrView name, head, qualifier, module, declaration;
    const PrologDocBlock *block;
    size_t clause_count;
    int arity;
    bool dcg, exported;
} PrologPredicateDoc;

StrList prolog_lsp_predicate_modes(const PrologPredicateDoc *predicate);
Str prolog_lsp_predicate_signature(const PrologPredicateDoc *predicate);
Str prolog_lsp_predicate_markdown(const PrologPredicateDoc *predicate);

typedef struct {
    Str name;
    StrView qualifier;
    int arity;
} PrologDocQuery;

bool prolog_lsp_parse_doc_query(StrView text, PrologDocQuery *query);

Str prolog_lsp_code_span(StrView text);
Str prolog_lsp_doc_markdown(StrView raw);
Str prolog_lsp_doc_summary(StrView raw);
typedef struct {
    int start, end;
    Str documentation;
} PrologParameter;
typedef ARRAY(PrologParameter) PrologParameters;

PrologParameters prolog_lsp_parameters(StrView label, StrView raw_doc);
void prolog_lsp_parameters_free(PrologParameters *params);

Str prolog_lsp_unquote_atom(StrView name);
Str prolog_lsp_quote_atom(StrView name);
Str prolog_lsp_rename_spelling(StrView name, bool variable, Str *error);
Str prolog_lsp_indicator(StrView name, int arity, bool dcg);
bool prolog_lsp_parse_mode(StrView mode, Str *name, int *arity, bool *dcg);

#ifdef __cplusplus
}
#endif
#endif
