#ifndef MEP_NIX_PARSE_AST_H
#define MEP_NIX_PARSE_AST_H

#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixAstNode NixAstNode;
typedef NixAstNode *NixAstNodeRef;

typedef enum NixAstKind {
    NIX_AST_VAR,         // name
    NIX_AST_CUR_POS,      // __curPos
    NIX_AST_INT,         // text
    NIX_AST_FLOAT,       // text
    NIX_AST_STRING,      // "..." -- kids: interpolations; str_static/str_value when it has none
    NIX_AST_IND_STRING,   // ''...'' -- likewise
    NIX_AST_PATH,        // ./a, ~/a, a/b -- kids: interpolations
    NIX_AST_S_PATH,       // <nixpkgs> (text without the brackets)
    NIX_AST_URI,         // http://... (text)
    NIX_AST_ATTRS,       // { ... } / rec { ... } / let { ... } -- attrs, dynamic_attrs, inherit_from, bindings
    NIX_AST_LIST,        // kids
    NIX_AST_SELECT,      // e.path or def
    NIX_AST_HAS_ATTR,     // e ? path
    NIX_AST_CALL,        // kids[0] applied to kids[1..]
    NIX_AST_LAMBDA,      // arg / formals, body
    NIX_AST_LET,         // attrs + body (a recursive scope)
    NIX_AST_WITH,        // kids[0] = the attribute set, body
    NIX_AST_ASSERT,      // kids[0], body
    NIX_AST_IF,          // kids = cond, then, else
    NIX_AST_NOT,         // kids[0]
    NIX_AST_NEGATE,      // kids[0]
    NIX_AST_BIN_OP,       // kids = lhs, rhs; op = the operator token
    NIX_AST_PIPE,        // kids = lhs, rhs; op = `|>` or `<|`
    NIX_AST_ERROR,       // what was left when error recovery gave up: kids are the fragments
} NixAstKind;

// Arena-owned mutable arrays. Algorithms may retain node pointers, but
// should reacquire array entries after appending to their array.
#ifdef __cplusplus
#define NIX_AST_LIST_ACCESSORS(type) \
    size_t size() const { return len; } \
    bool empty() const { return len == 0; } \
    type *begin() { return items; } \
    type *end() { return len ? items + len : items; } \
    const type *begin() const { return items; } \
    const type *end() const { return len ? items + len : items; } \
    type &operator[](size_t i) { return items[i]; } \
    const type &operator[](size_t i) const { return items[i]; } \
    const type &back() const { return items[len - 1]; }
#else
#define NIX_AST_LIST_ACCESSORS(type)
#endif
#define NIX_AST_LIST(name, type) \
    typedef struct name { \
        type *items; \
        size_t len, cap; \
        NIX_AST_LIST_ACCESSORS(type) \
    } name

NIX_AST_LIST(NixAstNodes, NixAstNodeRef);

typedef struct NixAstAttrName {
    StrView name;         // static name (after unescaping)
    bool dynamic;
    NixAstNode *expr;     // dynamic: the name's expression
    int start, end;   // where the element is written
    bool missing;     // inserted by error recovery
} NixAstAttrName;

NIX_AST_LIST(NixAstAttrNames, NixAstAttrName);

typedef enum NixAstAttrDefKind {
    NIX_AST_ATTR_DEF_PLAIN,
    NIX_AST_ATTR_DEF_INHERITED,
    NIX_AST_ATTR_DEF_INHERITED_FROM,
} NixAstAttrDefKind;

typedef struct NixAstAttrDef {
    StrView name;
    NixAstNode *value;    // Inherited: a Var at the name; InheritedFrom: nullptr (the value is from.name)
    NixAstAttrDefKind kind;
    int pos;              // Nix's position: the binding's start (Plain), the name (inherited)
    int name_start, name_end;  // where this name is written (first occurrence)
    int from;            // InheritedFrom: index into the owning set's inherit_from
} NixAstAttrDef;

