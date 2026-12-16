#ifndef MEP_GO_FORMAT_H
#define MEP_GO_FORMAT_H

// Go formatting for mep.format_go and the Go language server. Like gofmt
// reading stdin, it also formats declaration and statement fragments.

#include "base/str.h"

typedef struct GoFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} GoFormatResult;

/** @brief Formats source into an initialized result. Failure returns the original text. */
void go_format(StrView source, GoFormatResult *result);
/** @brief Frees the result's strings and resets it. */
void go_format_result_free(GoFormatResult *result);

#endif  // MEP_GO_FORMAT_H
