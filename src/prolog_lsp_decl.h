#ifndef MEP_PROLOG_LSP_DECL_H
#define MEP_PROLOG_LSP_DECL_H

#include "prolog_lsp_index.h"
#include "prolog_lsp_text.h"
#include "prolog_lsp_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int first, last; } PrologClauseSpan;
typedef struct {
    Str name, qualifier, head;
    ARRAY(PrologClauseSpan) spans;
    int arity, line, col, end_col, end_line, doc_block;
    bool dcg, exported;
} PrologPredicate;

typedef struct {
    Str kind, spec, library, path;
    StrList only;
    int line, col, end_col;
    bool selective;
} PrologImport;

typedef struct {
    Str kind, text;
    int line, end_line;
} PrologDirectiveRow;

typedef struct { Str key; int line; } PrologClauseOrder;

typedef struct {
    Str module, module_doc, module_title;
    int module_line;
    StrList exports;
    ARRAY(PrologPredicate) predicates;
    ARRAY(PrologImport) imports;
    ARRAY(PrologDirectiveRow) directives;
    ARRAY(PrologClauseOrder) order;
    PrologDocBlocks blocks;
    PrologPredicateIndex lookup;
} PrologDeclarations;

void prolog_lsp_extract_declarations(StrView source, const TSTree *tree, PrologDeclarations *out);
void prolog_lsp_declarations_free(PrologDeclarations *file);
PrologPredicateDoc prolog_lsp_predicate_doc(const PrologDeclarations *file, const PrologPredicate *predicate);

#ifdef __cplusplus
}
#endif
#endif
