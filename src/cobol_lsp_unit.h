#ifndef MEP_COBOL_LSP_UNIT_H
#define MEP_COBOL_LSP_UNIT_H

#include "base/map.h"
#include "cobol_lsp_doc.h"
#include "cobol_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) CobolLspIndices;

typedef struct CobolLspUnitToken {
    CobolLspToken lex;  // raw text borrows from the unit's source lines
    int line;
    bool first_on_line;
} CobolLspUnitToken;

typedef struct CobolLspUnitItem {
    StrView name, key, call_name;  // borrowed from tokens or the owned calls list
    int level, line, col, end_col, end_line;
    Str decl, clauses;
    StrList doc, calls;
    int doc_line, parent;
    bool doc_shared;
    CobolLspIndices children;
} CobolLspUnitItem;

typedef struct CobolLspUnitCopy {
    StrView name;
    int line, col, end_col, kw_line, kw_col, kw_end_col;
} CobolLspUnitCopy;

typedef struct CobolLspDocSpan { int first, last; } CobolLspDocSpan;

typedef struct CobolLspIndexedCall {
    int item;
    Str name;
} CobolLspIndexedCall;

typedef struct CobolLspUnitIndex {
    StrMap names;  // uppercase name -> CobolLspIndices
    StrMap calls;  // lowercase program -> CobolLspIndexedCall
} CobolLspUnitIndex;

typedef struct CobolLspParsedUnit {
    ARRAY(CobolLspUnitToken) tokens;
    ARRAY(CobolLspUnitItem) items;
    ARRAY(CobolLspUnitCopy) copies;
    CobolLspIndices divisions;
    ARRAY(CobolLspDocSpan) doc_blocks;
    int last_code_line;
    CobolLspUnitIndex index;
} CobolLspParsedUnit;

CobolLspDocText cobol_lsp_item_doc(const CobolLspUnitItem *item);

/** @brief Parses source lines, which must outlive the returned unit. */
CobolLspParsedUnit cobol_lsp_parse_unit(const StrView *lines, size_t count);
/** @brief Index of token at the byte column, or one ending there if none starts there. */
int cobol_lsp_unit_token_at(const CobolLspParsedUnit *unit, int line, int col);
/** @brief Index of a COPY reference whose name or keyword is at the byte column. */
int cobol_lsp_unit_copy_at(const CobolLspParsedUnit *unit, int line, int col);
void cobol_lsp_unit_free(CobolLspParsedUnit *unit);
void cobol_lsp_unit_index_free(CobolLspUnitIndex *index);

#ifdef __cplusplus
}
#endif
#endif
