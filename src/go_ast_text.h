#ifndef MEP_GO_AST_TEXT_H
#define MEP_GO_AST_TEXT_H

#include "base/str.h"

/** @brief Owned C text for identifiers, literals and comments. */
typedef struct GoAstText {
    Str value_;
} GoAstText;

#endif
