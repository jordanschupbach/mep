#ifndef MEP_CSHARP_LSP_FEATURES_H
#define MEP_CSHARP_LSP_FEATURES_H

#include "csharp_lsp_completion.h"
#include "csharp_lsp_signatures.h"
#include "csharp_lsp_project.h"

StrView cs_stored_line(const void *context, size_t index);
bool cs_parse_lines(const StrList *lines, CsParsedTree *tree);
void* cs_lsp_project_create(void);
void cs_lsp_project_free(void* project);
CsLspProject* cs_lsp_project_storage(void* project);
bool cs_lsp_feature_hover(const void* project, const StrList* lines, int line, int column,
                           CsSourceRange* range, Str* text);
bool cs_lsp_feature_definition(const void* project, const StrList* lines, int line, int column,
                                CsSourceRange* range, Str* path);
CsLspCompletion* cs_lsp_feature_completion(const void* project, const StrList* lines, int line, int column);
void cs_lsp_feature_signatures(const void* project, const StrList* lines, int line, int column,
                               CsLspSignatureRows* output);

#endif
