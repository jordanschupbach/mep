#ifndef MEP_PHP_LSP_DECL_H
#define MEP_PHP_LSP_DECL_H

#include "base/map.h"
#include "php_lsp_scan.h"



typedef enum {
    PHP_DECL_NAMESPACE, PHP_DECL_CLASS, PHP_DECL_INTERFACE, PHP_DECL_TRAIT, PHP_DECL_ENUM,
    PHP_DECL_FUNCTION, PHP_DECL_METHOD, PHP_DECL_PROPERTY, PHP_DECL_CONST, PHP_DECL_CLASS_CONST, PHP_DECL_ENUM_CASE,
} PhpDeclKind;

typedef struct {
    Str name, type, text;
    bool variadic;
} PhpDeclParam;

typedef struct {
    Str ns;
    StrMap uses, function_uses;
    int start_line, end_line;
} PhpDeclRegion;

typedef struct {
    Str name, container, qualified, signature, type, doc;
    StrList bases;
    ARRAY(PhpDeclParam) params;
    const char *visibility;
    PhpLspRange range, sel;
    PhpDeclKind kind;
    int region, depth, parent;
    bool is_static;
} PhpDecl;

typedef struct {
    ARRAY(PhpDecl) declarations;
    ARRAY(PhpDeclRegion) regions;
    StrMap by_name, by_container;
} PhpDecls;

bool php_lsp_scalar_type(StrView word);
typedef ARRAY(int) PhpDeclIndices;

void php_lsp_extract(StrView source, const PhpTokens *tokens, PhpDecls *out);
const PhpDeclIndices *php_lsp_lookup(const PhpDecls *file, bool by_container, StrView name);
const PhpDeclRegion *php_lsp_region_at(const PhpDecls *file, int line);
Str php_lsp_resolve_class(const PhpDeclRegion *region, StrView written);
StrView php_lsp_import(const PhpDeclRegion *region, StrView alias, bool function);
int php_lsp_enclosing(const PhpDecls *file, int line, unsigned kinds);
void php_lsp_decls_free(PhpDecls *file);

#endif
