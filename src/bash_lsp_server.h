#ifndef MEP_BASH_LSP_SERVER_H
#define MEP_BASH_LSP_SERVER_H

#include "json.h"
#include "bash_lsp.h"

typedef enum BashServerRequest {
    BASH_SERVER_COMPLETION,
    BASH_SERVER_HOVER,
    BASH_SERVER_SYMBOLS,
    BASH_SERVER_FOLDS,
    BASH_SERVER_DEFINITION,
    BASH_SERVER_REFERENCES,
    BASH_SERVER_HIGHLIGHTS,
    BASH_SERVER_SIGNATURE,
    BASH_SERVER_PREPARE_RENAME,
    BASH_SERVER_RENAME,
    BASH_SERVER_FORMATTING,
} BashServerRequest;

void bash_server_analyze(BashPath *path, BashServerRequest request, const StrList *lines, const JsonValue *params,
                         JsonValue *result, Str *error);
void bash_server_diagnostics(const StrList *lines, JsonValue *result);
bool bash_server_print_lint(const char *path, const StrList *lines);

#endif
