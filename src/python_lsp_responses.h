#ifndef MEP_PYTHON_LSP_RESPONSES_H
#define MEP_PYTHON_LSP_RESPONSES_H

#include "json.h"
#include "python_lsp.h"

#ifdef __cplusplus
extern "C" {
#endif

JsonValue python_wire_range(int line, int start, int end);
JsonValue python_wire_diagnostics(StrView uri, const PythonTreeDiagnostics *diagnostics);
JsonValue python_wire_completion(int line, const PythonCompletions *items);
JsonValue python_wire_hover(const PythonHover *hover);
JsonValue python_wire_symbols(PythonLspSource source, const PythonSymbols *symbols);
JsonValue python_wire_folds(const PythonFolds *folds);
JsonValue python_wire_signature(const PythonSignature *signature);
JsonValue python_wire_semantic(const PythonSemanticData *data);
JsonValue python_wire_references(StrView uri, const PythonReferences *refs, bool include_declaration);
JsonValue python_wire_highlights(const PythonReferences *refs);

#ifdef __cplusplus
}
#endif
#endif
