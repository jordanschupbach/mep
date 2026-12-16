#pragma once
// Crystal 1.19 syntax nodes. All child lists and text live in the parse arena.
#include "crystal_syntax.h"
#include "crystal_ast_storage.h"
typedef enum { CR_PUBLIC, CR_PROTECTED, CR_PRIVATE } CrVisibility;
typedef enum { CR_EXP_NONE, CR_EXP_PAREN, CR_EXP_BEGIN } CrExpressionsKeyword;
typedef enum { CR_SUFFIX_NONE, CR_SUFFIX_QUESTION, CR_SUFFIX_ASTERISK, CR_SUFFIX_BRACKET } CrGenericSuffix;
typedef struct CrNode CrNode;
typedef ARRAY(CrNode *) CrNodes;
typedef struct {
    CrNode *first, *second;
} CrEntry;
typedef struct {
    StrView first;
    CrNode *second;
} CrNamedEntry;
typedef struct {
    int first;
    CrNode *second;
} CrUnpack;
typedef ARRAY(CrEntry) CrEntries;
typedef ARRAY(CrNamedEntry) CrNamedEntries;
typedef ARRAY(CrUnpack) CrUnpacks;

struct CrNode {
    CrystalNodeKind kind;
    CrLocation location;     // own location (may be unknown: see Loc())
    CrLocation end_location; // own end location (see EndLoc())
    CrLocation name_location;
    CrLocation else_location;
    CrLocation ensure_location;

    StrView name;          // Var/Call/Def/... name
    StrView value;         // literal value / string / op / text / constraint / real_name
    StrView external_name; // Arg
    StrView doc;
    bool has_doc;

    uint32_t ch;
    CrystalNumberKind number_kind;
    bool bool_value;
    unsigned regex_options;
    CrystalTokenKind magic;
    CrVisibility visibility;
    CrVisibility modifier;
    CrExpressionsKeyword keyword;
    CrGenericSuffix suffix;

    int splat_index; // -1: nil
    int block_arity; // -1: nil
    int heredoc_indent;
    int name_size_; // Call's cached name size (-1: compute)

    // Flags (only meaningful on the kinds that have them).
    bool global;      // Call, Path, ProcPointer
    bool exclusive;   // RangeLiteral
    bool ternary;     // If
    bool is_abstract; // Def, ClassDef
    bool is_struct;   // ClassDef
    bool macro_def;   // Def
    bool calls_super, calls_initialize, calls_previous_def, uses_block_arg,
        assigns_special_var;                      // Def
    bool nil_check;                               // IsA
    bool exhaustive;                              // When, Case
    bool has_parentheses;                         // Call, Yield
    bool args_in_brackets;                        // Call
    bool expansion;                               // Call
    bool varargs;                                 // FunDef
    bool output;                                  // MacroExpression
    bool is_unless;                               // MacroIf
    bool implicit;                                // ExceptionHandler
    bool suffix_;                                 // ExceptionHandler
    bool is_union;                                // CStructOrUnionDef
    bool volatile_, alignstack, intel, can_throw; // Asm
    bool has_exps;       // nilable `exps` present (Rescue types, ProcNotation inputs, MacroVar exps...)
    bool has_exps2;      // Asm inputs
    bool has_names;      // nilable `names` present (type_vars, free_vars, clobbers)
    bool has_name;       // Rescue name
    bool has_real_name;  // ExternalVar
    bool has_named_args; // Call/Generic/Annotation named_args non-nil
    bool has_of;         // HashLiteral of

    // Children.
    CrNode *obj;
    CrNode *exp;
    CrNode *cond;
    CrNode *then_;
    CrNode *else_;
    CrNode *body;
    CrNode *target;
    CrNode *value_node;
    CrNode *left;  // And/Or left, RangeLiteral from, OffsetOf type
    CrNode *right; // And/Or right, RangeLiteral to, ProcNotation output, Cast to, IsA const, OffsetOf offset
    CrNode *block;
    CrNode *block_arg;
    CrNode *receiver;
    CrNode *return_type;
    CrNode *restriction; // Arg restriction, TypeDef/ExternalVar type_spec, EnumDef base_type
    CrNode *default_value;
    CrNode *superclass;
    CrNode *of;
    CrNode *name_node; // ArrayLiteral/HashLiteral name, ClassDef/ModuleDef/... name, Generic name, Include
    CrNode *scope;
    CrNode *ensure_;
    CrNode *double_splat;
    CrNode *def_;
    CrNode *var;
    CrNode *declared_type;
    CrNode *of_key, *of_value; // HashLiteral of

    CrNodes exps;
    CrNodes exps2;
    CrNodes args;
    CrNodes named_args;
    CrNodes annotations; // Arg parsed_annotations
    bool has_annotations;
    CrStrings names;
    CrEntries entries;            // HashLiteral
    CrNamedEntries named_entries; // NamedTupleLiteral
    CrUnpacks unpacks;            // Block (index -> Expressions)
    bool has_unpacks;
};
typedef struct {
    Arena arena;
    size_t count;
} CrAst;
CrNode *cr_make(CrAst *ast, CrystalNodeKind kind);
CrLocation cr_loc(const CrNode *n);
CrLocation cr_end_loc(const CrNode *n);
int cr_name_size(CrNode *n);
void cr_assign_doc(CrNode *n, bool has, StrView text);
void cr_set_visibility(CrNode *n, CrVisibility visibility);
Str cr_dump_ast(const CrNode *root);
static inline bool cr_has_args(const CrNode *n) {
    if (n->kind == CRYSTAL_NODE_Call)
        return n->args.len || n->has_named_args || n->block_arg;
    return (n->kind == CRYSTAL_NODE_Def || n->kind == CRYSTAL_NODE_Macro || n->kind == CRYSTAL_NODE_ProcPointer ||
            n->kind == CRYSTAL_NODE_Block) &&
           n->args.len;
}
static inline bool cr_binary(const CrNode *n) { return n->kind == CRYSTAL_NODE_And || n->kind == CRYSTAL_NODE_Or; }
static inline bool cr_control(const CrNode *n) {
    return n->kind == CRYSTAL_NODE_Return || n->kind == CRYSTAL_NODE_Break || n->kind == CRYSTAL_NODE_Next;
}
static inline bool cr_special(const CrNode *n) { return n->name.len && n->name.ptr[0] == '$'; }
static inline void cr_set_doc(CrNode *n, CrToken t) {
    if (t.has_doc) {
        n->has_doc = true;
        n->doc = t.doc;
    }
}
