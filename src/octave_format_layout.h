#ifndef MEP_OCTAVE_FORMAT_LAYOUT_H
#define MEP_OCTAVE_FORMAT_LAYOUT_H

#include "octave_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

bool octave_format_layout(StrView source, const OctaveParseResult *parsed, bool add_semicolons, int tab,
                          Str *text, Str *error);

#ifdef __cplusplus
}
#endif
#endif
