#ifndef MEP_OCTAVE_FORMAT_H
#define MEP_OCTAVE_FORMAT_H

// The formatter behind gf in an Octave buffer and textDocument/formatting.
// Its token layout follows MISS_HIT's mh_style --fix.

#include "base/str.h"

typedef struct OctaveFormatOptions {
    int width /* default: 100 */;  // Reserved. Layout leaves line wrapping alone.
    int indent /* default: 4 */;
    bool add_semicolons /* default: false */;
    bool converge /* default: true */;
} OctaveFormatOptions;

typedef struct OctaveFormatResult {
    bool ok;
    Str text, error;
    int error_line;  // 1-based, or 0 without a source line
} OctaveFormatResult;

void octave_format_options_init(OctaveFormatOptions *options);
/** Writes an owned result. On failure, text contains the original input. NULL options select defaults. */
void octave_format(StrView source, const OctaveFormatOptions *options, OctaveFormatResult *result);
void octave_format_result_free(OctaveFormatResult *result);

#endif
