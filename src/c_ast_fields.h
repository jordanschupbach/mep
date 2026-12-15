#ifndef MEP_C_AST_FIELDS_H
#define MEP_C_AST_FIELDS_H

#include "base/str.h"

// Positions are zero-based physical lines and byte columns.
typedef struct CPos {
    int line;
    int col;
} CPos;

typedef enum CNodeKind {
    C_AST_NODE_TranslationUnit,
    // Declarations
    C_AST_NODE_FunctionDef,   // name, type = return type, params[], body[] = the compound statement's statements
    C_AST_NODE_Declaration,   // kids[] = Declarator; also carries a RecordDecl/EnumDecl kid for `struct S { ... } x;`
    C_AST_NODE_Declarator,    // name, type, kids[0] = initializer (optional), params[] for a function declarator
    C_AST_NODE_Param,         // name (possibly empty), type
    C_AST_NODE_RecordDecl,    // str_value = "struct"/"union", name = tag (possibly empty), body[] = Field
    C_AST_NODE_Field,         // name, type, kids[0] = bit-field width (optional)
    C_AST_NODE_EnumDecl,      // name = tag (possibly empty), body[] = Enumerator
    C_AST_NODE_Enumerator,    // name, kids[0] = value (optional)
    C_AST_NODE_StaticAssert,  // kids[0] = condition, kids[1] = message (optional)
    C_AST_NODE_MacroDecl,     // a file-scope `IDENT(...)` that is a macro invocation, not a declaration
    // Statements
    C_AST_NODE_CompoundStmt,  // body[]
    C_AST_NODE_IfStmt,        // kids[0] = condition, body[0] = then, orelse[0] = else (optional)
    C_AST_NODE_WhileStmt,     // kids[0] = condition, body[0]
    C_AST_NODE_DoStmt,        // body[0], kids[0] = condition
    C_AST_NODE_ForStmt,       // kids[0] = init (a DeclStmt or expression or Placeholder), kids[1] = condition,
                   // kids[2] = increment, body[0]
    C_AST_NODE_SwitchStmt,    // kids[0] = subject, body[0]
    C_AST_NODE_CaseStmt,      // kids[0] = value, kids[1] = range end for GNU `case 1 ... 5`, body[0] = statement
    C_AST_NODE_DefaultStmt,   // body[0]
    C_AST_NODE_LabelStmt,     // name, body[0]
    C_AST_NODE_GotoStmt,      // name (empty for a GNU computed goto, whose target is kids[0])
    C_AST_NODE_ReturnStmt,    // kids[0] = value (optional)
    C_AST_NODE_BreakStmt,
    C_AST_NODE_ContinueStmt,
    C_AST_NODE_ExprStmt,   // kids[0]
    C_AST_NODE_EmptyStmt,  // a bare `;`
    C_AST_NODE_DeclStmt,   // kids[0] = Declaration
    C_AST_NODE_AsmStmt,    // name = the whole `asm(...)` text, unparsed on purpose
    // Expressions
    C_AST_NODE_Ident,    // name
    C_AST_NODE_Number,   // name = literal text
    C_AST_NODE_CharLit,  // name = literal text
    C_AST_NODE_StrLit,   // name = raw literal text (all concatenated pieces), str_value = decoded bytes
    C_AST_NODE_Call,     // kids[0] = callee, kids[1..] = arguments
    C_AST_NODE_Member,   // kids[0] = object, name = member (`.`)
    C_AST_NODE_Arrow,    // kids[0] = object, name = member (`->`)
    C_AST_NODE_Index,    // kids[0] = array, kids[1] = subscript
    C_AST_NODE_Unary,    // name = operator text; str_value = "post" for `x++`/`x--`
    C_AST_NODE_Binary,   // name = operator text, kids[0], kids[1]
    C_AST_NODE_Assign,   // name = operator text ("=", "+=", ...), kids[0] = target, kids[1] = value
    C_AST_NODE_Conditional,      // kids[0] = condition, kids[1] = then (may be Placeholder for GNU `a ?: b`), kids[2] = else
    C_AST_NODE_Cast,             // kids[0] = TypeName, kids[1] = operand
    C_AST_NODE_SizeOfExpr,       // kids[0]
    C_AST_NODE_SizeOfType,       // kids[0] = TypeName
    C_AST_NODE_AlignOf,          // kids[0] = TypeName
    C_AST_NODE_CompoundLiteral,  // kids[0] = TypeName, kids[1] = InitList
    C_AST_NODE_InitList,         // kids[]
    C_AST_NODE_Designator,       // name = ".field", or kids[0] = index expression; kids.back() = the value
    C_AST_NODE_Comma,            // kids[0], kids[1]
    C_AST_NODE_Paren,            // kids[0] -- kept, because `if ((x = f()))` is how you say "I meant this"
    C_AST_NODE_StmtExpr,         // GNU `({ ... })`: body[]
    C_AST_NODE_Generic,          // C11 `_Generic`: kids[0] = controlling expression, kids[1..] = GenericAssoc
    C_AST_NODE_GenericAssoc,     // kids[0] = TypeName (absent for `default`), kids[1] = value
    C_AST_NODE_TypeName,         // a type in a cast, sizeof, compound literal or _Generic; carries `type`
    C_AST_NODE_Placeholder,      // an omitted slot, or an expression this parser could not read
} CNodeKind;

// Storage class and qualifier flags, as a bit set on CNode::flags.
typedef enum CNodeFlags {
    C_AST_FLAG_Static = 1u << 0,
    C_AST_FLAG_Extern = 1u << 1,
    C_AST_FLAG_Inline = 1u << 2,
    C_AST_FLAG_Typedef = 1u << 3,
    C_AST_FLAG_Register = 1u << 4,
    C_AST_FLAG_ThreadLocal = 1u << 5,
    C_AST_FLAG_Noreturn = 1u << 6,
    C_AST_FLAG_Const = 1u << 7,
    C_AST_FLAG_Volatile = 1u << 8,
    // The declarator carries `__attribute__((unused))` / `((used))` /
    // `((cleanup(...)))`, i.e. the author already said not to ask.
    C_AST_FLAG_AttrUnused = 1u << 9,
    // A `struct`/`union`/`enum` definition that is this declaration's own
    // reason to exist (`struct S { int x; };` with no declarator).
    C_AST_FLAG_TagOnly = 1u << 10,
    // A declarator whose parameter list was written K&R style.
    C_AST_FLAG_KandR = 1u << 11,
    C_AST_FLAG_AttrFallthrough = 1u << 12,
} CNodeFlags;

typedef struct CAstTypeFields {
    int pointers;
    int array_dims;
    bool is_function;
    bool is_const;
    bool is_volatile;
    bool is_struct;
} CAstTypeFields;

#ifdef __cplusplus
extern "C" {
#endif

bool c_ast_position_less(CPos a, CPos b);
bool c_ast_type_is_void(const CAstTypeFields *type, StrView base);

#ifdef __cplusplus
}
#endif
#endif
