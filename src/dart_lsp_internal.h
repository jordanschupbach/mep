#ifndef MEP_DART_LSP_INTERNAL_H
#define MEP_DART_LSP_INTERNAL_H
#include "indexed_lsp_text.h"
#include "base/map.h"
#include <tree_sitter/api.h>
#include <ctype.h>

typedef enum { TK_IDENT, TK_NUMBER, TK_STRING, TK_PUNCT, TK_COMMENT, TK_DOC } TokenKind;
typedef struct {
    TokenKind kind;
    StrView text;
    int line, col, end_line, end_col;
    size_t off, end_off;
    bool interp;
} Token;
typedef ARRAY(Token) Tokens;
typedef ARRAY(int) Indices;
typedef enum {
    DK_CLASS,
    DK_MIXIN,
    DK_ENUM,
    DK_EXTENSION,
    DK_EXTTYPE,
    DK_TYPEDEF,
    DK_FUNCTION,
    DK_METHOD,
    DK_GETTER,
    DK_SETTER,
    DK_OPERATOR,
    DK_CONSTRUCTOR,
    DK_FIELD,
    DK_VARIABLE,
    DK_ENUMVALUE
} DeclKind;
typedef struct {
    StrView name, type, text;
    bool named, optional, required;
} Param;
typedef ARRAY(Param) Params;
typedef struct {
    DeclKind kind;
    StrView name, container, ext_on, signature, doc, type;
    Params params;
    IndexedStrings supers;
    bool has_params, is_static, is_factory;
    int line, col, end_col, body_end_line, body_open, body_close, depth;
} Decl;
typedef ARRAY(Decl) Decls;
typedef struct {
    StrView uri, prefix;
    bool is_export;
} Import;
typedef ARRAY(Import) Imports;
typedef struct {
    Arena arena;
    size_t refs;
    StrView path, real;
    Decls decls;
    Imports imports;
    IndexedStrings parts;
    StrMap by_name, by_container;
} FileDecls;
typedef ARRAY(FileDecls *) Libraries;
typedef struct {
    StrView name, type;
    int decl_tok, scope_s, scope_e, init_s, init_e;
    bool param, element;
} Local;
typedef ARRAY(Local) Locals;
struct IndexedWorkspace {
    StrMap files, cache, packages;
    TSParser *parser;
    Str sdk;
};
struct IndexedDocument {
    IndexedWorkspace *workspace;
    IndexedStrings lines;
    StrView text, path, real, dir;
    Tokens toks;
    Indices match, encl;
    TSTree *tree;
    FileDecls *decls;
    Libraries libs;
    Locals locals;
};
typedef IndexedDocument Doc;
static inline bool is_ident_start(unsigned char c) {
    return isalpha(c) || c == '_' || c == '$' || c >= 0x80;
}
static inline bool is_ident_char(unsigned char c) {
    return is_ident_start(c) || isdigit(c);
}
static inline bool is_p(Token t, const char *s) {
    return t.kind == TK_PUNCT && sv_eq_cstr(t.text, s);
}
static inline bool is_w(Token t, const char *s) {
    return t.kind == TK_IDENT && sv_eq_cstr(t.text, s);
}
static inline bool is_comment(Token t) {
    return t.kind == TK_COMMENT || t.kind == TK_DOC;
}
static inline StrView qualified(Arena *a, const Decl *d) {
    return !d->container.len || (d->kind == DK_CONSTRUCTOR && sv_eq(d->name, d->container))
               ? d->name
               : indexed_concat(a, d->container, SV_LIT("."), d->name);
}
static inline int min_int(int a, int b) {
    return a < b ? a : b;
}
static inline int max_int(int a, int b) {
    return a > b ? a : b;
}
bool is_type_kind(DeclKind k);
const char *kind_word(DeclKind k);
bool is_reserved(StrView word);
extern const char *const dart_keywords[];
extern const char *const dart_core_names[];
StrView base_name(StrView type);
IndexedStrings type_args(Arena *a, StrView type);
StrView doc_body(Arena *a, StrView raw);
StrView string_value(StrView lit);
StrView render_doc(Arena *a, StrView doc);
StrView first_sentence(Arena *a, StrView doc);
StrView decl_markdown(Arena *a, const Decl *d);
Tokens dart_lex(Arena *a, StrView text);
void dart_extract(FileDecls *f, Doc *doc, StrView text);
Str dart_exe(void);
Str dart_sdk(void);
void dart_packages_free(IndexedWorkspace *w);
Str dart_resolve_uri(IndexedWorkspace *w, StrView uri, StrView dir);
#endif
