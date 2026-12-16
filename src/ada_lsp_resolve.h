#ifndef MEP_ADA_LSP_RESOLVE_H
#define MEP_ADA_LSP_RESOLVE_H
#include "ada_lsp_internal.h"

typedef struct {
    const FileDecls *file;
    int i;
} Ref;
typedef ARRAY(Ref) Refs;
typedef ARRAY(const FileDecls *) Files;
typedef struct {
    Arena *arena;
    const IndexedDocument *doc;
    Files files;
} Analyzer;
typedef struct {
    StrView name;
    bool meta;
    StrView pkg;
} Ty;
typedef struct {
    const Local *local;
    Refs decls;
    StrView type;
} Resolved;
static inline const Decl *decl_of(Ref r) {
    return &r.file->decls.items[r.i];
}
static inline bool ty_ok(Ty t) {
    return t.name.len || t.pkg.len;
}
static inline int count_sig(Analyzer *x) {
    return x->doc ? (int)x->doc->sig.len : 0;
}
static inline Token token_at_sig(const IndexedDocument *doc, int k) {
    return doc->toks.items[doc->sig.items[k]];
}
static inline StrView raw(Analyzer *x, int k) {
    return k >= 0 && k < count_sig(x) ? token_at_sig(x->doc, k).text : SV_LIT("");
}
static inline StrView word(Analyzer *x, int k) {
    return k >= 0 && k < count_sig(x) ? x->doc->lw.items[k] : SV_LIT("");
}
static inline bool is_name(Analyzer *x, int k) {
    return k >= 0 && k < count_sig(x) && token_at_sig(x->doc, k).kind == TK_IDENT && !ada_reserved(word(x, k));
}
static inline size_t tok_of(Analyzer *x, int k) {
    return x->doc->sig.items[k < 0 ? 0 : k >= count_sig(x) ? count_sig(x) - 1 : k];
}
Analyzer ada_analyzer(Arena *arena, IndexedWorkspace *w, const IndexedDocument *doc);
Refs named(Analyzer *x, StrView lname);
const Frame *frame_at(Analyzer *x, size_t tok);
const Local *local_at(Analyzer *x, size_t tok, StrView lname);
bool visible(Analyzer *x, const FileDecls *f, const Decl *d);
StrView package_key(Analyzer *x, StrView dotted, int depth);
Refs members_of_type(Analyzer *x, StrView name);
Refs members_of_package(Analyzer *x, StrView key);
Refs members_of(Analyzer *x, Ty ty);
Ty type_of(Analyzer *x, int k, int depth);
bool is_prefix_call(Analyzer *x, int k, int depth);
Refs decls_at(Analyzer *x, int k, int depth);
int arg_count(Analyzer *x, int open);
StrView first_arg_type(Analyzer *x, int open, int depth);
void rank(Refs *refs, int nargs, StrView first);
int token_at(const IndexedDocument *doc, int line, int col, bool *inside);
int name_at(const IndexedDocument *doc, int line, int col);
int decl_at_site(const IndexedDocument *doc, int k);
Refs counterparts(Analyzer *x, const FileDecls *file, const Decl *d);
Resolved resolve_at(Analyzer *x, int k);
#endif
