#ifndef MEP_PHP_LSP_NAVIGATION_H
#define MEP_PHP_LSP_NAVIGATION_H

#include "php_lsp_type.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    PhpLspRange range;
    bool is_definition;
} PhpReference;
typedef ARRAY(PhpReference) PhpReferences;

typedef struct {
    Str label, documentation;
    StrList params;
    int active_param;
} PhpSignature;

typedef struct {
    StrView path;
    PhpLspRange range;
} PhpDefinition;

typedef struct {
    const char *kind;
    Str name, summary;
    StrView qualified, signature;
    int line, depth;
} PhpOutline;

typedef struct {
    Str name, detail;
    int kind;
    PhpLspRange range, selection;
    int parent;
} PhpSymbol;

typedef struct {
    Str label, detail, documentation;
    int kind, replace_start, replace_end;
} PhpCompletion;
typedef ARRAY(PhpCompletion) PhpCompletions;

PhpCompletions php_lsp_complete(PhpTypeContext ctx, StrView text, int line, int column);
void php_lsp_completions_free(PhpCompletions *items);

PhpOutline php_lsp_outline_row(const PhpDecl *decl);
void php_lsp_symbol(const PhpDecl *decl, PhpSymbol *out);

Str php_lsp_documentation(const PhpIndexedFile *const *files, size_t count, StrView query);
Str php_lsp_decl_markdown(const PhpDecl *decl);
Str php_lsp_hover(PhpTypeContext ctx, int line, int column, PhpLspRange *range);
size_t php_lsp_definitions(PhpTypeContext ctx, int line, int column, PhpDefinition *out, size_t capacity);

PhpSignature php_lsp_signature(const PhpTypeContext *ctx, int line, int column);
void php_lsp_signature_free(PhpSignature *signature);

PhpDeclRefs php_lsp_resolve_token(const PhpTypeContext *ctx, int token);
bool php_lsp_local_definition(const PhpTypeContext *ctx, int token, PhpLspRange *range);
PhpReferences php_lsp_references(const PhpTypeContext *ctx, int token);
void php_lsp_references_free(PhpReferences *refs);
StrView php_lsp_prepare_rename(const PhpTokens *tokens, int token, PhpLspRange *range);
PhpTextEdits php_lsp_rename(const PhpTypeContext *ctx, int token, StrView new_name, Str *error);

#ifdef __cplusplus
}
#endif
#endif
