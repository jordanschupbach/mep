#ifndef MEP_OCTAVE_LSP_SYNTAX_H
#define MEP_OCTAVE_LSP_SYNTAX_H

#include "octave_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspSyntax {
    Str text, repaired_text;
    ARRAY(int) line_start;
    OctaveParseResult original, repaired;
    bool has_repair;
} OctaveLspSyntax;

/** Builds diagnostics on the original and tries to recover a tree for language features. */
void octave_lsp_syntax_build(const StrView *lines, size_t count, StrView path, OctaveLspSyntax *syntax);
void octave_lsp_syntax_free(OctaveLspSyntax *syntax);
StrView octave_lsp_basename(StrView path);
void octave_lsp_uri_to_path(StrView uri, Str *path);
void octave_lsp_octave_check(StrView source, StrView path, Str *message);

#ifdef __cplusplus
}
#endif
#endif
