#ifndef MEP_PHP_LSP_SCAN_H
#define MEP_PHP_LSP_SCAN_H

#include "php_lsp_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

bool php_lsp_significant(const PhpToken *token);
size_t php_lsp_next_significant(const PhpTokens *tokens, size_t i);
size_t php_lsp_skip_group(const PhpTokens *tokens, size_t i);
size_t php_lsp_skip_statement(const PhpTokens *tokens, size_t i);
Str php_lsp_collapse(StrView source);
Str php_lsp_signature_slice(const PhpTokens *tokens, StrView source, size_t from, size_t end);
StrView php_lsp_doc_before(const PhpTokens *tokens, size_t i);
size_t php_lsp_type_after(const PhpTokens *tokens, size_t i, Str *type);

typedef struct {
    StrView name;
    Str type, text;
    size_t name_token;
    bool variadic, promoted;
} PhpScannedParam;
typedef ARRAY(PhpScannedParam) PhpScannedParams;
size_t php_lsp_scan_params(const PhpTokens *tokens, StrView source, size_t open, PhpScannedParams *out);
void php_lsp_scanned_params_free(PhpScannedParams *params);

typedef void (*PhpImportVisitor)(void *context, StrView alias, StrView name, bool function);
size_t php_lsp_scan_imports(const PhpTokens *tokens, size_t start, PhpImportVisitor visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
