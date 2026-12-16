#pragma once
// Derived from rustc 1.97.1 (MIT OR Apache-2.0). Text and node arrays
// borrow the parse arena unless the API specifies otherwise.
#include "rust_lex.h"
#include "rust_ast_kinds.h"
#include "rust_parse_operator.h"
typedef uint8_t Mutability;
enum {Mutability_Not=0,Mutability_Mut=1};
typedef uint8_t Pinnedness;
enum {Pinnedness_Not=0,Pinnedness_Pinned=1};
typedef uint8_t SafetyKind;
enum {Safety_Default=0,Safety_Unsafe=1,Safety_Safe=2};
typedef uint8_t DefaultnessKind;
enum {Defaultness_Implicit=0,Defaultness_Default=1,Defaultness_Final=2};
typedef uint8_t CoroutineKindKind;
enum {CoroutineKind_None=0,CoroutineKind_Async=1,CoroutineKind_Gen=2,CoroutineKind_AsyncGen=3};
typedef uint8_t StrStyle;
enum {StrStyle_Cooked=0,StrStyle_Raw=1};
typedef uint8_t ExternKind;
enum {Extern_None=0,Extern_Implicit=1,Extern_Explicit=2};
typedef uint8_t AttrStyle;
enum {AttrStyle_Outer=0,AttrStyle_Inner=1};
typedef uint8_t DelimKind;
enum {DelimKind_Paren=0,DelimKind_Brace=1,DelimKind_Bracket=2};
typedef uint8_t AttrArgsKind;
enum {AttrArgs_Empty=0,AttrArgs_Delimited=1,AttrArgs_Eq=2};
typedef uint8_t GenericArgKind;
enum {GenericArg_Lifetime=0,GenericArg_Type=1,GenericArg_Const=2};
typedef uint8_t GenericArgsKind;
enum {GenericArgs_AngleBracketed=0,GenericArgs_Parenthesized=1,GenericArgs_ParenthesizedElided=2};
typedef uint8_t BoundPolarityKind;
enum {BoundPolarityKind_Positive=0,BoundPolarityKind_Negative=1,BoundPolarityKind_Maybe=2};
typedef uint8_t BoundConstnessKind;
enum {BoundConstnessKind_Never=0,BoundConstnessKind_Always=1,BoundConstnessKind_Maybe=2};
typedef uint8_t GenericBoundKind;
enum {GenericBound_Trait=0,GenericBound_Outlives=1,GenericBound_Use=2};
typedef uint8_t GenericParamKind;
enum {GenericParam_Lifetime=0,GenericParam_Type=1,GenericParam_Const=2};
typedef uint8_t WherePredicateKind;
enum {WherePredicate_Bound=0,WherePredicate_Region=1,WherePredicate_Eq=2};
typedef uint8_t TyKind;
typedef uint8_t RangeEndKind;
enum {RangeEndKind_Excluded=0,RangeEndKind_IncludedDotDotDot=1,RangeEndKind_IncludedDotDotEq=2};
typedef uint8_t TyPatKind;
enum {TyPat_Range=0,TyPat_NotNull=1,TyPat_Or=2,TyPat_Err=3};
typedef uint8_t PatKind;
typedef uint8_t PatRest;
enum {PatRest_None=0,PatRest_Rest=1,PatRest_Recovered=2};
typedef uint8_t BinOpKind;
typedef uint8_t AssignOpKind;
typedef uint8_t UnOp;
typedef uint8_t BorrowKind;
enum {BorrowKind_Ref=0,BorrowKind_Raw=1,BorrowKind_Pin=2};
typedef uint8_t RangeLimits;
typedef uint8_t CaptureBy;
enum {CaptureBy_Ref=0,CaptureBy_Value=1,CaptureBy_Use=2};
typedef uint8_t Movability;
enum {Movability_Movable=0,Movability_Static=1};
typedef uint8_t MatchKind;
enum {MatchKind_Prefix=0,MatchKind_Postfix=1};
typedef uint8_t YieldKind;
enum {YieldKind_Prefix=0,YieldKind_Postfix=1};
typedef uint8_t ForLoopKind;
enum {ForLoopKind_For=0,ForLoopKind_ForAwait=1};
typedef uint8_t GenBlockKind;
enum {GenBlockKind_Async=0,GenBlockKind_Gen=1,GenBlockKind_AsyncGen=2};
typedef uint8_t UnsafeBinderCastKind;
enum {UnsafeBinderCastKind_Wrap=0,UnsafeBinderCastKind_Unwrap=1};
typedef uint8_t BlockCheckMode;
enum {BlockCheckMode_Default=0,BlockCheckMode_Unsafe=1};
typedef uint8_t ExprKind;
typedef uint8_t StructRestKind;
enum {StructRestKind_None=0,StructRestKind_Base=1,StructRestKind_Rest=2,StructRestKind_NoneWithError=3};
typedef uint8_t StmtKind;
typedef uint8_t MacStmtStyle;
enum {MacStmtStyle_Semicolon=0,MacStmtStyle_Braces=1,MacStmtStyle_NoBraces=2};
typedef uint8_t LocalKind;
enum {LocalKind_Decl=0,LocalKind_Init=1,LocalKind_InitElse=2};
typedef uint8_t VisibilityKind;
enum {Visibility_Public=0,Visibility_Restricted=1,Visibility_Inherited=2};
typedef uint8_t VariantDataKind;
enum {VariantData_Struct=0,VariantData_Tuple=1,VariantData_Unit=2};
typedef uint8_t UseTreeKind;
enum {UseTree_Simple=0,UseTree_Nested=1,UseTree_Glob=2};
typedef uint8_t ItemKind;
typedef uint8_t ItemContext;
enum {ItemContext_Free=0,ItemContext_Trait=1,ItemContext_Impl=2,ItemContext_Foreign=3};
typedef struct Ident Ident;
typedef struct Lifetime Lifetime;
typedef struct Label Label;
typedef struct Safety Safety;
typedef struct Constness Constness;
typedef struct Defaultness Defaultness;
typedef struct CoroutineKind CoroutineKind;
typedef struct StrLit StrLit;
typedef struct Extern Extern;
typedef struct FnHeader FnHeader;
typedef struct Lit Lit;
typedef struct DelimArgs DelimArgs;
typedef struct MacCall MacCall;
typedef struct AttrArgs AttrArgs;
typedef struct Attribute Attribute;
typedef struct PathSegment PathSegment;
typedef struct Path Path;
typedef struct QSelf QSelf;
typedef struct AnonConst AnonConst;
typedef struct FnRetTy FnRetTy;
typedef struct GenericArg GenericArg;
typedef struct AssocItemConstraint AssocItemConstraint;
typedef struct AngleBracketedArg AngleBracketedArg;
typedef struct GenericArgs GenericArgs;
typedef struct TraitBoundModifiers TraitBoundModifiers;
typedef struct PolyTraitRef PolyTraitRef;
typedef struct PreciseCapturingArg PreciseCapturingArg;
typedef struct GenericBound GenericBound;
typedef struct GenericParam GenericParam;
typedef struct WhereClause WhereClause;
typedef struct WherePredicate WherePredicate;
typedef struct Generics Generics;
typedef struct FnPtrTy FnPtrTy;
typedef struct Ty Ty;
typedef struct TyPat TyPat;
typedef struct PatField PatField;
typedef struct Pat Pat;
typedef struct ExprField ExprField;
typedef struct Guard Guard;
typedef struct Arm Arm;
typedef struct ClosureBinder ClosureBinder;
typedef struct Closure Closure;
typedef struct Expr Expr;
typedef struct Local Local;
typedef struct MacCallStmt MacCallStmt;
typedef struct Stmt Stmt;
typedef struct Block Block;
typedef struct Param Param;
typedef struct FnDecl FnDecl;
typedef struct FnSig FnSig;
typedef struct FnContract FnContract;
typedef struct Visibility Visibility;
typedef struct ImplRestriction ImplRestriction;
typedef struct FieldDef FieldDef;
typedef struct VariantData VariantData;
typedef struct Variant Variant;
typedef struct UseTree UseTree;
typedef struct DelegationSuffix DelegationSuffix;
typedef struct Item Item;
typedef struct Crate Crate;
typedef ARRAY(PathSegment) PathSegmentVec;
typedef ARRAY(AngleBracketedArg) AngleBracketedArgVec;
typedef ARRAY(Ty *) TyPtrVec;
typedef ARRAY(GenericParam *) GenericParamPtrVec;
typedef ARRAY(PreciseCapturingArg) PreciseCapturingArgVec;
typedef ARRAY(WherePredicate *) WherePredicatePtrVec;
typedef ARRAY(TyPat *) TyPatPtrVec;
typedef ARRAY(PatField) PatFieldVec;
typedef ARRAY(Pat *) PatPtrVec;
typedef ARRAY(Expr *) ExprPtrVec;
typedef ARRAY(Arm) ArmVec;
typedef ARRAY(Ident) IdentVec;
typedef ARRAY(ExprField) ExprFieldVec;
typedef ARRAY(Stmt *) StmtPtrVec;
typedef ARRAY(Param *) ParamPtrVec;
typedef ARRAY(FieldDef *) FieldDefPtrVec;
typedef ARRAY(UseTree *) UseTreePtrVec;
typedef ARRAY(Item *) ItemPtrVec;
typedef ARRAY(Variant *) VariantPtrVec;
typedef ARRAY(DelegationSuffix) DelegationSuffixVec;
typedef ARRAY(Attribute) AttrVec;
typedef ARRAY(GenericBound) GenericBounds;
struct Ident {
StrView name;
Span span;
bool raw;
};
struct Lifetime {
Ident ident;
};
struct Label {
Ident ident;
};
struct Safety {
SafetyKind kind;
Span span;
};
struct Constness {
bool yes;
Span span;
};
struct Defaultness {
DefaultnessKind kind;
Span span;
};
struct CoroutineKind {
CoroutineKindKind kind;
Span span;
};
struct StrLit {
StrView symbol;
StrView suffix;
StrStyle style;
uint8_t n_hashes;
Span span;
};
struct Extern {
ExternKind kind;
StrLit abi;
Span span;
};
struct FnHeader {
Constness constness;
CoroutineKind coroutine_kind;
Safety safety;
Extern ext;
};
struct Lit {
LitKind kind;
StrView symbol;
StrView suffix;
uint8_t n_hashes;
Span span;
};
struct DelimArgs {
DelimKind delim;
Span open;
Span close;
uint32_t tok_lo;
uint32_t tok_hi;
};
struct MacCall {
Path * path;
DelimArgs args;
};
struct AttrArgs {
AttrArgsKind kind;
DelimArgs delim;
Span eq_span;
Expr * expr;
};
struct Attribute {
AttrStyle style;
Span span;
bool is_doc_comment;
CommentKind comment_kind;
StrView doc;
Safety unsafety;
Path * path;
AttrArgs args;
};
struct PathSegment {
Ident ident;
GenericArgs * args;
};
struct Path {
Span span;
PathSegmentVec segments;
};
struct QSelf {
Ty * ty;
Span path_span;
size_t position;
};
struct AnonConst {
Expr * value;
bool direct;
};
struct FnRetTy {
Ty * ty;
Span span;
};
struct GenericArg {
GenericArgKind kind;
Lifetime lifetime;
Ty * ty;
AnonConst konst;
};
struct AssocItemConstraint {
Ident ident;
GenericArgs * gen_args;
bool is_equality;
Ty * term_ty;
AnonConst term_const;
GenericBounds * bounds;
Span span;
};
struct AngleBracketedArg {
bool is_constraint;
GenericArg arg;
AssocItemConstraint * constraint;
};
struct GenericArgs {
GenericArgsKind kind;
Span span;
AngleBracketedArgVec args;
TyPtrVec inputs;
Span inputs_span;
FnRetTy output;
};
struct TraitBoundModifiers {
BoundConstnessKind constness;
Span constness_span;
bool async_;
Span async_span;
BoundPolarityKind polarity;
Span polarity_span;
};
struct PolyTraitRef {
GenericParamPtrVec bound_generic_params;
TraitBoundModifiers modifiers;
Path * trait_ref;
Span span;
bool parens;
};
struct PreciseCapturingArg {
bool is_lifetime;
Lifetime lifetime;
Path * path;
};
struct GenericBound {
GenericBoundKind kind;
PolyTraitRef trait;
Lifetime lifetime;
PreciseCapturingArgVec use_args;
Span use_span;
};
struct GenericParam {
GenericParamKind kind;
Ident ident;
AttrVec attrs;
GenericBounds bounds;
Ty * default_ty;
Ty * const_ty;
Span const_span;
AnonConst * const_default;
bool has_colon;
Span colon_span;
};
struct WhereClause {
bool has_where_token;
WherePredicatePtrVec predicates;
Span span;
};
struct WherePredicate {
WherePredicateKind kind;
AttrVec attrs;
Span span;
GenericParamPtrVec bound_generic_params;
Ty * bounded_ty;
GenericBounds bounds;
Lifetime lifetime;
Ty * lhs_ty;
Ty * rhs_ty;
};
struct Generics {
GenericParamPtrVec params;
WhereClause where_clause;
Span span;
};
struct FnPtrTy {
Safety safety;
Extern ext;
GenericParamPtrVec generic_params;
FnDecl * decl;
Span decl_span;
};
struct Ty {
TyKind kind;
Span span;
Ty * inner;
AnonConst len;
Mutability mutbl;
bool has_lifetime;
Lifetime lifetime;
FnPtrTy * fn_ptr;
GenericParamPtrVec generic_params;
TyPtrVec elems;
QSelf * qself;
Path * path;
GenericBounds bounds;
bool dyn_syntax;
MacCall * mac;
TyPat * pat;
bool has_variant;
Ident variant;
Ident field;
};
struct TyPat {
TyPatKind kind;
Span span;
AnonConst * start;
AnonConst * end;
RangeEndKind range_end;
Span range_end_span;
TyPatPtrVec alts;
};
struct PatField {
Ident ident;
Pat * pat;
bool is_shorthand;
AttrVec attrs;
Span span;
};
struct Pat {
PatKind kind;
Span span;
bool by_ref;
Mutability by_ref_mutbl;
Pinnedness pinned;
Mutability mutbl;
Ident ident;
Pat * sub;
QSelf * qself;
Path * path;
PatFieldVec fields;
PatRest rest;
Span rest_span;
PatPtrVec elems;
Expr * expr;
Expr * range_lo;
Expr * range_hi;
RangeEndKind range_end;
Span range_end_span;
Guard * guard;
MacCall * mac;
};
struct ExprField {
AttrVec attrs;
Span span;
Ident ident;
Expr * expr;
bool is_shorthand;
};
struct Guard {
Expr * cond;
Span span_with_leading_if;
};
struct Arm {
AttrVec attrs;
Pat * pat;
Guard * guard;
Expr * body;
Span span;
bool has_comma;
};
struct ClosureBinder {
bool present;
Span span;
GenericParamPtrVec generic_params;
};
struct Closure {
ClosureBinder binder;
CaptureBy capture;
Span capture_kw;
Constness constness;
CoroutineKind coroutine_kind;
Movability movability;
FnDecl * fn_decl;
Expr * body;
Span fn_decl_span;
Span fn_arg_span;
};
struct Expr {
ExprKind kind;
Span span;
AttrVec attrs;
Expr * lhs;
Expr * rhs;
ExprPtrVec exprs;
BinOpKind binop;
AssignOpKind assignop;
UnOp unop;
Span op_span;
Lit lit;
Ty * ty;
Pat * pat;
Block * block;
bool has_label;
Label label;
Span kw_span;
ForLoopKind for_kind;
MatchKind match_kind;
ArmVec arms;
Closure * closure;
CaptureBy capture;
GenBlockKind gen_kind;
RangeLimits limits;
QSelf * qself;
Path * path;
PathSegment seg;
Ident ident;
Span method_span;
BorrowKind borrow;
Mutability mutbl;
IdentVec fields;
MacCall * mac;
ExprFieldVec struct_fields;
StructRestKind rest;
Span rest_span;
AnonConst anon_const;
YieldKind yield_kind;
UnsafeBinderCastKind binder_cast;
bool recovered;
};
struct Local {
bool is_super;
Span super_span;
Pat * pat;
Ty * ty;
bool has_colon;
Span colon_span;
LocalKind kind;
Expr * init;
Block * els;
Span span;
AttrVec attrs;
};
struct MacCallStmt {
MacCall * mac;
MacStmtStyle style;
AttrVec attrs;
};
struct Stmt {
StmtKind kind;
Span span;
Local * local;
Item * item;
Expr * expr;
MacCallStmt * mac;
};
struct Block {
StmtPtrVec stmts;
BlockCheckMode rules;
Span span;
};
struct Param {
AttrVec attrs;
Ty * ty;
Pat * pat;
Span span;
};
struct FnDecl {
ParamPtrVec inputs;
FnRetTy output;
};
struct FnSig {
FnHeader header;
FnDecl * decl;
Span span;
};
struct FnContract {
Expr * requires_;
Expr * ensures;
};
struct Visibility {
VisibilityKind kind;
Span span;
Path * path;
bool shorthand;
};
struct ImplRestriction {
bool restricted;
Path * path;
bool shorthand;
Span span;
};
struct FieldDef {
AttrVec attrs;
Span span;
Visibility vis;
Safety safety;
bool has_ident;
Ident ident;
Ty * ty;
AnonConst * default_;
};
struct VariantData {
VariantDataKind kind;
FieldDefPtrVec fields;
bool recovered;
};
struct Variant {
AttrVec attrs;
Span span;
Visibility vis;
Ident ident;
VariantData data;
AnonConst * disr_expr;
};
struct UseTree {
UseTreeKind kind;
Path * prefix;
bool has_rename;
Ident rename;
UseTreePtrVec items;
Span nested_span;
Span glob_span;
Span span;
};
struct DelegationSuffix {
Ident ident;
bool has_rename;
Ident rename;
};
struct Item {
ItemKind kind;
ItemContext ctx;
AttrVec attrs;
Span span;
Visibility vis;
Ident ident;
Generics generics;
Defaultness defaultness;
Safety safety;
Constness constness;
Mutability mutbl;
Ty * ty;
Expr * expr;
bool type_const;
bool has_orig_name;
Ident orig_name;
UseTree * use_tree;
FnSig sig;
Block * body;
FnContract * contract;
bool mod_inline;
Span mod_inner_span;
bool had_parse_error;
ItemPtrVec items;
Span extern_span;
bool has_abi;
StrLit abi;
GenericBounds bounds;
WhereClause after_where_clause;
VariantPtrVec variants;
VariantData data;
ImplRestriction impl_restriction;
bool is_auto;
bool of_trait;
bool negative;
Span negative_span;
Path * trait_ref;
MacCall * mac;
DelimArgs macro_body;
bool macro_rules;
QSelf * qself;
Path * path;
bool has_rename;
Ident rename;
bool glob;
Span glob_span;
DelegationSuffixVec suffixes;
};
struct Crate {
AttrVec attrs;
ItemPtrVec items;
Span inner_span;
};
#define INIT_Lit {.kind=RUST_LIT_Err}
#define INIT_GenericArg {.kind=GenericArg_Type}
#define INIT_AssocItemConstraint {.is_equality=true}
#define INIT_AngleBracketedArg {.arg={.kind=GenericArg_Type}}
#define INIT_GenericParam {.kind=GenericParam_Type}
#define INIT_Ty {.kind=RUST_AST_TY_Err}
#define INIT_TyPat {.kind=TyPat_Err}
#define INIT_Pat {.kind=RUST_AST_PAT_Err}
#define INIT_Expr {.kind=RUST_AST_EXPR_Err,.lit={.kind=RUST_LIT_Err}}
#define INIT_MacCallStmt {.style=MacStmtStyle_NoBraces}
#define INIT_Stmt {.kind=RUST_AST_STMT_Empty}
#define INIT_Visibility {.kind=Visibility_Inherited}
#define INIT_FieldDef {.vis={.kind=Visibility_Inherited}}
#define INIT_VariantData {.kind=VariantData_Unit}
#define INIT_Variant {.vis={.kind=Visibility_Inherited},.data={.kind=VariantData_Unit}}
#define INIT_Item {.kind=RUST_AST_ITEM_MacCall,.vis={.kind=Visibility_Inherited},.data={.kind=VariantData_Unit}}
bool ident_empty(const Ident *self);
Span delim_args_span(const DelimArgs *self);
bool fn_ret_ty_is_default(const FnRetTy *self);
Span item_span_with_attributes(const Item *self);
Span generic_bound_span(const GenericBound *self);
Span generic_param_span(const GenericParam *self);
bool param_is_self(const Param *self);
bool fn_decl_c_variadic(const FnDecl *self);
