#ifndef MEP_C_LSP_SERVER_RESPONSES_H
#define MEP_C_LSP_SERVER_RESPONSES_H

#include "json.h"
#include "c_ast_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspWireSpan {
    int line, start, end;
} CLspWireSpan;

void c_lsp_wire_publish(StrView uri, JsonValue diagnostics);
void c_lsp_wire_publish_diagnostics(const StrList *document, StrView uri, int max_line_length);
JsonValue c_lsp_wire_hover(const StrList *document, CPos cursor);
JsonValue c_lsp_wire_folds(const StrList *document);
JsonValue c_lsp_wire_definition(const StrList *document, StrView uri, CPos cursor);
JsonValue c_lsp_wire_location(StrView uri, CLspWireSpan span);
JsonValue c_lsp_wire_range(CLspWireSpan span);
void c_lsp_wire_edit(JsonValue *array, CLspWireSpan span, StrView text);
JsonValue c_lsp_wire_workspace_edit(StrView uri, JsonValue edits);

typedef enum CLspReferenceMethod {
    C_LSP_REFERENCES, C_LSP_HIGHLIGHTS, C_LSP_PREPARE_RENAME, C_LSP_RENAME,
} CLspReferenceMethod;

void c_lsp_wire_reference_query(const StrList *document, const JsonValue *id, StrView uri, CPos position,
                                CLspReferenceMethod method, bool include_declaration, StrView new_name);

JsonValue c_lsp_wire_formatting(const StrList *document);
JsonValue c_lsp_wire_complete(const StrList *document, StrView uri, CPos cursor);
typedef struct CLspWireSymbol {
    StrView name, detail;
    int kind, start, end, parent;
    CLspWireSpan selection;
} CLspWireSymbol;

JsonValue c_lsp_wire_document_symbols(const StrList *document);
JsonValue c_lsp_wire_symbols(const StrList *document, const CLspWireSymbol *symbols, size_t count);
JsonValue c_lsp_wire_signature_help(const StrList *document, CPos cursor);

#ifdef __cplusplus
}
#endif

#endif
