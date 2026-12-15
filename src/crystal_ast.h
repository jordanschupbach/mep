#pragma once

// The Crystal AST: the node classes of the Crystal compiler's
// src/compiler/crystal/syntax/ast.cr (Crystal 1.19), as one tagged C++
// struct. A node's `kind` is its Crystal class; the fields below are the
// classes' instance variables, shared where several classes have one of
// the same meaning (each kind's comment in NodeKind says which it uses).
// Nodes live in an Ast arena and point at each other.
//
// Locations follow the original's getters: a node with no location of its
// own may report a child's (Expressions' first expression's; the
// end_location of an Assign is its value's, and so on) -- see Loc() and
// EndLoc().
//
// Crystal is Apache-2.0 licensed; this is a derived work (see
// crystal_syntax.h).

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "crystal_syntax.h"
#include "crystal_ast_storage.h"

namespace crystal {

enum class NodeKind : uint8_t {
    Nop = CRYSTAL_NODE_Nop,
    Expressions = CRYSTAL_NODE_Expressions,          // exps, keyword
    NilLiteral = CRYSTAL_NODE_NilLiteral,
    BoolLiteral = CRYSTAL_NODE_BoolLiteral,          // bool_value
    NumberLiteral = CRYSTAL_NODE_NumberLiteral,        // value, number_kind
    CharLiteral = CRYSTAL_NODE_CharLiteral,          // ch
    StringLiteral = CRYSTAL_NODE_StringLiteral,        // value
    StringInterpolation = CRYSTAL_NODE_StringInterpolation,  // exps, heredoc_indent
    SymbolLiteral = CRYSTAL_NODE_SymbolLiteral,        // value
    ArrayLiteral = CRYSTAL_NODE_ArrayLiteral,         // exps (elements), of, name_node (name)
    HashLiteral = CRYSTAL_NODE_HashLiteral,          // entries, of_key/of_value (has_of), name_node
    NamedTupleLiteral = CRYSTAL_NODE_NamedTupleLiteral,    // named_entries
    RangeLiteral = CRYSTAL_NODE_RangeLiteral,         // from (left), to (right), exclusive
    RegexLiteral = CRYSTAL_NODE_RegexLiteral,         // value_node (value), regex_options
    TupleLiteral = CRYSTAL_NODE_TupleLiteral,         // exps (elements)
    Var = CRYSTAL_NODE_Var,                  // name, doc
    Block = CRYSTAL_NODE_Block,                // exps (args), body, splat_index, unpacks
    Call = CRYSTAL_NODE_Call,                 // obj, name, args, block, block_arg, named_args, name_location, global...
    NamedArgument = CRYSTAL_NODE_NamedArgument,        // name, value_node (value)
    If = CRYSTAL_NODE_If,                   // cond, then_, else_, ternary, else_location
    Unless = CRYSTAL_NODE_Unless,               // cond, then_, else_, else_location
    Assign = CRYSTAL_NODE_Assign,               // target, value_node (value), doc
    OpAssign = CRYSTAL_NODE_OpAssign,             // target, op (value), value_node, name_location
    MultiAssign = CRYSTAL_NODE_MultiAssign,          // exps (targets), exps2 (values)
    InstanceVar = CRYSTAL_NODE_InstanceVar,          // name
    ReadInstanceVar = CRYSTAL_NODE_ReadInstanceVar,      // obj, name
    ClassVar = CRYSTAL_NODE_ClassVar,             // name
    Global = CRYSTAL_NODE_Global,               // name
    And = CRYSTAL_NODE_And,                  // left, right
    Or = CRYSTAL_NODE_Or,                   // left, right
    Arg = CRYSTAL_NODE_Arg,                  // name, external_name, default_value, restriction, doc, annotations
    ProcNotation = CRYSTAL_NODE_ProcNotation,         // exps (inputs; has_inputs), output (right)
    Def = CRYSTAL_NODE_Def,                  // free_vars (names; has_names), receiver, name, args, double_splat, body, block_arg,
                          // return_type, block_arity, name_location, splat_index, doc, visibility, flags...
    Macro = CRYSTAL_NODE_Macro,                // name, args, body, double_splat, block_arg, name_location, splat_index, doc, visibility
    Not = CRYSTAL_NODE_Not,                  // exp
    PointerOf = CRYSTAL_NODE_PointerOf,            // exp
    SizeOf = CRYSTAL_NODE_SizeOf,               // exp
    InstanceSizeOf = CRYSTAL_NODE_InstanceSizeOf,       // exp
    AlignOf = CRYSTAL_NODE_AlignOf,              // exp
    InstanceAlignOf = CRYSTAL_NODE_InstanceAlignOf,      // exp
    Out = CRYSTAL_NODE_Out,                  // exp
    OffsetOf = CRYSTAL_NODE_OffsetOf,             // left (offsetof_type), right (offset)
    VisibilityModifier = CRYSTAL_NODE_VisibilityModifier,   // modifier, exp, doc
    IsA = CRYSTAL_NODE_IsA,                  // obj, const_ (right), nil_check
    RespondsTo = CRYSTAL_NODE_RespondsTo,           // obj, name
    Require = CRYSTAL_NODE_Require,              // value (string)
    When = CRYSTAL_NODE_When,                 // exps (conds), body, exhaustive
    Case = CRYSTAL_NODE_Case,                 // cond, exps (whens), else_, exhaustive
    Select = CRYSTAL_NODE_Select,               // exps (whens), else_
    ImplicitObj = CRYSTAL_NODE_ImplicitObj,
    Path = CRYSTAL_NODE_Path,                 // names, global, visibility
    ClassDef = CRYSTAL_NODE_ClassDef,             // name_node (Path), body, superclass, names (type_vars; has_names), name_location, doc,
                          // splat_index, abstract, struct, visibility
    ModuleDef = CRYSTAL_NODE_ModuleDef,            // name_node, body, names (type_vars), splat_index, name_location, doc, visibility
    AnnotationDef = CRYSTAL_NODE_AnnotationDef,        // name_node, doc, name_location
    While = CRYSTAL_NODE_While,                // cond, body
    Until = CRYSTAL_NODE_Until,                // cond, body
    Generic = CRYSTAL_NODE_Generic,              // name_node, exps (type_vars), named_args, suffix
    TypeDeclaration = CRYSTAL_NODE_TypeDeclaration,      // doc, var, declared_type, value_node
    UninitializedVar = CRYSTAL_NODE_UninitializedVar,     // var, declared_type
    Rescue = CRYSTAL_NODE_Rescue,               // body, exps (types; has_exps), name (has_name)
    ExceptionHandler = CRYSTAL_NODE_ExceptionHandler,     // body, exps (rescues; has_exps), else_, ensure_, implicit, suffix, else_location,
                          // ensure_location
    ProcLiteral = CRYSTAL_NODE_ProcLiteral,          // def_
    ProcPointer = CRYSTAL_NODE_ProcPointer,          // obj, name, args, global
    Union = CRYSTAL_NODE_Union,                // exps (types)
    Self = CRYSTAL_NODE_Self,
    Return = CRYSTAL_NODE_Return,               // exp
    Break = CRYSTAL_NODE_Break,                // exp
    Next = CRYSTAL_NODE_Next,                 // exp
    Yield = CRYSTAL_NODE_Yield,                // exps, scope, has_parentheses
    Include = CRYSTAL_NODE_Include,              // name_node
    Extend = CRYSTAL_NODE_Extend,               // name_node
    LibDef = CRYSTAL_NODE_LibDef,               // name_node, doc, body, name_location, visibility
    FunDef = CRYSTAL_NODE_FunDef,               // name, args, return_type, body, real_name, doc, varargs, name_location
    TypeDef = CRYSTAL_NODE_TypeDef,              // name, doc, type_spec (restriction), name_location
    CStructOrUnionDef = CRYSTAL_NODE_CStructOrUnionDef,    // name, doc, body, union
    EnumDef = CRYSTAL_NODE_EnumDef,              // name_node, exps (members), base_type (restriction), doc, visibility
    ExternalVar = CRYSTAL_NODE_ExternalVar,          // name, doc, type_spec (restriction), real_name (has_real_name)
    Alias = CRYSTAL_NODE_Alias,                // name_node, value_node, doc, visibility
    Metaclass = CRYSTAL_NODE_Metaclass,            // name_node
    Cast = CRYSTAL_NODE_Cast,                 // obj, to (right)
    NilableCast = CRYSTAL_NODE_NilableCast,          // obj, to (right)
    TypeOf = CRYSTAL_NODE_TypeOf,               // exps
    Annotation = CRYSTAL_NODE_Annotation,           // path (name_node), args, named_args, doc
    MacroExpression = CRYSTAL_NODE_MacroExpression,      // exp, output
    MacroLiteral = CRYSTAL_NODE_MacroLiteral,         // value
    MacroVerbatim = CRYSTAL_NODE_MacroVerbatim,        // exp
    MacroIf = CRYSTAL_NODE_MacroIf,              // cond, then_, else_, is_unless
    MacroFor = CRYSTAL_NODE_MacroFor,             // exps (vars), exp, body
    MacroVar = CRYSTAL_NODE_MacroVar,             // name, exps (has_exps)
    Underscore = CRYSTAL_NODE_Underscore,
    Splat = CRYSTAL_NODE_Splat,                // exp
    DoubleSplat = CRYSTAL_NODE_DoubleSplat,          // exp
    MagicConstant = CRYSTAL_NODE_MagicConstant,        // magic
    Asm = CRYSTAL_NODE_Asm,                  // value (text), exps (outputs; has_exps), exps2 (inputs; has_exps2), names (clobbers;
                          // has_names), volatile_, alignstack, intel, can_throw
    AsmOperand = CRYSTAL_NODE_AsmOperand,           // value (constraint), exp
};

/** @brief The Crystal class name of a kind ("Call", "StringInterpolation"...). */
const char *NodeKindName(NodeKind k);

enum class Visibility : uint8_t { Public, Protected, Private };
enum class ExpressionsKeyword : uint8_t { None, Paren, Begin };
enum class GenericSuffix : uint8_t { None, Question, Asterisk, Bracket };

// Regex::CompileOptions bits the parser sets.
constexpr unsigned kRegexIgnoreCase = CRYSTAL_REGEX_IGNORE_CASE;
constexpr unsigned kRegexMultiline = CRYSTAL_REGEX_MULTILINE;  // MULTILINE | DOTALL in Crystal's PCRE2 options
constexpr unsigned kRegexExtended = CRYSTAL_REGEX_EXTENDED;

struct Node {
    NodeKind kind = NodeKind::Nop;
    Location location;      // own location (may be unknown: see Loc())
    Location end_location;  // own end location (see EndLoc())
    Location name_location;
    Location else_location;
    Location ensure_location;

