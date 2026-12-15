#ifndef MEP_HASKELL_LSP_LAYOUT_H
#define MEP_HASKELL_LSP_LAYOUT_H

#include "haskell_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(size_t) HaskellCodeTokens;

typedef struct HaskellCodeRange {
    size_t start, end;
} HaskellCodeRange;

typedef ARRAY(HaskellCodeRange) HaskellCodeRanges;

typedef struct HaskellTypePart {
    Str text, doc;
} HaskellTypePart;

typedef ARRAY(HaskellTypePart) HaskellTypeParts;

HaskellCodeTokens haskell_code_tokens(const HaskellTokens *tokens);
void haskell_code_tokens_free(HaskellCodeTokens *code);
HaskellCodeRanges haskell_layout_chunks(const HaskellTokens *tokens, const HaskellCodeTokens *code);
void haskell_code_ranges_free(HaskellCodeRanges *ranges);
size_t haskell_code_skip(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end);
size_t haskell_token_lower_bound(const HaskellTokens *tokens, int line, int col);
Str haskell_code_join(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end);
Str haskell_code_pre_doc(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t index);
Str haskell_code_post_doc(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t index);
/** @brief Splits a type into arguments followed by its result, with Haddock comments attached. */
HaskellTypeParts haskell_split_type(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end);
void haskell_type_parts_free(HaskellTypeParts *parts);

#ifdef __cplusplus
}
#endif
#endif
