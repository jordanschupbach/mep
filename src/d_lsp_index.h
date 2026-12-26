#ifndef MEP_D_LSP_INDEX_H
#define MEP_D_LSP_INDEX_H

// The analysis behind mep's D server (d_lsp.c): one walk of tree-sitter-d's
// tree collects the declarations, the scopes they live in and every
// identifier, then each identifier is resolved against the scopes. Offsets
// are bytes into the document text.

#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

typedef enum DDeclKind {
    DK_IMPORT_BIND,  // `import m : name` / `import m : alias = name`
    DK_FUNCTION,
    DK_METHOD,
    DK_CTOR,  // constructor, destructor, postblit, static/shared ones
    DK_STRUCT,
    DK_CLASS,
    DK_INTERFACE,
    DK_UNION,
    DK_ENUM,
    DK_ENUM_MEMBER,
    DK_TEMPLATE,
    DK_MIXIN_TEMPLATE,
    DK_VARIABLE,  // module-level or local
    DK_FIELD,     // an aggregate's
    DK_PARAMETER,
    DK_TEMPLATE_PARAMETER,
    DK_CONSTANT,  // manifest constant (`enum K = 3;`)
    DK_ALIAS,
    DK_LABEL,
} DDeclKind;

typedef struct DDecl {
    Str name;
    DDeclKind kind;
    uint32_t name_start, name_end;  // the name
    uint32_t start, end;            // the whole declaration
    int scope;                      // the scope it is declared in
    int parent;                     // the enclosing declaration, or -1
    int body_scope;                 // the scope it opens (aggregate body, function), or -1
    int function;                   // the enclosing function's declaration, or -1
    bool local;                     // declared in a function (parameters included)
    bool is_private;
    bool loop_or_catch;  // a foreach or catch variable, or one declared in an if condition
    bool exported;       // an import binding of a public (or package) import
    Str signature;       // one line, whitespace collapsed
    Str type;            // a variable's, field's or parameter's declared type
    Str doc;             // its ddoc comment, markers stripped
} DDecl;

typedef ARRAY(DDecl) DDeclList;

typedef struct DScope {
    uint32_t start, end;
    int parent;
    int owner;      // the declaration that opens it, or -1
    bool function;  // a function's parameters and body (locals are ordered)
} DScope;

typedef ARRAY(DScope) DScopeList;

typedef struct DRef {
    uint32_t start, end;
    int scope;
    int decl;   // what it resolves to, or -1
    int left;   // for `a.name`: the reference of `a`, or -1 (-2: `this`)
    bool member;
} DRef;

typedef ARRAY(DRef) DRefList;

typedef struct DSyntaxError {
    uint32_t start, end;
    Str message;
} DSyntaxError;

typedef ARRAY(DSyntaxError) DSyntaxErrorList;

typedef struct DSpan {
    uint32_t start, end;
} DSpan;

typedef ARRAY(DSpan) DSpanList;

typedef struct DIndex {
    DDeclList decls;
    DScopeList scopes;  // scope 0 is the module
    DRefList refs;      // sorted by start
    DSyntaxErrorList errors;
    StrList imports;    // imported module names, in order
    Str module_name;    // the module declaration's, or ""
    DSpanList comments;          // every comment
    DSpanList import_spans;      // every import declaration
    bool file_has_mixin;  // a string mixin or token string anywhere
    // Per function declaration (indexed like decls): whether its body holds a
    // string mixin / token string, an asm block or a with statement.
    ARRAY(unsigned char) function_flags;
    StrMap by_name;          // name -> the last declaration of that name (int)
    ARRAY(int) same_name;    // per declaration: the previous one of its name, or -1
} DIndex;

enum { D_FN_MIXIN = 1, D_FN_ASM = 2, D_FN_WITH = 4 };

/** @brief Indexes `text` (the whole document). */
DIndex d_index_build(StrView text);
void d_index_free(DIndex *index);

/** @brief The innermost scope holding `offset`. */
int d_index_scope_at(const DIndex *index, uint32_t offset);
/** @brief What `name` means at `offset` in `scope`, or -1. */
int d_index_lookup(const DIndex *index, StrView name, int scope, uint32_t offset);
/** @brief The reference (index into refs) covering `offset`, or -1. */
int d_index_ref_at(const DIndex *index, uint32_t offset);
/** @brief The declaration whose name covers `offset`, or -1. */
int d_index_decl_name_at(const DIndex *index, uint32_t offset);
/** @brief The aggregate or enum declaration a type name (`S`, `S!int`, `const(S)*`) means at a point, or -1. */
int d_index_type_decl(const DIndex *index, StrView type, int scope, uint32_t offset);

bool d_is_keyword(StrView word);
/** @brief D's keywords (basic types included). */
const char *const *d_keywords(size_t *count);

#endif  // MEP_D_LSP_INDEX_H
