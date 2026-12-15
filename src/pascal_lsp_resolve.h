#ifndef MEP_PASCAL_LSP_RESOLVE_H
#define MEP_PASCAL_LSP_RESOLVE_H

#include "pascal_lsp_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PascalResolveFile {
    const PascalDeclarations *declarations;
    const PascalDeclIndex *index;
    StrView unit;
    bool builtin;
} PascalResolveFile;

typedef struct PascalResolveFiles {
    const PascalResolveFile *const *items;
    size_t len;
} PascalResolveFiles;

typedef struct PascalResolveRef {
    const PascalResolveFile *file;
    int index;
} PascalResolveRef;

typedef ARRAY(PascalResolveRef) PascalResolveRefs;

PascalResolveRef pascal_resolve_type(PascalResolveFiles files, StrView name);
StrView pascal_resolve_expand_type(PascalResolveFiles files, StrView type);
Str pascal_resolve_element_type(PascalResolveFiles files, StrView type);
PascalResolveRefs pascal_resolve_members(PascalResolveFiles files, StrView key);
PascalResolveRefs pascal_resolve_unit_members(const PascalResolveFile *file);

typedef struct PascalResolveContext {
    PascalResolveFiles files;
    const PascalResolveFile *document;
    const PascalTokens *tokens;
    const PascalTokenIndices *code;
    const PascalLocals *locals;
    const PascalRoutineFrames *frames;
} PascalResolveContext;

typedef struct PascalResolvedName {
    const PascalLocal *local;
    PascalResolveRefs declarations;
    StrView type;
    bool self;
} PascalResolvedName;

typedef struct PascalExpressionType {
    Str name;
    const PascalResolveFile *unit;
    bool meta;
} PascalExpressionType;

PascalResolvedName pascal_resolve_name(const PascalResolveContext *ctx, int position);
PascalResolveRefs pascal_resolve_declarations_at(const PascalResolveContext *ctx, int position);
PascalExpressionType pascal_resolve_expression(const PascalResolveContext *ctx, int position);
bool pascal_resolve_accepts_arity(const PascalDeclaration *decl, int count);
const char *const *pascal_resolve_builtin_types(size_t *count);

typedef struct PascalNavigationLocation {
    const PascalResolveFile *file;
    PascalLspRange range;
} PascalNavigationLocation;

typedef ARRAY(PascalNavigationLocation) PascalNavigationLocations;

typedef struct PascalNavigationReference {
    PascalLspRange range;
    bool is_definition;
} PascalNavigationReference;

typedef ARRAY(PascalNavigationReference) PascalNavigationReferences;

PascalResolvedName pascal_resolve_at(const PascalResolveContext *ctx, int position);
PascalNavigationLocations pascal_resolve_definition(const PascalResolveContext *ctx, int position);
PascalNavigationReferences pascal_resolve_references(const PascalResolveContext *ctx, int position);
bool pascal_resolve_prepare_rename(const PascalResolveContext *ctx, int position, PascalLspRange *range,
                                   StrView *placeholder);

typedef struct PascalNativeCompletion {
    StrView label, detail;
    Str documentation;
    PascalCompletionKind kind;
} PascalNativeCompletion;

typedef ARRAY(PascalNativeCompletion) PascalNativeCompletions;

PascalNativeCompletions pascal_resolve_completions(const PascalResolveContext *ctx,
                                                  PascalCompletionCursor cursor, int receiver);
void pascal_resolve_completions_free(PascalNativeCompletions *items);

typedef struct PascalNativeHover {
    Str text;
    PascalLspRange range;
    bool found;
} PascalNativeHover;

typedef struct PascalNativeSignature {
    Str label, documentation;
    StrList params;
    int active_param;
    bool found;
} PascalNativeSignature;

Str pascal_resolve_decl_markdown(const PascalDeclaration *decl);
void pascal_resolve_hover(const PascalResolveContext *ctx, int position, PascalNativeHover *result);
PascalNativeSignature pascal_resolve_signature(const PascalResolveContext *ctx, PascalCallSite call);
void pascal_resolve_signature_free(PascalNativeSignature *signature);

typedef struct PascalNativeOutlineRow {
    const char *kind;
    Str name, qualified, summary;
    StrView signature;
    int line, depth;
} PascalNativeOutlineRow;

typedef ARRAY(PascalNativeOutlineRow) PascalNativeOutline;

typedef struct PascalNativeSymbol {
    Str name;
    StrView detail;
    PascalSymbolKind kind;
    PascalLspRange range, selection;
    int parent;
} PascalNativeSymbol;

typedef ARRAY(PascalNativeSymbol) PascalNativeSymbols;

Str pascal_resolve_documentation(PascalResolveFiles files, const PascalResolveFile *document,
                                  const PascalLocals *locals, StrView name);
PascalNativeOutline pascal_resolve_outline(const PascalResolveFile *file);
void pascal_resolve_outline_free(PascalNativeOutline *outline);
PascalNativeSymbols pascal_resolve_symbols(const PascalResolveFile *file, const StrView *lines, size_t count);
void pascal_resolve_symbols_free(PascalNativeSymbols *symbols);

#ifdef __cplusplus
}
#endif
#endif
