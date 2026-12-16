#ifndef MEP_OCTAVE_FORMAT_ANALYZE_H
#define MEP_OCTAVE_FORMAT_ANALYZE_H

#include "octave_format_lex.h"

/** Sets layout annotations and fixes from the parsed tree. */
void octave_layout_analyze(const OctaveParseResult *parsed, OctaveLayoutLexTokens *tokens, bool add_semicolons);

#endif
