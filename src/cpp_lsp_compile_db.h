#ifndef MEP_CPP_LSP_COMPILE_DB_H
#define MEP_CPP_LSP_COMPILE_DB_H

#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppCompileDb {
    StrMap by_file;  // normalized path -> StrList; the first entry for a path wins
    StrList all;
} CppCompileDb;

typedef Str (*CppCompileNormalize)(StrView directory, StrView name);

void cpp_lsp_compile_db_parse(CppCompileDb *db, StrView text, CppCompileNormalize normalize);
void cpp_lsp_compile_db_free(CppCompileDb *db);
bool cpp_lsp_compile_db_empty(const CppCompileDb *db);
const StrList *cpp_lsp_compile_db_includes(const CppCompileDb *db, StrView normalized_file);

typedef struct CppCompileDbCache {
    StrMap entries;
} CppCompileDbCache;

typedef Str (*CppCompileParent)(StrView path);
void cpp_lsp_compile_cache_init(CppCompileDbCache *cache);
void cpp_lsp_compile_cache_free(CppCompileDbCache *cache);
void cpp_lsp_discover_includes(CppCompileDbCache *cache, StrView file, CppCompileNormalize normalize,
                               CppCompileParent parent, StrList *out);

Str cpp_lsp_normalize_compile_path(StrView directory, StrView name);
Str cpp_lsp_compile_path_parent(StrView path);
Str cpp_lsp_compile_path_filename(StrView path);

#ifdef __cplusplus
}
#endif
#endif
