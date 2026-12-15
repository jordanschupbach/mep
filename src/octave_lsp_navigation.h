#ifndef MEP_OCTAVE_LSP_NAVIGATION_H
#define MEP_OCTAVE_LSP_NAVIGATION_H

#include "octave_lsp_ranges.h"
#include "octave_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspNativeReference {
    OctaveLspRange range;
    bool is_definition;
} OctaveLspNativeReference;

typedef struct OctaveLspNameMatch {
    ARRAY(OctaveLspNativeReference) references;
    OctaveLspRange selected, definition;
    StrView placeholder;  // Borrows the selected token's text.
    bool has_definition;
} OctaveLspNameMatch;

void octave_lsp_name_range(const OctaveLexToken *token, OctaveLspRange *range);
bool octave_lsp_is_identifier(StrView name);
/** Finds local matches at the position. Free the references array after use. */
void octave_lsp_match_name(const OctaveTokenBuffer *tokens, const OctaveLspScopes *analysis,
                           int line, int col, OctaveLspNameMatch *match);
bool octave_lsp_match_rename(const OctaveTokenBuffer *tokens, const OctaveLspScopes *analysis,
                             int line, int col, bool syntax_ok, StrView name, OctaveLspNameMatch *match, Str *error);

#ifdef __cplusplus
}
#endif
#endif
