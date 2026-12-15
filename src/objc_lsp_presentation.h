#ifndef MEP_OBJC_LSP_PRESENTATION_H
#define MEP_OBJC_LSP_PRESENTATION_H

#include "objc_lsp_navigation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcPresentationDecl {
    ObjcCompletionDeclKind kind;
    StrView name, container, category, super_name, type, signature, doc, path;
    ObjcNavRange range, selection;
    int depth;
    bool class_side, definition;
} ObjcPresentationDecl;

typedef ObjcPresentationDecl (*ObjcPresentationReader)(const void *identity, StrView path);
typedef void (*ObjcPresentationVisit)(ObjcPresentationDecl decl, void *context);

typedef struct ObjcDocLookup {
    const void *context;
    void (*named)(const void *context, StrView name, ObjcPresentationVisit visit, void *visitor);
    void (*members)(const void *context, StrView name, bool inherited, ObjcPresentationVisit visit, void *visitor);
} ObjcDocLookup;

typedef struct ObjcOutlineLine {
    const char *kind;
    Str name, qualified, summary;
    StrView signature;
    int line, depth;
} ObjcOutlineLine;

typedef struct ObjcSymbol {
    Str name, detail;
    int kind, parent;
    ObjcNavRange range, selection;
} ObjcSymbol;

typedef struct ObjcSymbols {
    ARRAY(ObjcSymbol) items;
    int container, owner;
} ObjcSymbols;

const char *objc_decl_kind_word(ObjcCompletionDeclKind kind);
Str objc_hover_text(const ObjcNavTarget *target, ObjcPresentationReader read);
Str objc_documentation(StrView query, ObjcDocLookup lookup);
ObjcOutlineLine objc_outline_line(ObjcPresentationDecl decl);
void objc_outline_line_free(ObjcOutlineLine *line);
void objc_symbols_init(ObjcSymbols *symbols);
void objc_symbols_add(ObjcSymbols *symbols, ObjcPresentationDecl decl);
void objc_symbols_free(ObjcSymbols *symbols);

#ifdef __cplusplus
}
#endif
#endif
