#ifndef MEP_PHP_LSP_DECL_H
#define MEP_PHP_LSP_DECL_H

#include "base/map.h"
#include "php_lsp_scan.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define PHP_DECL_FIELD(cxx, c) cxx
extern "C" {
#else
#define PHP_DECL_FIELD(cxx, c) c
#endif

typedef enum {
    PHP_DECL_NAMESPACE, PHP_DECL_CLASS, PHP_DECL_INTERFACE, PHP_DECL_TRAIT, PHP_DECL_ENUM,
    PHP_DECL_FUNCTION, PHP_DECL_METHOD, PHP_DECL_PROPERTY, PHP_DECL_CONST, PHP_DECL_CLASS_CONST, PHP_DECL_ENUM_CASE,
} PhpDeclKind;

typedef struct {
    PHP_DECL_FIELD(mep_cxx::StrField, Str) name, type, text;
    bool variadic;
} PhpDeclParam;

typedef struct {
    PHP_DECL_FIELD(mep_cxx::StrField, Str) ns;
    StrMap uses, function_uses;
    int start_line, end_line;
} PhpDeclRegion;

typedef struct {
    PHP_DECL_FIELD(mep_cxx::StrField, Str) name, container, qualified, signature, type, doc;
    PHP_DECL_FIELD(mep_cxx::StrListField, StrList) bases;
    PHP_DECL_FIELD(mep_cxx::ListField<PhpDeclParam>, ARRAY(PhpDeclParam)) params;
    const char *visibility;
    PhpLspRange range, sel;
    PhpDeclKind kind;
    int region, depth, parent;
    bool is_static;
} PhpDecl;

typedef struct {
    PHP_DECL_FIELD(mep_cxx::ListField<PhpDecl>, ARRAY(PhpDecl)) declarations;
    PHP_DECL_FIELD(mep_cxx::ListField<PhpDeclRegion>, ARRAY(PhpDeclRegion)) regions;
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

#ifdef __cplusplus
}
#endif
#undef PHP_DECL_FIELD
#endif
