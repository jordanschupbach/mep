#ifndef MEP_SWIFT_LSP_RESOLVE_H
#define MEP_SWIFT_LSP_RESOLVE_H
#include "swift_lsp_internal.h"
typedef struct {
    const FileDecls *file;
    int index;
} Ref;
typedef ARRAY(Ref) Refs;
typedef ARRAY(const FileDecls *) Files;
typedef struct {
    Arena *arena;
    const IndexedDocument *doc;
    Files files;
    int budget;
} Analyzer;
typedef struct {
    StrView name;
    bool meta;
} Ty;
typedef struct {
    Refs decls;
    const Local *local;
    StrView type;
} Resolved;
typedef struct {
    const char *type, *name, *sig, *result;
    bool func;
} Builtin;
extern const Builtin builtins[];
static inline const Decl *decl_of(Ref r) {
    return &r.file->decls.items[r.index];
}
static inline bool sig_tok(Token t) {
    return t.kind != SWIFT_TOK_NEWLINE && !is_comment(t);
}
Analyzer swift_analyzer(Arena *a, IndexedWorkspace *w, const IndexedDocument *doc);
Refs named(Analyzer *x, StrView name);
StrView unwrap(StrView t);
StrView nominal_of(StrView t);
int prev_sig(const IndexedDocument *doc, int i);
int next_sig_tok(const IndexedDocument *doc, int i);
int token_at(const IndexedDocument *doc, int line, int col, bool *inside);
int match_open(const IndexedDocument *doc, int close);
int match_close(const IndexedDocument *doc, int open);
StrView enclosing_type(const IndexedDocument *doc, size_t at);
const Local *local_at(const IndexedDocument *doc, size_t at, StrView name);
Refs type_decls(Analyzer *x, StrView type);
Refs members_of(Analyzer *x, StrView type);
Refs members_named(Analyzer *x, StrView type, StrView name);
const Builtin *builtin_member(StrView type, StrView name);
Ty local_type(Analyzer *x, const Local *l, int depth);
Ty receiver_type(Analyzer *x, int dot);
Resolved resolve(Analyzer *x, int ti);
void rank_overloads(Refs *refs, int nargs);
int arg_count(const IndexedDocument *doc, int open);
#endif