    std::string name;           // Var/Call/Def/... name
    std::string value;          // literal value / string / op / text / constraint / real_name
    std::string external_name;  // Arg
    std::string doc;
    bool has_doc = false;

    char32_t ch = 0;
    NumberKind number_kind = NumberKind::I32;
    bool bool_value = false;
    unsigned regex_options = 0;
    Tok magic = Tok::EOF_;
    Visibility visibility = Visibility::Public;
    Visibility modifier = Visibility::Public;
    ExpressionsKeyword keyword = ExpressionsKeyword::None;
    GenericSuffix suffix = GenericSuffix::None;

    int splat_index = -1;  // -1: nil
    int block_arity = -1;  // -1: nil
    int heredoc_indent = 0;
    int name_size_ = -1;  // Call's cached name size (-1: compute)

    // Flags (only meaningful on the kinds that have them).
    bool global = false;       // Call, Path, ProcPointer
    bool exclusive = false;    // RangeLiteral
    bool ternary = false;      // If
    bool is_abstract = false;  // Def, ClassDef
    bool is_struct = false;    // ClassDef
    bool macro_def = false;    // Def
    bool calls_super = false, calls_initialize = false, calls_previous_def = false, uses_block_arg = false,
         assigns_special_var = false;  // Def
    bool nil_check = false;            // IsA
    bool exhaustive = false;           // When, Case
    bool has_parentheses = false;      // Call, Yield
    bool args_in_brackets = false;     // Call
    bool expansion = false;            // Call
    bool varargs = false;              // FunDef
    bool output = true;                // MacroExpression
    bool is_unless = false;            // MacroIf
    bool implicit = false;             // ExceptionHandler
    bool suffix_ = false;              // ExceptionHandler
    bool is_union = false;             // CStructOrUnionDef
    bool volatile_ = false, alignstack = false, intel = false, can_throw = false;  // Asm
    bool has_exps = false;   // nilable `exps` present (Rescue types, ProcNotation inputs, MacroVar exps...)
    bool has_exps2 = false;  // Asm inputs
    bool has_names = false;  // nilable `names` present (type_vars, free_vars, clobbers)
    bool has_name = false;   // Rescue name
    bool has_real_name = false;  // ExternalVar
    bool has_named_args = false;  // Call/Generic/Annotation named_args non-nil
    bool has_of = false;          // HashLiteral of

