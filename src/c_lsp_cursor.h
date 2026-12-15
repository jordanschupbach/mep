#ifndef MEP_C_LSP_CURSOR_H
#define MEP_C_LSP_CURSOR_H

#include "c_ast_frontend.h"
#include "c_lsp_binding.h"
#include "c_lsp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspCursorWord {
    int start, end;
} CLspCursorWord;

typedef struct CLspCursorRegion {
    CAstLexSpan span;
    bool includes_end;
} CLspCursorRegion;

typedef ARRAY(CLspCursorRegion) CLspCursorRegions;

CLspCursorWord c_lsp_cursor_word(StrView line, int col, bool include_following);
CLspCursorRegions c_lsp_cursor_regions(const CAstFrontend *frontend);
bool c_lsp_cursor_in_region(const CLspCursorRegions *regions, CPos position);
void c_lsp_cursor_regions_free(CLspCursorRegions *regions);

bool c_lsp_cursor_after_member(StrView text, int word_start);

// word_start follows the member access operator, with optional whitespace.
// When resolved_type is provided, it receives an owned copy on success.
const CNode *c_lsp_member_record(const CLspTypes *types, const CLspScopes *scopes, const CLspBindings *bindings,
                                StrView text, int word_start, CType *resolved_type);

#ifdef __cplusplus
}
#endif
#endif
