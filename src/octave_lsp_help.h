#ifndef MEP_OCTAVE_LSP_HELP_H
#define MEP_OCTAVE_LSP_HELP_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Extracts and renders a function's documentation. The returned string is owned. */
void octave_lsp_function_help(const StrView *lines, size_t count, int function_line, bool first_in_file, Str *out);
/** Extracts and renders a script's leading documentation. The returned string is owned. */
void octave_lsp_script_help(const StrView *lines, size_t count, Str *out);

#ifdef __cplusplus
}
#endif
#endif