    // Children.
    Node *obj = nullptr;
    Node *exp = nullptr;
    Node *cond = nullptr;
    Node *then_ = nullptr;
    Node *else_ = nullptr;
    Node *body = nullptr;
    Node *target = nullptr;
    Node *value_node = nullptr;
    Node *left = nullptr;   // And/Or left, RangeLiteral from, OffsetOf type
    Node *right = nullptr;  // And/Or right, RangeLiteral to, ProcNotation output, Cast to, IsA const, OffsetOf offset
    Node *block = nullptr;
    Node *block_arg = nullptr;
    Node *receiver = nullptr;
    Node *return_type = nullptr;
    Node *restriction = nullptr;  // Arg restriction, TypeDef/ExternalVar type_spec, EnumDef base_type
    Node *default_value = nullptr;
    Node *superclass = nullptr;
    Node *of = nullptr;
    Node *name_node = nullptr;  // ArrayLiteral/HashLiteral name, ClassDef/ModuleDef/... name, Generic name, Include
    Node *scope = nullptr;
    Node *ensure_ = nullptr;
    Node *double_splat = nullptr;
    Node *def_ = nullptr;
    Node *var = nullptr;
    Node *declared_type = nullptr;
    Node *of_key = nullptr, *of_value = nullptr;  // HashLiteral of

