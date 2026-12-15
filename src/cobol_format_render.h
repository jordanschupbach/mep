#ifndef MEP_COBOL_FORMAT_RENDER_H
#define MEP_COBOL_FORMAT_RENDER_H

#include "cobol_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Reindents a code line and optionally aligns its PICTURE clause.
 * Pass -1 for both clause offsets to leave its spacing alone. The caller owns
 * the result, which is a copy of the original line if the code does not fit.
 */
Str cobol_fmt_render_line(StrView line, CobolSourceFormat format, int first, int column,
                          int name_end, int picture_start);

#ifdef __cplusplus
}
#endif
#endif
