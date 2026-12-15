#ifndef MEP_OBJC_LSP_STREAM_H
#define MEP_OBJC_LSP_STREAM_H

#include "objc_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

// Token queries return indices into the significant-token list.
int objc_token_at(const ObjcLex *lex, size_t offset);
int objc_tokens_before(const ObjcLex *lex, size_t offset);
size_t objc_line_offset(StrView source, const size_t *starts, size_t count, int line, int col);

// Results are owned by the caller. The source must match the lexer input.
Str objc_doc_above_token(StrView source, const ObjcLex *lex, int token);
Str objc_doc_after(StrView source, const ObjcLex *lex, int significant);
Str objc_token_text(StrView source, const ObjcLex *lex, int start, int end);

typedef struct ObjcFoldRange {
    int start_line, end_line;
    const char *kind;
} ObjcFoldRange;

typedef ARRAY(ObjcFoldRange) ObjcFoldRanges;

// Declaration ranges are inclusive and exclude declarations that cannot fold.
ObjcFoldRanges objc_folds(StrView source, const ObjcLex *lex, const ObjcFoldRange *declarations, size_t count);
void objc_folds_free(ObjcFoldRanges *folds);

#ifdef __cplusplus
}
#endif
#endif
