#ifndef MEP_CPP_LSP_SERVER_ANALYSIS_H
#define MEP_CPP_LSP_SERVER_ANALYSIS_H

#include "cpp_lsp_compile_db.h"
#include "cpp_lsp_dispatch.h"
#include "cpp_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppServerOptions {
    Str doc_dir, file_name;
    StrList include_dirs;
    const StrList *defines;  // borrowed from settings
    int max_line_length;
    bool check_files;
} CppServerOptions;

CppServerOptions cpp_lsp_server_options(CppCompileDbCache *cache, const CppLspSettings *settings, StrView uri);
void cpp_lsp_server_options_free(CppServerOptions *options);

void cpp_lsp_server_publish(const CppServerOptions *options, CppIndexHeaderCache *cache,
                            StrView uri, const StrList *lines);
void cpp_lsp_server_analyze(const CppServerOptions *options, CppIndexHeaderCache *cache,
                            const JsonValue *id, CppLspMethod method, CppLspRequest request, const StrList *lines);

#ifdef __cplusplus
}
#endif
#endif
