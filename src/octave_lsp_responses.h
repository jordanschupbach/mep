#ifndef MEP_OCTAVE_LSP_RESPONSES_H
#define MEP_OCTAVE_LSP_RESPONSES_H

#include "json.h"
#include "octave_lsp_document.h"

typedef enum OctaveLspRequest {
    OCTAVE_REQUEST_COMPLETION, OCTAVE_REQUEST_HOVER, OCTAVE_REQUEST_SYMBOLS, OCTAVE_REQUEST_FOLDS,
    OCTAVE_REQUEST_DEFINITION, OCTAVE_REQUEST_REFERENCES, OCTAVE_REQUEST_HIGHLIGHTS, OCTAVE_REQUEST_SIGNATURE,
    OCTAVE_REQUEST_PREPARE_RENAME, OCTAVE_REQUEST_RENAME, OCTAVE_REQUEST_FORMAT
} OctaveLspRequest;

typedef struct OctaveLspQuery {
    OctaveLspRequest request;
    StrView uri, new_name;
    int line, col;
    bool include_declaration;
} OctaveLspQuery;

JsonValue octave_lsp_diagnostics_json(const OctaveLspNativeDocument *doc);
JsonValue octave_lsp_query_json(const OctaveLspNativeDocument *doc, const OctaveLspQuery *query, Str *error);
#endif
