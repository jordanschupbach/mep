#ifndef MEP_DART_LSP_RESOLVE_H
#define MEP_DART_LSP_RESOLVE_H
#include "dart_lsp_internal.h"
typedef struct {
    const FileDecls *file;
    int index;
} Ref;
typedef ARRAY(Ref) Refs;
typedef ARRAY(const FileDecls *) Files;
typedef struct {
    Arena *arena;
    const Doc *doc;
    Files files;
    int guard;
} Analyzer;
typedef struct {
    StrView name;
    bool meta;
    StrView prefix;
} Ty;
typedef struct {
    const Local *local;
    Refs decls;
    StrView type;
} Resolved;
static inline const Decl *decl_of(Ref r) {
    return &r.file->decls.items[r.index];
}
static inline int nt(const Doc *doc) {
    return (int)doc->toks.len;
}
static inline Token tok_at(const Doc *doc, int k) {
    return k >= 0 && k < nt(doc) ? doc->toks.items[k] : (Token){.kind = TK_PUNCT, .text = SV_LIT("")};
}
static inline int match_of(const Doc *doc, int k) {
    return k >= 0 && k < nt(doc) ? doc->match.items[k] : -1;
}
static inline bool ty_ok(Ty t) {
    return t.name.len || t.prefix.len;
}
Analyzer dart_analyzer(Arena *a, IndexedWorkspace *w, const Doc *doc);
Refs named(Analyzer *x, StrView name);
int prev_sig(const Doc *doc, int i);
int next_sig(const Doc *doc, int i);
int token_at(const Doc *doc, int line, int col, bool *inside);
int token_index_at(const Doc *doc, int line, int col);
const Decl *enclosing_type_decl(const Doc *doc, int i);
StrView enclosing_type(const Doc *doc, int i);
const Local *local_at(const Doc *doc, int at, StrView name);
Refs members_of(Analyzer *x, StrView type);
Refs member_named(Analyzer *x, StrView type, StrView name);
Files prefix_files(Analyzer *x, StrView prefix);
Refs prefix_named(Analyzer *x, StrView prefix, StrView name);
StrView local_type(Analyzer *x, const Local *l);
Ty receiver_type(Analyzer *x, int dot);
Resolved resolve(Analyzer *x, int ti);
#endif
