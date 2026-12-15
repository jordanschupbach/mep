#ifndef MEP_CPP_LSP_DISPATCH_H
#define MEP_CPP_LSP_DISPATCH_H

#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CppLspMethod {
    CPP_LSP_INITIALIZE, CPP_LSP_CONFIGURE, CPP_LSP_OPEN, CPP_LSP_CHANGE, CPP_LSP_CLOSE,
    CPP_LSP_COMPLETION, CPP_LSP_HOVER, CPP_LSP_SYMBOLS, CPP_LSP_FOLDS, CPP_LSP_DEFINITION,
    CPP_LSP_REFERENCES, CPP_LSP_HIGHLIGHTS, CPP_LSP_PREPARE_RENAME, CPP_LSP_RENAME, CPP_LSP_SIGNATURE,
} CppLspMethod;

typedef void (*CppLspHandleMethod)(void *context, CppLspMethod method, const JsonValue *id, const JsonValue *params);

typedef struct CppLspRequest {
    StrView uri, new_name;
    int line, col;
    bool include_declaration;
} CppLspRequest;

CppLspRequest cpp_lsp_read_request(const JsonValue *params);

typedef struct CppLspSettings {
    int max_line_length;
    StrList defines, include_dirs;
} CppLspSettings;

bool cpp_lsp_read_settings(CppLspSettings *settings, const JsonValue *value);
void cpp_lsp_free_settings(CppLspSettings *settings);
JsonValue cpp_lsp_capabilities(void);

int cpp_lsp_serve(void *context, CppLspHandleMethod handle);

#ifdef __cplusplus
}
#endif
#endif
