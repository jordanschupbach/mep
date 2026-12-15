#ifndef MEP_RUBY_LSP_PATHS_H
#define MEP_RUBY_LSP_PATHS_H

#include "ruby_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

Str ruby_path_expression(StrView source, StrView file, TSNode node);
void ruby_path_normalize_directives(StrList *paths, StrView file);
StrList ruby_lsp_load_paths(StrView file, const StrView *extra, size_t extra_count,
                            StrView workspace, const StrView *override, size_t override_count,
                            bool has_override);
Str ruby_lsp_resolve_require(StrView name, bool relative, StrView file, const StrList *load_paths);

#ifdef __cplusplus
}
#endif
#endif
