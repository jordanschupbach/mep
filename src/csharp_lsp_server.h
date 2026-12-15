#ifndef MEP_CSHARP_LSP_SERVER_H
#define MEP_CSHARP_LSP_SERVER_H

#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

int cs_lsp_run_stdio(void);
bool cs_lsp_lint_source(const char* path, StrView text, Str* output);
Str cs_lsp_path_uri(StrView path);

typedef enum {
    CS_LSP_SERVER_IGNORE,
    CS_LSP_SERVER_INITIALIZE,
    CS_LSP_SERVER_SHUTDOWN,
    CS_LSP_SERVER_SAVE,
    CS_LSP_SERVER_OPEN,
    CS_LSP_SERVER_CHANGE,
    CS_LSP_SERVER_CLOSE,
    CS_LSP_SERVER_COMPLETION,
    CS_LSP_SERVER_HOVER,
    CS_LSP_SERVER_SYMBOLS,
    CS_LSP_SERVER_FOLDS,
    CS_LSP_SERVER_DEFINITION,
    CS_LSP_SERVER_REFERENCES,
    CS_LSP_SERVER_HIGHLIGHTS,
    CS_LSP_SERVER_SIGNATURE,
    CS_LSP_SERVER_PREPARE_RENAME,
    CS_LSP_SERVER_RENAME,
    CS_LSP_SERVER_FORMAT,
    CS_LSP_SERVER_RESOLVE,
    CS_LSP_SERVER_UNSUPPORTED,
} CsLspServerMethod;

typedef struct {
    bool running;
    bool shutting_down;
    int exit_code;
} CsLspServerState;

CsLspServerMethod cs_lsp_server_route(CsLspServerState* state, StrView method, bool request);

void cs_lsp_index_workspace(StrView root, void (*add_file)(void*, StrView, StrView), void* context);

void cs_lsp_reply_capabilities(const JsonValue* id);

typedef struct {
    StrView root;
    StrView uri;
    StrView document_text;
    StrView change_text;
    StrView new_name;
    int line;
    int column;
    bool has_change;
    bool include_declaration;
} CsLspServerParams;

CsLspServerParams cs_lsp_server_params(const JsonValue* params);
void cs_lsp_reply_passthrough(const JsonValue* id, const JsonValue* params);

#ifdef __cplusplus
}
#endif
#endif
