#ifndef MEP_CSHARP_LSP_SERVER_RESPONSES_H
#define MEP_CSHARP_LSP_SERVER_RESPONSES_H

#include "csharp_lsp_flow.h"
#include "csharp_lsp_server.h"
#include "csharp_lsp_project.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

void cs_lsp_json_range(JsonValue* value, CsLspDiagnosticRange range);
void cs_lsp_publish_diagnostics(StrView uri, JsonValue diagnostics);
void cs_lsp_index_document(struct CsLspProject* project, StrView path, const StrList* lines);
void cs_lsp_publish_document_diagnostics(StrView uri, const StrList* lines);
void cs_lsp_json_diagnostic(JsonValue* item, CsLspDiagnosticRange range, int severity, StrView code,
                            StrView message, bool unnecessary);
JsonValue cs_lsp_hover_result(const void* project, const StrList* lines, int line, int column);
JsonValue cs_lsp_definition_result(const void* project, const StrList* lines, const CsLspServerParams* params);
JsonValue cs_lsp_completion_result(const void* project, const StrList* lines, int line, int column);
JsonValue cs_lsp_signatures_result(const void* project, const StrList* lines, int line, int column);
JsonValue cs_lsp_document_symbols(const StrList* lines);
JsonValue cs_lsp_folding_ranges(const StrList* lines);
JsonValue cs_lsp_formatting(const StrList* lines);
void cs_lsp_reply_occurrences(const JsonValue* id, CsLspServerMethod method,
                               const CsLspServerParams* params, const StrList* lines);
void cs_lsp_json_location(JsonValue* item, StrView uri, CsLspDiagnosticRange range);
void cs_lsp_json_highlight(JsonValue* item, CsLspDiagnosticRange range, bool write);
void cs_lsp_json_edit(JsonValue* item, CsLspDiagnosticRange range, StrView text);
void cs_lsp_json_fold(JsonValue* item, int start_line, int end_line, StrView kind);
void cs_lsp_json_rename_target(JsonValue* item, CsLspDiagnosticRange range, StrView placeholder);
JsonValue cs_lsp_json_workspace_edit(StrView uri, JsonValue edits);
void cs_lsp_json_hover(JsonValue* item, CsLspDiagnosticRange range, StrView markdown);

typedef struct {
    StrView label;
    int kind;
    StrView insert_text;
    StrView detail;
    StrView documentation;
    StrView sort_text;
    int replace_start;
    int replace_end;
} CsLspWireCompletion;

JsonValue* cs_lsp_json_completion_items(JsonValue* result);
void cs_lsp_json_completion_item(JsonValue* item, int line, const CsLspWireCompletion* completion);

typedef struct {
    StrView name;
    StrView detail;
    int kind;
    int parent;
    int start_line;
    int end_line;
    CsLspDiagnosticRange selection;
} CsLspWireSymbol;

JsonValue cs_lsp_json_symbols(const void* context, size_t count, size_t lines,
                              CsLspWireSymbol (*symbol)(const void*, size_t),
                              size_t (*line_length)(const void*, size_t));

JsonValue* cs_lsp_json_signature_list(JsonValue* result);
JsonValue* cs_lsp_json_signature_parameters(JsonValue* signature, StrView label, StrView documentation);
void cs_lsp_json_signature_parameter(JsonValue* item, StrView label);
void cs_lsp_json_signature_active(JsonValue* result, int signature, int parameter);

#ifdef __cplusplus
}
#endif
#endif