    std::vector<Node *> exps;
    std::vector<Node *> exps2;
    std::vector<Node *> args;
    std::vector<Node *> named_args;
    std::vector<Node *> annotations;  // Arg parsed_annotations
    bool has_annotations = false;
    std::vector<std::string> names;
    std::vector<std::pair<Node *, Node *>> entries;              // HashLiteral
    std::vector<std::pair<std::string, Node *>> named_entries;  // NamedTupleLiteral
    std::map<int, Node *> unpacks;                               // Block (index -> Expressions)
    bool has_unpacks = false;

    bool is(NodeKind k) const { return kind == k; }
    bool is_binary_op() const { return kind == NodeKind::And || kind == NodeKind::Or; }
    bool is_unary_expression() const {
        return crystal_ast_is_unary(static_cast<CrystalNodeKind>(kind));
    }
    bool is_control_expression() const {
        return kind == NodeKind::Return || kind == NodeKind::Break || kind == NodeKind::Next;
    }
    /** @brief SpecialVar#special_var?: `$~`, `$?`. */
    bool special_var() const { return !name.empty() && name[0] == '$'; }
    /** @brief Call#has_any_args?. */
    bool has_any_args() const {
        if (kind == NodeKind::Call) return !args.empty() || has_named_args || block_arg;
        if (kind == NodeKind::Def || kind == NodeKind::Macro || kind == NodeKind::ProcPointer || kind == NodeKind::Block)
            return !args.empty();
        return false;
    }
    void set_doc(const Token &t) {
        if (t.has_doc) {
            has_doc = true;
            doc = t.doc_string();
        }
    }
    /** @brief ASTNode#doc= for the kinds that keep a doc comment. */
    void assign_doc(bool has, const std::string &d);
    /** @brief ASTNode#visibility= for the kinds that have one (Assign forwards to its target). */
    void set_visibility(Visibility v);
};

/** @brief ASTNode#location: the node's own, or for Expressions its first expression's. */
Location Loc(const Node *n);
/** @brief ASTNode#end_location, with the subclasses' fallbacks. */
Location EndLoc(const Node *n);
/** @brief The number of characters of the name (ASTNode#name_size). */
int NameSize(Node *n);

/** @brief Owns a parse's nodes. */
class Ast {
public:
    Ast() = default;
    ~Ast();
    Ast(const Ast&) = delete;
    Ast& operator=(const Ast&) = delete;
    Ast(Ast&& other) noexcept;
    Ast& operator=(Ast&& other) noexcept;

    Node* make(NodeKind kind);
    size_t size() const { return crystal_ast_storage_size(storage_); }

private:
    CrystalAstStorage* storage_ = nullptr;
};

/** @brief Prints a tree in tools/crystal_ast_dump.cr's format (the oracle the parser is checked against). */
std::string DumpAst(const Node *root);

}  // namespace crystal
