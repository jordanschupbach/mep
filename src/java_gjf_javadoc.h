#ifndef MEP_JAVA_GJF_JAVADOC_H
#define MEP_JAVA_GJF_JAVADOC_H

// Copyright 2016 Google Inc., Apache License 2.0, ported from google-java-format 1.36.1
// (core/src/main/java/com/google/googlejavaformat/java/javadoc/).
//
// GJF's javadoc formatter: re-wraps and re-tags a `/** ... */` comment the way
// JavadocFormatter.formatJavadoc does, byte for byte. Part of javafmt's GJF port.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Formats a classic Javadoc comment, or returns the original on malformed input.
 *  The result is owned and indentation uses UTF-16 columns. */
Str java_gjf_format_javadoc(StrView input, int block_indent);

#ifdef __cplusplus
}
#endif

#endif
