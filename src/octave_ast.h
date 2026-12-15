#ifndef MEP_OCTAVE_AST_H
#define MEP_OCTAVE_AST_H

#include <stdbool.h>
#include <stdint.h>

#include "base/array.h"

#ifdef __cplusplus
enum class OctaveNodeKind : uint8_t {
#define OCTAVE_NODE(name) name
#else
typedef uint8_t OctaveNodeKind;
enum {
#define OCTAVE_NODE(name) OCTAVE_NODE_##name
#endif
    // statements
    OCTAVE_NODE(StatementList),  // kids: statements
    OCTAVE_NODE(ExprStmt),       // kids[0] expression; `sep` is the terminator token (-1 if none)
    OCTAVE_NODE(Assign),         // kids[0] lhs (Matrix for [a,b]=...), kids[1] rhs; `op` the '=' or op= token
    OCTAVE_NODE(Command),        // command syntax: name token `tok`, kids: none; args are tokens tok+1..last
    OCTAVE_NODE(If),             // kids: IfClause/ElseClause...
    OCTAVE_NODE(IfClause),       // kids[0] condition, kids[1] body (elseif too: `tok` is the keyword)
    OCTAVE_NODE(ElseClause),     // kids[0] body
    OCTAVE_NODE(Switch),         // kids[0] subject, then Case/Otherwise
    OCTAVE_NODE(Case),           // kids[0] label, kids[1] body
    OCTAVE_NODE(Otherwise),      // kids[0] body
    OCTAVE_NODE(While),          // kids[0] cond, kids[1] body
    OCTAVE_NODE(DoUntil),        // kids[0] body, kids[1] cond
    OCTAVE_NODE(For),            // kids[0] lhs, kids[1] range, kids[2] body, [kids[3] parfor max workers]
    OCTAVE_NODE(Try),            // kids[0] body, [kids[1] Catch]
    OCTAVE_NODE(Catch),          // kids[0] body; `name` = identifier node (-1 if none)
    OCTAVE_NODE(Unwind),         // kids[0] body, kids[1] cleanup
    OCTAVE_NODE(Spmd),           // kids[0] body
    OCTAVE_NODE(Decl),           // global/persistent; kids: DeclElt
    OCTAVE_NODE(DeclElt),        // `name`; kids[0] initializer (optional)
    OCTAVE_NODE(Jump),           // break / continue / return (`tok`)
    OCTAVE_NODE(Function),       // `name` node, kids[0] ParamList (in), kids[1] ParamList (out), kids[2] body;
                    // nested functions are statements of the body
    OCTAVE_NODE(ParamList),      // kids: Identifier/Tilde/DeclElt
    OCTAVE_NODE(ArgumentsBlock), // kids: ArgValidation...
    OCTAVE_NODE(ArgValidation),  // kids[0] name, then size/class/validators/default
    OCTAVE_NODE(Classdef),       // `name` identifier; kids: Attr..., Superclass..., blocks
    OCTAVE_NODE(ClassBlock),     // properties/methods/events/enumeration; `tok` is the keyword; kids: items
    OCTAVE_NODE(Property),       // kids[0] name identifier, rest validation/default
    OCTAVE_NODE(Attr),           // kids[0] identifier, [kids[1] value]
    OCTAVE_NODE(Superclass),     // `tok` FqIdent
    OCTAVE_NODE(EnumItem),       // kids[0] name, kids[1..] args
    OCTAVE_NODE(MethodDecl),     // external method signature
    // expressions
    OCTAVE_NODE(Identifier),     // tok
    OCTAVE_NODE(Number),         // tok
    OCTAVE_NODE(String),         // tok
    OCTAVE_NODE(Colon),          // magic ':' as an argument
    OCTAVE_NODE(Tilde),          // magic '~'
    OCTAVE_NODE(End),            // `end` inside an index
    OCTAVE_NODE(Matrix),         // kids: Row
    OCTAVE_NODE(Cell),           // kids: Row
    OCTAVE_NODE(Row),            // kids: elements
    OCTAVE_NODE(Paren),          // kids[0]
    OCTAVE_NODE(Prefix),         // `op` token; kids[0]
    OCTAVE_NODE(Postfix),        // `op` token; kids[0]
    OCTAVE_NODE(Binary),         // `op` token; kids[0], kids[1]
    OCTAVE_NODE(Range),          // kids: base, [increment], limit (2 or 3)
    OCTAVE_NODE(Index),          // kids[0] object, kids[1..] args; `op` is the '(' or '{' token
    OCTAVE_NODE(Field),          // kids[0] object; `tok` is the StructElt name
    OCTAVE_NODE(DynField),       // kids[0] object, kids[1] the field expression
    OCTAVE_NODE(AnonFcn),        // kids[0] ParamList, kids[1] body
    OCTAVE_NODE(FcnHandle),      // tok
    OCTAVE_NODE(MetaQuery),      // tok
    OCTAVE_NODE(SuperclassRef),  // tok
};
#undef OCTAVE_NODE

typedef struct OctaveAstChildren {
    int *items;
    size_t len, cap;
#ifdef __cplusplus
    bool empty() const { return len == 0; }
    size_t size() const { return len; }
    const int *begin() const { return items; }
    const int *end() const { return len ? items + len : items; }
    const int *data() const { return items; }
    int back() const { return items[len - 1]; }
    int operator[](size_t i) const { return items[i]; }
#endif
} OctaveAstChildren;

typedef struct OctaveAstNode {
    OctaveNodeKind kind;
    int first, last;
    int tok, op, sep, name;
    bool explicit_end;
    OctaveAstChildren kids;
} OctaveAstNode;

typedef ARRAY(OctaveAstNode) OctaveAst;

#ifdef __cplusplus
extern "C" {
#endif

int octave_ast_add(OctaveAst *ast, OctaveNodeKind kind, int first);
void octave_ast_add_child(OctaveAst *ast, int parent, int child);
void octave_ast_remove_first_child(OctaveAst *ast, int parent);
void octave_ast_free(OctaveAst *ast);
/** Copies the tree into an empty destination. */
void octave_ast_clone(OctaveAst *destination, const OctaveAst *source);

#ifdef __cplusplus
}
#endif

#endif
