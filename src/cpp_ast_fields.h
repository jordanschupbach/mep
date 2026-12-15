#ifndef MEP_CPP_AST_FIELDS_H
#define MEP_CPP_AST_FIELDS_H

#include <stdbool.h>

// Positions use zero-based physical lines and byte columns.
typedef struct CppPos {
#ifdef __cplusplus
    int line = 0;
    int col = 0;
#else
    int line;
    int col;
#endif
} CppPos;

#ifdef __cplusplus
enum class CppNodeKind : int {
#define CPP_NODE_KIND(name) name
#else
typedef enum CppNodeKind {
#define CPP_NODE_KIND(name) CPP_NODE_##name
#endif
    CPP_NODE_KIND(TranslationUnit),
    // Declarations
    CPP_NODE_KIND(Namespace),       // name ("" = anonymous), body; str_value = "inline" when inline
    CPP_NODE_KIND(NamespaceAlias),  // name = alias, str_value = target
    CPP_NODE_KIND(UsingDirective),  // name = namespace named by `using namespace X;`
    CPP_NODE_KIND(UsingDecl),       // name = the last component, str_value = the whole qualified id
    CPP_NODE_KIND(UsingAlias),      // name = alias, kids[0] = aliased type
    CPP_NODE_KIND(Typedef),         // one node per declarator: name, kids[0] = type
    CPP_NODE_KIND(Class),           // name, str_value = "class"/"struct"/"union", bases, body
    CPP_NODE_KIND(Enum),            // name, body = Enumerator nodes; str_value = "enum"/"enum class"
    CPP_NODE_KIND(Enumerator),      // name, kids[0] = value (optional)
    CPP_NODE_KIND(Function),        // name, params, kids[0] = return type, kids[1..] = MemberInit, body (when defined)
    CPP_NODE_KIND(MemberInit),      // a constructor's `: member(args)`: name = member or base, kids[] = arguments
    CPP_NODE_KIND(Param),           // name, kids[0] = type, kids[1] = default argument
    CPP_NODE_KIND(Variable),        // name, kids[0] = type, kids[1] = initializer
    CPP_NODE_KIND(Field),           // a Variable inside a class body (same layout)
                     // Field and a class member Function both carry the
                     // access specifier they were declared under in
                     // `str_value` ("public"/"protected"/"private").
    CPP_NODE_KIND(BaseSpecifier),   // name = base class, str_value = access
    CPP_NODE_KIND(Access),          // name = "public"/"protected"/"private"
    CPP_NODE_KIND(LinkageSpec),     // name = "C"/"C++", body
    CPP_NODE_KIND(StaticAssert),    // kids[0] = condition, kids[1] = message (optional)
    CPP_NODE_KIND(TemplateDecl),    // only when the declaration under it would not parse;
                     // a parsed one carries its own `template_params`
    CPP_NODE_KIND(TemplateParam),   // name, str_value = "type"/"non-type"/"template", kids[0] = type/default
    CPP_NODE_KIND(Concept),         // name, kids[0] = constraint expression
    CPP_NODE_KIND(Friend),          // kids[0] = the befriended declaration
    CPP_NODE_KIND(ModuleDecl),      // name = module name, str_value = "module"/"export module"/"import"
    CPP_NODE_KIND(Attribute),       // name = the attribute's spelling, kept for hover
    CPP_NODE_KIND(Empty),           // a stray `;`
    // Statements
    CPP_NODE_KIND(Compound),   // body
    CPP_NODE_KIND(DeclStmt),   // kids[] = the declarations this statement introduces
    CPP_NODE_KIND(ExprStmt),   // kids[0] = expression
    CPP_NODE_KIND(If),         // kids[0] = init (optional), kids[1] = condition, body, orelse
    CPP_NODE_KIND(For),        // kids[0] = init, kids[1] = condition, kids[2] = increment, body
    CPP_NODE_KIND(RangeFor),   // kids[0] = init (optional), kids[1] = the loop declaration, kids[2] = range, body
    CPP_NODE_KIND(While),      // kids[0] = condition, body
    CPP_NODE_KIND(DoWhile),    // body, kids[0] = condition
    CPP_NODE_KIND(Switch),     // kids[0] = condition, body
    CPP_NODE_KIND(Case),       // kids[0] = value, body
    CPP_NODE_KIND(Default),    // body
    CPP_NODE_KIND(Return),     // kids[0] = value (optional)
    CPP_NODE_KIND(Break),
    CPP_NODE_KIND(Continue),
    CPP_NODE_KIND(Goto),   // name = label
    CPP_NODE_KIND(Label),  // name, body[0] = the labelled statement
    CPP_NODE_KIND(Try),    // body, handlers
    CPP_NODE_KIND(Catch),  // kids[0] = the exception declaration (a Param, or absent for `...`), body
    CPP_NODE_KIND(AsmStmt),
    CPP_NODE_KIND(CoReturn),  // kids[0] = value (optional)
    // Expressions
    CPP_NODE_KIND(Id),          // name = the last component, str_value = the whole qualified id
    CPP_NODE_KIND(Literal),     // name = the literal text; str_value = "number"/"string"/"char"/"bool"/"nullptr"
    CPP_NODE_KIND(Call),        // kids[0] = callee, kids[1..] = arguments
    CPP_NODE_KIND(Member),      // kids[0] = object, name = member, str_value = "."/"->"
    CPP_NODE_KIND(Subscript),   // kids[0] = object, kids[1..] = indices
    CPP_NODE_KIND(Unary),       // name = operator, str_value = "prefix"/"postfix", kids[0]
    CPP_NODE_KIND(Binary),      // name = operator, kids[0], kids[1]
    CPP_NODE_KIND(Conditional), // kids[0] = condition, kids[1] = then, kids[2] = else
    CPP_NODE_KIND(Cast),        // name = "static_cast"/"c-style"/..., kids[0] = type, kids[1] = operand
    CPP_NODE_KIND(New),         // kids[0] = type, kids[1..] = placement/constructor arguments
    CPP_NODE_KIND(Delete),      // kids[0] = operand, str_value = "[]" for `delete[]`
    CPP_NODE_KIND(Lambda),      // params, body, kids[0] = return type (optional); str_value = capture text
    CPP_NODE_KIND(SizeOf),      // name = "sizeof"/"alignof"/"decltype"/"typeid"/"noexcept", kids[0]
    CPP_NODE_KIND(This),
    CPP_NODE_KIND(InitList),    // kids[] = elements (a braced-init-list, designators included)
    CPP_NODE_KIND(Designator),  // name = the field, kids[0] = value
    CPP_NODE_KIND(Throw),       // kids[0] = value (optional)
    CPP_NODE_KIND(Fold),        // name = operator, kids[] = operands of a fold expression
    CPP_NODE_KIND(TypeExpr),    // a type used where an expression was expected (`sizeof(int)`)
    CPP_NODE_KIND(Paren),       // kids[0]; kept so `if ((a = b))` can be told from `if (a = b)`
    // Types
    CPP_NODE_KIND(Type),        // see CppNode::type_* below
    CPP_NODE_KIND(Placeholder), // an omitted slot, or an expression that would not parse
#undef CPP_NODE_KIND
#ifdef __cplusplus
};
#else
} CppNodeKind;
#endif

// Source ranges and scalar attributes shared by the C and C++ AST.
typedef struct CppNodeFields {
    CppNodeKind kind;
    CppPos start;
    CppPos end;
    // Hover, go to definition, and rename use this narrower name range.
    CppPos name_pos;
    CppPos name_end;
    int ptr_depth;  // number of dereference stars in the written type
    bool is_ref;    // either & or &&
    bool is_const;
    bool is_static;
    bool is_virtual;
    bool is_pure;      // `= 0`
    bool is_explicit;
    bool is_defaulted;  // `= default`
    bool is_deleted;    // `= delete`
    bool is_inline;
    bool is_constexpr;
    bool is_variadic;  // `...` in a parameter list or template pack
    bool is_definition;  // a class/function with a body, not just a declaration
    bool is_template;    // the declaration carries template parameters
    bool is_mutable;
    bool is_extern;
    bool is_override;
    bool is_noexcept;
} CppNodeFields;

#endif
