#ifndef MEP_PHP_LSP_TYPE_H
#define MEP_PHP_LSP_TYPE_H

#include "php_lsp_workspace.h"

#ifdef __cplusplus
extern "C" {
#endif

Str php_lsp_class_of_type(StrView type, const PhpDeclRegion *region, StrView self, bool *is_list);
Str php_lsp_member_type(const PhpDecl *decl, const PhpDeclRegion *region, bool *is_list);

void php_lsp_index_lines(const PhpTokens *tokens, size_t *starts, size_t count);
int php_lsp_token_at(const PhpTokens *tokens, const size_t *starts, size_t count, int line, int column, bool *inside);
int php_lsp_previous_token(const PhpTokens *tokens, int i);
int php_lsp_next_token(const PhpTokens *tokens, int i);
int php_lsp_match_open(const PhpTokens *tokens, int close);
int php_lsp_match_close(const PhpTokens *tokens, int open);
int php_lsp_expression_end(const PhpTokens *tokens, int start);
int php_lsp_chain_start(const PhpTokens *tokens, int end);

typedef struct {
    const PhpTokens *tokens;
    const size_t *line_starts;
    size_t line_count;
    const PhpIndexedFile *document;
    const PhpIndexedFile *const *files;
    size_t file_count;
    const PhpDeclRegion *region;
    StrView self;
} PhpTypeContext;

typedef struct {
    Str cls;
    bool list;
} PhpType;

int php_lsp_scope_start(const PhpTypeContext *ctx, int token);
PhpType php_lsp_expression_type(const PhpTypeContext *ctx, int start, int end);
PhpType php_lsp_variable_type(const PhpTypeContext *ctx, int at, StrView name);

#ifdef __cplusplus
}
#endif
#endif