NIX_AST_LIST(NixAstAttrDefs, NixAstAttrDef);

typedef struct NixAstDynamicAttrDef {
    NixAstNode *name_expr;
    NixAstNode *value;
    int pos;
} NixAstDynamicAttrDef;

NIX_AST_LIST(NixAstDynamicAttrs, NixAstDynamicAttrDef);

typedef enum NixAstBindingKind {
    NIX_AST_BINDING_ASSIGN,
    NIX_AST_BINDING_INHERIT,
    NIX_AST_BINDING_INHERIT_FROM,
} NixAstBindingKind;

typedef struct NixAstBinding {
    NixAstBindingKind kind;
    NixAstAttrNames path;   // Assign: the attribute path; Inherit/InheritFrom: the names
    NixAstNode *value;        // Assign
    NixAstNode *from;         // InheritFrom: the `(expr)`
    int start, end;       // the whole binding, through its `;`
} NixAstBinding;

NIX_AST_LIST(NixAstBindings, NixAstBinding);

typedef struct NixAstFormal {
    StrView name;
    int start, end;
    NixAstNode *def;  // `? default`
} NixAstFormal;

NIX_AST_LIST(NixAstFormals, NixAstFormal);

struct NixAstNode {
    NixAstKind kind;
    int start, end;
    StrView name;   // Var
    StrView text;   // Int, Float, Path (as written, first segment), SPath, Uri; BinOp/Pipe: the operator
    bool missing;  // a Var inserted by error recovery

    NixAstNodes kids;

    // String / IndString: a literal without interpolation, and its value (what
    // makes `"a"` or `${"a"}` a static attribute name).
    bool str_static;
    StrView str_value;

    // Attrs / Let
    bool recursive;
    bool old_let;    // `let { ... }`
    bool implicit;   // created by an attribute path (`a.b;`), not written as `{ }`
    NixAstAttrDefs attrs;
    NixAstDynamicAttrs dynamic_attrs;
    NixAstNodes inherit_from;
    NixAstBindings bindings;
    int open, close;  // the braces' offsets (Attrs written with braces, Let's `let`/`in`)

    // Select / HasAttr
    NixAstNode *e;
    NixAstAttrNames path;
    NixAstNode *def;   // Select: `or` default

    // Lambda
    StrView arg;        // `x:` or `x @ {...}:` / `{...} @ x:`
    int arg_start, arg_end;
    bool has_formals;
    bool ellipsis;
    NixAstFormals formals;
    int formals_start, formals_end;

    // Lambda / Let / With / Assert
    NixAstNode *body;

    // Call made by `expr_simple or` (Nix's "cursed or"): where the `or` ends.
    int cursed_or_end;
    // Var: where Nix places it when that is not its start -- the `or` of a
    // cursed or is placed at the start of the expression before it.
    int nix_pos;
};

#undef NIX_AST_LIST
#undef NIX_AST_LIST_ACCESSORS

typedef struct NixAst {
    Arena arena;
} NixAst;

void nix_ast_init(NixAst *ast);
void nix_ast_free(NixAst *ast);
NixAstNode *nix_ast_new(NixAst *ast, NixAstKind kind, int start, int end);

// The stored text is independent of the source buffer.
StrView nix_ast_text(NixAst *ast, StrView text);
void *nix_ast_grow(NixAst *ast, const void *items, size_t used, size_t *capacity, size_t need, size_t size);

#ifndef __cplusplus
#define NIX_AST_APPEND(ast, list, value)                                                    \
    do {                                                                                  \
        if ((list).len == (list).cap)                                                       \
            (list).items = nix_ast_grow((ast), (list).items, (list).len, &(list).cap,         \
                                       (list).len + 1, sizeof(*(list).items));              \
        (list).items[(list).len++] = (value);                                               \
    } while (0)
#endif

#ifdef __cplusplus
}
#endif
#endif
