#ifndef MEP_PERL_LSP_DECLARATION_H
#define MEP_PERL_LSP_DECLARATION_H

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "perl_lsp_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

struct TSNode;

typedef enum {
    PERL_DECL_PACKAGE,
    PERL_DECL_SUB,
    PERL_DECL_CONSTANT,
} PerlDeclKind;

typedef struct {
    PerlDeclKind kind;
    Str name, container, qualified, signature, pod, comment, returns;
    StrList params, bases;
    PerlLspRange range, selection;
    int depth, parent;
    bool is_class, is_method, returns_self;
} PerlDecl;

typedef enum {
    PERL_DECL_BY_NAME,
    PERL_DECL_BY_CONTAINER,
    PERL_DECL_BY_PACKAGE,
    PERL_DECL_MAP_COUNT,
} PerlDeclMap;

typedef ARRAY(int) PerlDeclIndices;

typedef struct {
    ARRAY(PerlDecl) declarations;
    StrList uses;
    StrMap maps[PERL_DECL_MAP_COUNT];
} PerlDecls;

typedef struct {
    StrView variable, rhs;
    int line, column, list_index, scope_start, scope_end;
} PerlLspAssignment;

typedef ARRAY(PerlLspAssignment) PerlLspAssignments;

/* Assignment text borrows the source supplied at collection. */
PerlLspAssignments perl_lsp_collect_assignments(const TSTree *tree, StrView source);
void perl_lsp_assignments_free(PerlLspAssignments *assignments);
const PerlLspAssignment *perl_lsp_assignment_at(const PerlLspAssignments *assignments, StrView variable,
                                                int line, int column);

const PerlDeclIndices *perl_lsp_declaration_lookup(const PerlDecls *file, PerlDeclMap map, StrView name);
const PerlDecl *perl_lsp_declaration_at(const PerlDecls *file, PerlDeclKind kind, int line);

bool perl_lsp_package_name(StrView name);
PerlDecls perl_lsp_extract_declarations(struct TSNode root, StrView source);
void perl_lsp_declarations_free(PerlDecls *file);

#ifdef __cplusplus
}
#endif
#endif
