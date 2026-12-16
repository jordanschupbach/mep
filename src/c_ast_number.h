#ifndef MEP_C_AST_NUMBER_H
#define MEP_C_AST_NUMBER_H

#include "base/str.h"

// Returns an owned diagnostic message for an invalid preprocessing number.
Str c_ast_number_error(StrView text);

#endif
