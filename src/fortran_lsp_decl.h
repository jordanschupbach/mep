#ifndef MEP_FORTRAN_LSP_DECL_H
#define MEP_FORTRAN_LSP_DECL_H

#include "fortran_parse_expr.h"
#include "fortran_stmt_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FortranSymbolKind {
    FORTRAN_SYMBOL_VARIABLE, FORTRAN_SYMBOL_PARAMETER, FORTRAN_SYMBOL_DUMMY, FORTRAN_SYMBOL_RESULT,
    FORTRAN_SYMBOL_FUNCTION, FORTRAN_SYMBOL_SUBROUTINE, FORTRAN_SYMBOL_MODULE, FORTRAN_SYMBOL_TYPE,
    FORTRAN_SYMBOL_INTERFACE, FORTRAN_SYMBOL_NAMELIST, FORTRAN_SYMBOL_COMMON, FORTRAN_SYMBOL_USE,
    FORTRAN_SYMBOL_ASSOCIATE, FORTRAN_SYMBOL_COMPONENT, FORTRAN_SYMBOL_BINDING, FORTRAN_SYMBOL_PROGRAM,
    FORTRAN_SYMBOL_ENTRY
} FortranSymbolKind;

typedef struct FortranDeclaredSymbol {
    FortranSymbolKind kind;
    uint32_t attrs;
    int stmt, decl_line, decl_end;
    bool array, declared, in_common;
} FortranDeclaredSymbol;

typedef struct FortranUsePolicy {
    bool opaque, search_external;
} FortranUsePolicy;

typedef struct FortranDeclarationSite {
    StrView spelling;
    FortranSourcePos start;
    int end_col, stmt;
    FortranSymbolKind kind;
    bool placeholder;
} FortranDeclarationSite;

bool fortran_declaration_replaces(bool existing_placeholder, bool incoming_placeholder);
FortranDeclarationSite fortran_declaration_site(StrView name, StrView spelling, FortranSymbolKind kind,
                                                 FortranSourcePos start, FortranSourcePos end,
                                                 int stmt, bool placeholder);
int fortran_declaration_end(FortranSourcePos start, FortranSourcePos end, StrView name);
FortranSymbolKind fortran_unit_symbol_kind(FortranStmtKind kind);
FortranSymbolKind fortran_entity_symbol_kind(FortranStmtKind stmt, StrView type, uint32_t attrs);
FortranSymbolKind fortran_component_symbol_kind(FortranStmtKind stmt, StrView type, bool after_contains);
void fortran_declare_typed(FortranDeclaredSymbol *symbol, FortranSymbolKind kind, uint32_t attrs, bool array,
                           int stmt, FortranSourcePos start, FortranSourcePos end, StrView name);
void fortran_declare_attribute(FortranDeclaredSymbol *symbol, FortranStmtKind stmt, StrView word, bool array);
FortranUsePolicy fortran_declare_use(StrView module, bool known, bool only, bool explicit_intrinsic);

typedef struct FortranBindingDetails {
    StrView pass, target;
    bool deferred;
} FortranBindingDetails;

FortranBindingDetails fortran_binding_details(FortranExprTokens tokens, size_t start,
                                              FortranSourcePos pos, StrView name);

typedef struct FortranSpecialEntity {
    StrView name, spelling;
    FortranSourcePos pos, end;
    bool array;
} FortranSpecialEntity;

typedef struct FortranSpecialDeclaration {
    FortranStmtKind kind, enclosing;
    int scope, parent;
    size_t first, entity_count, ref_count;
    StrView name, spelling, group;
    FortranSourcePos name_pos, name_end;
    FortranExprTokens tokens;
} FortranSpecialDeclaration;

typedef struct FortranSpecialSink {
    void *ctx;
    FortranSpecialEntity (*entity)(void *ctx, size_t index);
    StrView (*reference)(void *ctx, size_t index);
    int (*add)(void *ctx, int scope, const FortranSpecialEntity *entity, FortranSymbolKind kind, bool placeholder);
    void (*attribute)(void *ctx, int symbol, FortranStmtKind stmt, StrView word, bool array);
    void (*visibility)(void *ctx, int scope, bool private_by_default);
    void (*parameter)(void *ctx, int symbol, bool enumerator);
    void (*statement_function)(void *ctx, int symbol);
    void (*dummy)(void *ctx, int symbol, StrView name);
    void (*equivalence)(void *ctx, int scope, StrView name);
} FortranSpecialSink;

