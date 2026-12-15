#ifndef MEP_CRYSTAL_LSP_SERVER_ENTRY_H
#define MEP_CRYSTAL_LSP_SERVER_ENTRY_H

#include "json.h"
#include "crystal_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif


typedef void (*CrystalLspIndexFile)(void* context, StrView path, StrView text);
void crystal_lsp_index_workspace(StrView root, CrystalLspIndexFile index_file, void* context);

typedef enum {
    CRYSTAL_METHOD_INITIALIZE,
    CRYSTAL_METHOD_SHUTDOWN,
    CRYSTAL_METHOD_EXIT,
    CRYSTAL_METHOD_IGNORE,
    CRYSTAL_METHOD_SAVE,
    CRYSTAL_METHOD_OPEN,
    CRYSTAL_METHOD_CHANGE,
    CRYSTAL_METHOD_CLOSE,
    CRYSTAL_METHOD_COMPLETION,
    CRYSTAL_METHOD_HOVER,
    CRYSTAL_METHOD_SYMBOLS,
    CRYSTAL_METHOD_FOLDS,
    CRYSTAL_METHOD_DEFINITION,
    CRYSTAL_METHOD_REFERENCES,
    CRYSTAL_METHOD_HIGHLIGHTS,
    CRYSTAL_METHOD_SIGNATURE,
    CRYSTAL_METHOD_PREPARE_RENAME,
    CRYSTAL_METHOD_RENAME,
    CRYSTAL_METHOD_FORMATTING,
    CRYSTAL_METHOD_RESOLVE,
    CRYSTAL_METHOD_UNKNOWN
} CrystalLspMethod;
typedef struct {
    bool running;
    bool shutting_down;
    int exit_code;
} CrystalLspSession;

CrystalLspMethod crystal_lsp_route(CrystalLspSession* session, StrView method, bool is_request);
JsonValue crystal_lsp_capabilities(void);

JsonValue crystal_lsp_range(CrystalDiagRange range);
JsonValue crystal_lsp_location(StrView uri, StrView path, CrystalDiagRange range);
void crystal_lsp_reference(JsonValue* out, StrView uri, CrystalDiagRange range, bool definition, bool include_definition);
void crystal_lsp_highlight(JsonValue* out, CrystalDiagRange range, bool write);
void crystal_lsp_text_edit(JsonValue* out, CrystalDiagRange range, StrView replacement);
JsonValue crystal_lsp_workspace_edit(StrView uri, JsonValue edits);
void crystal_lsp_diagnostic_json(JsonValue* out, CrystalDiagnostic diagnostic);
void crystal_lsp_publish(StrView uri, JsonValue diagnostics);

typedef struct {
    StrView label, insertion, detail, documentation, sort_text;
    int kind, start, end;
} CrystalWireCompletion;
void crystal_lsp_completion(JsonValue* out, CrystalWireCompletion item, int line);
JsonValue crystal_lsp_completion_list(JsonValue items);
JsonValue crystal_lsp_hover(StrView markdown, CrystalDiagRange range);
typedef struct {
    StrView name, detail;
    int kind, parent;
    CrystalDiagRange range, selection;
} CrystalWireSymbol;
typedef size_t (*CrystalLspLineWidth)(const void* context, size_t line);
JsonValue crystal_lsp_symbols(const CrystalWireSymbol* symbols, size_t count, size_t line_count,
                               CrystalLspLineWidth line_width, const void* context);
void crystal_lsp_fold(JsonValue* out, int start, int end, StrView kind);
JsonValue crystal_lsp_rename_target(CrystalDiagRange range, StrView placeholder);
void crystal_lsp_parameter(JsonValue* out, StrView label);
JsonValue crystal_lsp_signature_help(JsonValue signatures, int active, int parameter);

typedef struct {
    StrView uri, new_name;
    int line, column;
    bool include_declaration;
} CrystalLspRequest;

#ifdef __cplusplus
}
#endif

#endif
