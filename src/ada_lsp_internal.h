#ifndef MEP_ADA_LSP_INTERNAL_H
#define MEP_ADA_LSP_INTERNAL_H
#include "indexed_lsp_text.h"
#include "base/map.h"
#include <tree_sitter/api.h>
#include <ctype.h>

typedef enum { TK_IDENT, TK_NUMBER, TK_STRING, TK_CHAR, TK_COMMENT, TK_NEWLINE, TK_PUNCT } TokenKind;
typedef struct {
    TokenKind kind;
    StrView text;
    size_t offset;
    int line, col;
} Token;
typedef ARRAY(Token) Tokens;
typedef ARRAY(size_t) Indices;
typedef ARRAY(int) DeclIds;
typedef enum {
    DK_PACKAGE,
    DK_INSTANCE,
    DK_PROCEDURE,
    DK_FUNCTION,
    DK_ENTRY,
    DK_TASK,
    DK_PROTECTED,
    DK_TYPE,
    DK_SUBTYPE,
    DK_COMPONENT,
    DK_OBJECT,
    DK_CONSTANT,
    DK_EXCEPTION,
    DK_VALUE
} DeclKind;
typedef struct {
    StrView name, mode, type, def;
} Param;
typedef ARRAY(Param) Params;
typedef struct {
    DeclKind kind;
    StrView name, lname, container, display_container, signature, type;
    Params params;
    bool has_params;
    // Type definition, parent, access target, array element, enum owner,
    // first parameter's bare type name, and raw GNATdoc text.
    StrView def, parent, designated, element, enum_of, first, doc;
    bool tagged, body, member, in_private, generic;
    int line, col, end_col, end_line, depth;
} Decl;
typedef ARRAY(Decl) Decls;
typedef struct {
    Arena arena;
    StrView path, real, unit;
    Decls decls;
    StrMap by_name, by_container, by_first;
    bool builtin;
} FileDecls;
typedef struct {
    StrView name, lname, type;
    bool param;
    size_t decl_tok, scope_s, scope_e;
} Local;
typedef ARRAY(Local) Locals;
typedef struct {
    size_t s, e;
    StrView key, result;
    int decl;
} Frame;
typedef ARRAY(Frame) Frames;
struct IndexedWorkspace {
    StrMap files;
    FileDecls *standard;
    TSParser *parser;
};
struct IndexedDocument {
    IndexedWorkspace *workspace;
    IndexedStrings lines;
    StrView text, path, real;
    Tokens toks;
    Indices sig;
    DeclIds tok2sig;
    IndexedStrings lw;
    Indices line_first_tok;
    TSTree *tree;
    FileDecls *decls;
    Locals locals;
    Frames frames;
};
static inline bool ada_ident_char(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}
static inline bool ada_code_token(Token t) {
    return t.kind != TK_COMMENT && t.kind != TK_NEWLINE;
}
static inline bool ada_type_kind(DeclKind k) {
    return k == DK_TYPE || k == DK_SUBTYPE || k == DK_TASK || k == DK_PROTECTED;
}
static inline bool ada_subprogram_kind(DeclKind k) {
    return k == DK_PROCEDURE || k == DK_FUNCTION || k == DK_ENTRY;
}
static inline bool ada_package_kind(DeclKind k) {
    return k == DK_PACKAGE || k == DK_INSTANCE;
}
static inline StrView ada_last_segment(StrView s) {
    size_t dot = sv_rfind_char(s, '.');
    return dot == SV_NPOS ? s : sv_tail(s, dot + 1);
}
static inline StrView ada_prefix(StrView s) {
    size_t dot = sv_rfind_char(s, '.');
    return dot == SV_NPOS ? SV_LIT("") : sv_sub(s, 0, dot);
}
static inline StrView ada_join(Arena *a, StrView left, StrView right) {
    return left.len ? indexed_concat(a, left, SV_LIT("."), right) : right;
}
static inline StrView ada_key(Arena *a, const Decl *d) {
    return ada_join(a, d->container, d->lname);
}
static inline StrView ada_qualified(Arena *a, const Decl *d) {
    return ada_join(a, d->display_container, d->name);
}
extern const char *const ada_keywords[];
bool ada_reserved(StrView name);
const char *ada_kind_word(DeclKind k);
Tokens ada_lex(Arena *a, StrView source);
StrView ada_param_text(Arena *a, Param p);
StrView ada_nominal(Arena *a, StrView type);
StrView ada_first_sentence(Arena *a, StrView raw);
StrView ada_render_doc(Arena *a, StrView raw);
void ada_extract(FileDecls *file, IndexedDocument *doc, Tokens tokens);
#endif
