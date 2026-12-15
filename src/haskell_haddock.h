#ifndef MEP_HASKELL_HADDOCK_H
#define MEP_HASKELL_HADDOCK_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str haskell_haddock_markdown(StrView raw);
Str haskell_haddock_code(StrView raw);
Str haskell_haddock_inline(StrView raw);
Str haskell_haddock_first_sentence(StrView raw);
/** @brief Replaces body with the comment text and returns its Haddock marker, if present. */
char haskell_haddock_marker(StrView token, Str *body);

#ifdef __cplusplus
}
#endif
#endif
