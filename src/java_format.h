#ifndef MEP_JAVA_FORMAT_H
#define MEP_JAVA_FORMAT_H

// Formatter entry point for Java buffers and the language server.
// The current implementation returns the input unchanged.

#include "base/str.h"

typedef struct JavaFormatOptions {
    int width;
    int indent;
} JavaFormatOptions;

typedef struct JavaFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} JavaFormatResult;

/** @brief Returns the formatted source and any error; free with java_format_free. */
JavaFormatResult java_format(StrView source, const JavaFormatOptions *options);
void java_format_free(JavaFormatResult *result);

#endif
