#ifndef MEP_OCTAVE_LSP_DOCUMENT_H
#define MEP_OCTAVE_LSP_DOCUMENT_H

#include "octave_lsp_diagnostics.h"
#include "octave_lsp_outline.h"
#include "octave_lsp_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspNativeDocument {
    Str path;
    StrList lines;
    StrView *line_views;
    OctaveLspSyntax syntax;
    OctaveLspScopes analysis;
} OctaveLspNativeDocument;

void octave_lsp_document_build(const StrView *lines, size_t count, StrView path, OctaveLspNativeDocument *doc);
void octave_lsp_document_build_text(StrView text, StrView path, OctaveLspNativeDocument *doc);
void octave_lsp_document_diagnostics(const OctaveLspNativeDocument *doc, OctaveLspDiagnosticsList *out);
void octave_lsp_document_free(OctaveLspNativeDocument *doc);
const OctaveParseResult *octave_lsp_document_tree(const OctaveLspNativeDocument *doc);
void octave_lsp_document_outline_input(const OctaveLspNativeDocument *doc, OctaveLspOutlineInput *input);

#ifdef __cplusplus
}
#endif
#endif
