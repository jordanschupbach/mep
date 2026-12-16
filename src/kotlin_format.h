#ifndef MEP_KOTLIN_FORMAT_H
#define MEP_KOTLIN_FORMAT_H

// Formatter entry point for Kotlin buffers and the language server.
// The current implementation returns the input unchanged.

#include "base/str.h"

typedef struct KotlinFormatOptions {
    int width;
    int indent;
} KotlinFormatOptions;

typedef struct KotlinFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} KotlinFormatResult;

/** @brief Returns the formatted source and any error; free with kotlin_format_free. */
KotlinFormatResult kotlin_format(StrView source, const KotlinFormatOptions *options);
void kotlin_format_free(KotlinFormatResult *result);

#endif
