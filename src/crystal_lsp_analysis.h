#pragma once
#include "crystal_lsp_bindings.h"
#include "crystal_parser.h"

typedef CrystalDiagRange CrRange;
typedef enum { SCOPE_File, SCOPE_Type, SCOPE_Def, SCOPE_Block, SCOPE_Proc } ScopeKind;
typedef struct {
    ScopeKind kind;
    int parent;
    CrRange range;
    StrView owner;
    StrMap vars;
    bool has_macro;
} Scope;
typedef struct {
    StrView name;
    int scope;
    CrRange def_range;
    CrystalLocalOccurrenceChain occs;
    bool is_param, is_block_param, abstract_owner;
    CrNode *declared_type, *first_value;
    int bind_kind;
} Local;
typedef struct {
    StrView kind, owner, name, signature, doc, ret, superclass;
    CrStrings includes;
    bool class_method, is_abstract;
    CrRange range, full_range;
    CrNode *node;
    int parent;
} Def;
typedef struct {
    CrRange first;
    StrView second;
} CrSite;
typedef struct {
    CrStrings lines;
    CrAst ast;
    CrNode *root;
    bool ok, repaired;
    StrView error;
    int error_line, error_col;
    ARRAY(CrSite) warnings;
    ARRAY(Scope) scopes;
    ARRAY(Local) locals;
    CrystalLocalOccurrences local_occs;
    CrystalNameOccurrences names;
    ARRAY(Def) defs;
    ARRAY(CrRange) unreachable_ranges;
    ARRAY(CrSite) shadows;
    CrNodes require_nodes;
} Analysis;
static inline CrystalBindingScope bindings(const Scope *s) {
    return (CrystalBindingScope){&s->vars, s->parent, s->kind == SCOPE_Block || s->kind == SCOPE_Proc};
}
void cr_analyze(Analysis *a, const StrList *lines);
void cr_analysis_free(Analysis *a);
StrView InferType(Analysis *a, const CrNode *n, int depth);
StrView TypeText(Arena *arena, const CrNode *n);
StrView BaseType(StrView type);
CrRange NodeRange(const Analysis *a, const CrNode *n);
int ScopeAt(const Analysis *a, int line, int col);
