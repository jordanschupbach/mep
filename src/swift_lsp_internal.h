#ifndef MEP_SWIFT_LSP_INTERNAL_H
#define MEP_SWIFT_LSP_INTERNAL_H
#include "indexed_lsp_text.h"
#include "swift_format.h"
#include "base/map.h"
#include <tree_sitter/api.h>
#include <ctype.h>

typedef SwiftToken Token;
typedef SwiftTokenList Tokens;
typedef ARRAY(size_t) Indices;
typedef ARRAY(int) DeclIds;
typedef enum {
    DK_CLASS,
    DK_STRUCT,
    DK_ENUM,
    DK_ACTOR,
    DK_PROTOCOL,
    DK_EXTENSION,
    DK_FUNC,
    DK_INIT,
    DK_DEINIT,
    DK_SUBSCRIPT,
    DK_VAR,
    DK_LET,
    DK_CASE,
    DK_TYPEALIAS,
    DK_ASSOCIATEDTYPE,
    DK_IMPORT,
    DK_MACRO
} DeclKind;
typedef struct {
    StrView label, name, type;
    bool has_default;
} Param;
typedef ARRAY(Param) Params;
typedef struct {
    DeclKind kind;
    StrView name, container, signature, type, doc;
    Params params;
    IndexedStrings inherits;
    bool is_static, has_params;
    int line, col, end_col, body_line, body_end_line;
    size_t init_s, init_e;
    int depth;
} Decl;
typedef ARRAY(Decl) Decls;
typedef struct {
    Arena arena;
    StrView path, real;
    Decls decls;
    StrMap by_name, by_container;
} FileDecls;
typedef struct {
    StrView name, type;
    size_t init_s, init_e;
    bool unwrap, element, param;
    size_t decl_tok, scope_s, scope_e, body_tok;
    StrView doc;
} Local;
typedef ARRAY(Local) Locals;
typedef struct {
    char ch;
    size_t open, close;
    int kind;
    StrView container;
    int decl;
} Frame;
typedef ARRAY(Frame) Frames;
struct IndexedWorkspace {
    StrMap files;
    TSParser *parser;
};
struct IndexedDocument {
    IndexedWorkspace *workspace;
    IndexedStrings lines;
    StrView text, path, real;
    Tokens toks;
    Indices line_first_tok;
    TSTree *tree;
    FileDecls *decls;
    Locals locals;
    Frames frames;
};
static inline bool is_p(Token t, const char *s) {
    return t.kind == SWIFT_TOK_PUNCT && sv_eq_cstr(t.text, s);
}
static inline bool is_kw(Token t, const char *s) {
    return t.kind == SWIFT_TOK_KEYWORD && sv_eq_cstr(t.text, s);
}
static inline bool is_word(Token t, const char *s) {
    return (t.kind == SWIFT_TOK_IDENTIFIER || t.kind == SWIFT_TOK_KEYWORD) && sv_eq_cstr(t.text, s);
}
static inline bool is_name(Token t) {
    return t.kind == SWIFT_TOK_IDENTIFIER;
}
static inline bool is_comment(Token t) {
    return t.kind == SWIFT_TOK_COMMENT || t.kind == SWIFT_TOK_DOC_COMMENT;
}
static inline bool is_op_tok(Token t, const char *s) {
    return t.kind == SWIFT_TOK_OPERATOR && sv_eq_cstr(t.text, s);
}
static inline bool is_ident_char(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}
static inline StrView unticked(StrView s) {
    return s.len >= 2 && s.ptr[0] == '`' && s.ptr[s.len - 1] == '`' ? sv_sub(s, 1, s.len - 2) : s;
}
static inline StrView last_segment(StrView s) {
    size_t dot = sv_rfind_char(s, '.');
    return dot == SV_NPOS ? s : sv_tail(s, dot + 1);
}
static inline StrView qualified(Arena *a, const Decl *d) {
    return d->container.len ? indexed_concat(a, d->container, SV_LIT("."), d->name) : d->name;
}
static inline bool is_nominal(DeclKind k) {
    return k == DK_CLASS || k == DK_STRUCT || k == DK_ENUM || k == DK_ACTOR || k == DK_PROTOCOL;
}
static inline bool is_type_kind(DeclKind k) {
    return is_nominal(k) || k == DK_TYPEALIAS || k == DK_ASSOCIATEDTYPE;
}
static inline bool is_func_kind(DeclKind k) {
    return k == DK_FUNC || k == DK_INIT || k == DK_SUBSCRIPT || k == DK_MACRO;
}
const char *kind_word(DeclKind k);
StrView param_text(Arena *a, Param p);
StrView render_doc(Arena *a, StrView doc);
StrView first_sentence(Arena *a, StrView doc);
void swift_extract(FileDecls *f, IndexedDocument *doc, StrView text, Tokens toks);
Tokens swift_interpolations(Arena *a, StrView text);
#endif
