#ifndef MEP_C_LSP_INCLUDE_H
#define MEP_C_LSP_INCLUDE_H

#include "base/map.h"
#include "c_ast_frontend.h"

#ifdef __cplusplus
extern "C" {
#endif

// Search the document's directory and the include/ and src/ subdirectories
// at each level, up to five levels or the first repository root.
StrList c_lsp_include_roots(StrView document_directory);
Str c_lsp_resolve_include(const StrList *roots, StrView header);

typedef struct CLspIncludeDirective {
    StrView header;
    bool angled;
} CLspIncludeDirective;

typedef struct CLspIncludes {
    StrMap resolved;
    bool opaque;
} CLspIncludes;

// The visit receives a borrowed path and frontend for each loaded header.
typedef void (*CLspVisitHeader)(void *context, StrView path, CAstFrontend *frontend);
CLspIncludes c_lsp_collect_includes(const CLspIncludeDirective *directives, size_t count,
                                    StrView directory, void *context, CLspVisitHeader visit);
StrView c_lsp_resolved_include(const CLspIncludes *includes, StrView header);
void c_lsp_includes_free(CLspIncludes *includes);

#ifdef __cplusplus
}
#endif
#endif
