#ifndef MEP_SCHEME_LSP_H
#define MEP_SCHEME_LSP_H
#include "indexed_lsp.h"
#include "scheme_reader.h"

typedef struct {
    bool found;
    StrView name, sig, doc, kind, path;
    int line;
    bool exported;
} SchemeDefDoc;
void scheme_env_dirs(Arena *a, IndexedStrings *dirs);
StrView scheme_module_file(Arena *a, StrView module, IndexedStrings dirs);
IndexedStrings scheme_search_files(IndexedQuery q);
SchemeDefDoc scheme_find_definition(Arena *a, IndexedWorkspace *ws, StrView name, IndexedStrings files);
StrView scheme_def_markdown(Arena *a, SchemeDefDoc def);
StrView scheme_vocab_doc(Arena *a, StrView name);
StrView scheme_uri_to_path(Arena *a, StrView uri);
#endif