/* Returns false for statements handled by the program-unit and type passes. */
bool fortran_declare_special(const FortranSpecialDeclaration *stmt, const FortranSpecialSink *sink);

typedef struct FortranUnitDeclaration {
    FortranStmtKind kind;
    int index, scope, parent, construct_open, construct_parent;
    bool interface_body;
    FortranSpecialEntity name;
    StrView type, prefix, result;
    size_t dummy_count, entity_count;
} FortranUnitDeclaration;

typedef struct FortranUnitDeclarationSink {
    void *ctx;
    int (*scope_of)(void *ctx, int construct);
    int (*parent_of)(void *ctx, int construct);
    FortranStmtKind (*construct_kind)(void *ctx, int construct);
    FortranSpecialEntity (*dummy)(void *ctx, size_t index);
    FortranSpecialEntity (*entity)(void *ctx, size_t index);
    int (*add)(void *ctx, int scope, const FortranSpecialEntity *entity, FortranSymbolKind kind);
    void (*procedure)(void *ctx, int symbol, int scope, StrView type, StrView prefix, StrView result,
                      bool has_result, bool module_procedure);
    void (*add_dummy)(void *ctx, int procedure, StrView spelling);
    void (*specific)(void *ctx, int host, int construct, StrView name);
    void (*formal)(void *ctx, int symbol, int stmt, bool result, StrView type);
} FortranUnitDeclarationSink;

bool fortran_declare_unit(const FortranUnitDeclaration *unit, const FortranUnitDeclarationSink *sink);

typedef struct FortranTypeDeclaration {
    FortranStmtKind kind, enclosing;
    int stmt, scope, construct;
    FortranSpecialEntity name;
    StrView owner;
    bool abstract, generic_spec;
    size_t entity_count, ref_count;
} FortranTypeDeclaration;

typedef struct FortranTypeDeclarationSink {
    void *ctx;
    int (*add)(void *ctx, const FortranSpecialEntity *name, FortranSymbolKind kind);
    int (*lookup)(void *ctx, StrView name);
    FortranSymbolKind (*kind)(void *ctx, int symbol);
    FortranRefContext (*reference)(void *ctx, size_t index, StrView *name);
    StrView (*entity)(void *ctx, size_t index);
    StrView (*line)(void *ctx, int row);
    void (*type)(void *ctx, int symbol, const FortranSpecialEntity *name, int stmt, bool constructor,
                 StrView extends, bool abstract);
    void (*constructor)(void *ctx, int symbol);
    void (*specific)(void *ctx, int scope, int construct, StrView name);
    int (*binding)(void *ctx, int owner, const FortranSpecialEntity *name, int stmt);
    void (*binding_specific)(void *ctx, int binding, StrView name);
} FortranTypeDeclarationSink;

bool fortran_declare_type(const FortranTypeDeclaration *stmt, const FortranTypeDeclarationSink *sink);

typedef struct FortranTypedDeclaration {
    FortranStmtKind kind, enclosing;
    int stmt, scope, construct, contains;
    StrView type, owner;
    uint32_t attrs;
    size_t first, count;
    FortranExprTokens tokens;
} FortranTypedDeclaration;

typedef struct FortranTypedSink {
    void *ctx;
    FortranSpecialEntity (*entity)(void *ctx, size_t index);
    int (*owner)(void *ctx, StrView name);
    void (*specific)(void *ctx, int scope, int construct, StrView name);
    int (*add)(void *ctx, int scope, const FortranSpecialEntity *entity, FortranSymbolKind kind, bool placeholder);
    FortranDeclaredSymbol (*state)(void *ctx, int symbol);
    void (*update)(void *ctx, int symbol, const FortranDeclaredSymbol *state, StrView type);
    void (*component)(void *ctx, int owner, const FortranSpecialEntity *entity, FortranSymbolKind kind,
                      StrView type, uint32_t attrs, int stmt, FortranBindingDetails binding);
} FortranTypedSink;

void fortran_declare_entities(const FortranTypedDeclaration *stmt, const FortranTypedSink *sink);

typedef struct FortranSymbolLists {
    StrList dummies, specifics;
} FortranSymbolLists;

void fortran_symbol_lists_free(FortranSymbolLists *lists);
void fortran_symbol_dummy(FortranSymbolLists *lists, StrView name);
void fortran_symbol_specific(FortranSymbolLists *lists, StrView name, bool unique);

#ifdef __cplusplus
}
#endif
#endif
