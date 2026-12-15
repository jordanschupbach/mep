#ifndef MEP_OBJC_LSP_EXTRACT_H
#define MEP_OBJC_LSP_EXTRACT_H

#include "objc_lsp_completion.h"
#include "objc_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcExtractParam {
    Str keyword, type, name;
} ObjcExtractParam;

typedef struct ObjcExtractDecl {
    ObjcCompletionDeclKind kind;
    Str name, container, category, super_name, type, signature, doc;
    StrList protocols;
    ARRAY(ObjcExtractParam) params;
    bool class_member, definition, variadic;
    int line, col, end_col;
    int start_line, start_col, last_line, last_col;
    int depth;
} ObjcExtractDecl;

typedef struct ObjcExtraction {
    ARRAY(ObjcExtractDecl) declarations;
    StrList imports;
    ObjcLocals locals;
    ObjcDeclIndex index;
} ObjcExtraction;

// Local names in the result borrow from source.
ObjcExtraction objc_extract(StrView source, const ObjcLex *lex, bool collect_locals);
ObjcExtraction objc_extract_file_text(StrView source);
void objc_extraction_free(ObjcExtraction *extraction);

#ifdef __cplusplus
}
#endif
#endif
