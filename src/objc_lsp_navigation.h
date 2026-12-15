#ifndef MEP_OBJC_LSP_NAVIGATION_H
#define MEP_OBJC_LSP_NAVIGATION_H

#include "objc_lsp_completion.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcNavRange {
    int line, col, end_line, end_col;
} ObjcNavRange;

typedef struct ObjcNavLocation {
    Str path;
    ObjcNavRange range;
} ObjcNavLocation;

typedef struct ObjcNavHit {
    ObjcNavLocation location;
    const void *declaration;
    bool builtin;
    int rank;
} ObjcNavHit;

typedef enum ObjcNavKind {
    OBJC_NAV_NONE, OBJC_NAV_LOCAL, OBJC_NAV_SELECTOR, OBJC_NAV_MEMBER, OBJC_NAV_GLOBAL,
} ObjcNavKind;

typedef struct ObjcNavTarget {
    ObjcNavKind kind;
    const ObjcLocal *local;
    Str name, class_name;
    ARRAY(ObjcNavHit) hits;
} ObjcNavTarget;

// Names and declaration identities remain valid for the request; path may be transient.
typedef struct ObjcResolveDecl {
    const void *identity;
    StrView name, container, path;
    ObjcNavRange range, extent;
    ObjcCompletionDeclKind kind;
    bool builtin, class_side, definition;
} ObjcResolveDecl;

typedef bool (*ObjcResolveVisit)(ObjcResolveDecl decl, void *context);

typedef struct ObjcResolveIndex {
    const void *context;
    const ObjcLocals *locals;
    void (*document)(const void *context, ObjcResolveVisit visit, void *visitor);
    void (*named)(const void *context, StrView name, ObjcResolveVisit visit, void *visitor);
    void (*members)(const void *context, StrView container, ObjcResolveVisit visit, void *visitor);
    StrView (*enclosing_class)(const void *context, int line, int col);
    bool (*has_selector_part)(const void *decl, StrView word);
} ObjcResolveIndex;

typedef struct ObjcNavLookup {
    const void *context;
    // Definition requests need path and range in each hit. Other requests
    // use only declaration identity and builtin status.
    ObjcNavTarget (*resolve)(const void *context, int token, bool locations);
    bool (*is_declaration)(const void *context, int line, int col);
} ObjcNavLookup;

typedef ARRAY(ObjcNavLocation) ObjcNavLocations;

typedef struct ObjcNavReference {
    ObjcNavRange range;
    bool declaration;
} ObjcNavReference;

typedef ARRAY(ObjcNavReference) ObjcNavReferences;

typedef struct ObjcNavRename {
    bool found;
    ObjcNavRange range;
    StrView placeholder;
} ObjcNavRename;

ObjcNavTarget objc_resolve_target(ObjcExpr expr, ObjcTypeLookup types, ObjcResolveIndex index, int token, bool locations);
void objc_nav_target_free(ObjcNavTarget *target);
ObjcNavLocations objc_nav_definitions(ObjcExpr expr, ObjcNavLookup lookup, int token);
ObjcNavReferences objc_nav_references(ObjcExpr expr, ObjcNavLookup lookup, int token);
ObjcNavRename objc_nav_prepare_rename(ObjcExpr expr, ObjcNavLookup lookup, int token);
ObjcNavReferences objc_nav_rename(ObjcExpr expr, ObjcNavLookup lookup, int token, StrView name, Str *error);
void objc_nav_locations_free(ObjcNavLocations *locations);
void objc_nav_references_free(ObjcNavReferences *references);

#ifdef __cplusplus
}
#endif
#endif
