#ifndef MEP_OCTAVE_LSP_DOCS_H
#define MEP_OCTAVE_LSP_DOCS_H

#include "octave_lsp_class.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspNativeDoc {
    Str path, signature, help, qualified, note;
    const char *kind;
    int line;
    bool found;
} OctaveLspNativeDoc;

typedef ARRAY(OctaveLspNativeDoc) OctaveLspNativeDocs;

void octave_lsp_doc_find_file(StrView name, StrView path, OctaveLspNativeDoc *result);
void octave_lsp_doc_find_member(StrView class_name, StrView member, const StrView *dirs, size_t count,
                                 int depth, OctaveLspNativeDoc *result);
void octave_lsp_doc_class_members(StrView class_name, const StrView *dirs, size_t count, OctaveLspClassItems *members);
void octave_lsp_doc_find_path(StrView name, const StrView *dirs, size_t count, OctaveLspNativeDoc *result);
/** Returns true when package fallback ran and populated candidates. */
bool octave_lsp_doc_resolve(StrView name, const StrView *dirs, size_t count, const StrView *imports,
                           size_t import_count, StrList *candidates, OctaveLspNativeDoc *result);
void octave_lsp_doc_methods(StrView name, const StrView *dirs, size_t count, size_t limit, OctaveLspNativeDocs *methods);
void octave_lsp_docs_free(OctaveLspNativeDocs *docs);
void octave_lsp_doc_markdown(StrView signature, StrView help, StrView note, StrView kind,
                             StrView qualified, StrView path, Str *out);
void octave_lsp_doc_free(OctaveLspNativeDoc *result);

#ifdef __cplusplus
}
#endif
#endif
