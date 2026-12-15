#ifndef MEP_C_FORMAT_VERIFY_H
#define MEP_C_FORMAT_VERIFY_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtVerifyStatus {
    CFMT_VERIFY_SAME,
    CFMT_VERIFY_DIFFERENT,
    CFMT_VERIFY_LEX_ERROR,
} CFmtVerifyStatus;

// A mismatch returns an owned diagnostic and a 1-based line when known.
CFmtVerifyStatus cfmt_verify(StrView original, StrView formatted, bool debug, Str *message, int *error_line);

#ifdef __cplusplus
}
#endif
#endif
