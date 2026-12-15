#ifndef MEP_GO_AST_NODES_H
#define MEP_GO_AST_NODES_H

// Go AST records, derived from go/ast. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_ast_list.h"
#include "go_ast_storage.h"
#include "go_ast_text.h"
#include "go_ast_walk.h"
#include "go_token.h"

/** @brief A borrowed pointer to any Go AST record, whose first member is GoAstHeader. */
typedef void GoAstNode;
typedef int GoAstPos;
typedef struct GoAstHeader { uint8_t kind; } GoAstHeader;

#ifdef __cplusplus
#include "go_ast_list_cxx.h"
typedef goast::Tok GoAstToken;
#define GO_AST_HEADER(name) GoAstHeader header{GO_AST_##name}; static constexpr GoAstNodeKind kKind = GO_AST_##name;
#define GO_AST_INIT(value) = value
#else
typedef GoToken GoAstToken;
#define GO_AST_HEADER(name) GoAstHeader header;
#define GO_AST_INIT(value)
#define GO_AST_LIST_METHODS(Name, T)
#endif

enum { GO_AST_SEND = 1, GO_AST_RECV = 2 };

typedef struct GoAstComment GoAstComment;
typedef struct GoAstCommentGroup GoAstCommentGroup;
typedef struct GoAstField GoAstField;
typedef struct GoAstFieldList GoAstFieldList;
typedef struct GoAstBadExpr GoAstBadExpr;
typedef struct GoAstIdent GoAstIdent;
typedef struct GoAstEllipsis GoAstEllipsis;
typedef struct GoAstBasicLit GoAstBasicLit;
typedef struct GoAstFuncLit GoAstFuncLit;
typedef struct GoAstCompositeLit GoAstCompositeLit;
typedef struct GoAstParenExpr GoAstParenExpr;
typedef struct GoAstSelectorExpr GoAstSelectorExpr;
typedef struct GoAstIndexExpr GoAstIndexExpr;
typedef struct GoAstIndexListExpr GoAstIndexListExpr;
typedef struct GoAstSliceExpr GoAstSliceExpr;
typedef struct GoAstTypeAssertExpr GoAstTypeAssertExpr;
typedef struct GoAstCallExpr GoAstCallExpr;
typedef struct GoAstStarExpr GoAstStarExpr;
typedef struct GoAstUnaryExpr GoAstUnaryExpr;
typedef struct GoAstBinaryExpr GoAstBinaryExpr;
typedef struct GoAstKeyValueExpr GoAstKeyValueExpr;
typedef struct GoAstArrayType GoAstArrayType;
typedef struct GoAstStructType GoAstStructType;
typedef struct GoAstFuncType GoAstFuncType;
typedef struct GoAstInterfaceType GoAstInterfaceType;
typedef struct GoAstMapType GoAstMapType;
typedef struct GoAstChanType GoAstChanType;
typedef struct GoAstBadStmt GoAstBadStmt;
typedef struct GoAstDeclStmt GoAstDeclStmt;
typedef struct GoAstEmptyStmt GoAstEmptyStmt;
typedef struct GoAstLabeledStmt GoAstLabeledStmt;
typedef struct GoAstExprStmt GoAstExprStmt;
typedef struct GoAstSendStmt GoAstSendStmt;
typedef struct GoAstIncDecStmt GoAstIncDecStmt;
typedef struct GoAstAssignStmt GoAstAssignStmt;
typedef struct GoAstGoStmt GoAstGoStmt;
typedef struct GoAstDeferStmt GoAstDeferStmt;
typedef struct GoAstReturnStmt GoAstReturnStmt;
typedef struct GoAstBranchStmt GoAstBranchStmt;
typedef struct GoAstBlockStmt GoAstBlockStmt;
typedef struct GoAstIfStmt GoAstIfStmt;
typedef struct GoAstCaseClause GoAstCaseClause;
typedef struct GoAstSwitchStmt GoAstSwitchStmt;
typedef struct GoAstTypeSwitchStmt GoAstTypeSwitchStmt;
typedef struct GoAstCommClause GoAstCommClause;
typedef struct GoAstSelectStmt GoAstSelectStmt;
typedef struct GoAstForStmt GoAstForStmt;
typedef struct GoAstRangeStmt GoAstRangeStmt;
typedef struct GoAstImportSpec GoAstImportSpec;
typedef struct GoAstValueSpec GoAstValueSpec;
typedef struct GoAstTypeSpec GoAstTypeSpec;
typedef struct GoAstBadDecl GoAstBadDecl;
typedef struct GoAstGenDecl GoAstGenDecl;
typedef struct GoAstFuncDecl GoAstFuncDecl;
typedef struct GoAstFile GoAstFile;

#define GO_AST_LIST_TYPE(Name, T) typedef struct Name { GoAstList list_; GO_AST_LIST_METHODS(Name, T) } Name;
GO_AST_LIST_TYPE(GoAstNodeArray, GoAstNode)
GO_AST_LIST_TYPE(GoAstCommentArray, GoAstComment)
GO_AST_LIST_TYPE(GoAstCommentGroupArray, GoAstCommentGroup)
GO_AST_LIST_TYPE(GoAstFieldArray, GoAstField)
GO_AST_LIST_TYPE(GoAstIdentArray, GoAstIdent)
GO_AST_LIST_TYPE(GoAstImportSpecArray, GoAstImportSpec)
#undef GO_AST_LIST_TYPE
#undef GO_AST_LIST_METHODS

struct GoAstComment {
    GO_AST_HEADER(Comment)
    GoAstPos Slash GO_AST_INIT(0);
    GoAstText Text;  // with the comment markers; CRs removed as go/scanner does
};

struct GoAstCommentGroup {
    GO_AST_HEADER(CommentGroup)
    GoAstCommentArray List;
};

struct GoAstField {
    GO_AST_HEADER(Field)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstIdentArray Names;
    GoAstNode *Type GO_AST_INIT(nullptr);
    GoAstBasicLit *Tag GO_AST_INIT(nullptr);
    GoAstCommentGroup *Comment GO_AST_INIT(nullptr);
};

struct GoAstFieldList {
    GO_AST_HEADER(FieldList)
    GoAstPos Opening GO_AST_INIT(0);
    GoAstFieldArray List;
    GoAstPos Closing GO_AST_INIT(0);
};

struct GoAstBadExpr {
    GO_AST_HEADER(BadExpr)
    GoAstPos From GO_AST_INIT(0), To GO_AST_INIT(0);
};

struct GoAstIdent {
    GO_AST_HEADER(Ident)
    GoAstPos NamePos GO_AST_INIT(0);
    GoAstText Name;
};

struct GoAstEllipsis {
    GO_AST_HEADER(Ellipsis)
    GoAstPos Ellipsis_ GO_AST_INIT(0);
    GoAstNode *Elt GO_AST_INIT(nullptr);
};

struct GoAstBasicLit {
    GO_AST_HEADER(BasicLit)
    GoAstPos ValuePos GO_AST_INIT(0);
    GoAstPos ValueEnd GO_AST_INIT(0);
    GoAstToken Kind GO_AST_INIT(goast::Tok::INT);
    GoAstText Value;
};

struct GoAstFuncLit {
    GO_AST_HEADER(FuncLit)
    GoAstFuncType *Type GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstCompositeLit {
    GO_AST_HEADER(CompositeLit)
    GoAstNode *Type GO_AST_INIT(nullptr);
    GoAstPos Lbrace GO_AST_INIT(0);
    GoAstNodeArray Elts;
    GoAstPos Rbrace GO_AST_INIT(0);
    bool Incomplete GO_AST_INIT(false);
};

struct GoAstParenExpr {
    GO_AST_HEADER(ParenExpr)
    GoAstPos Lparen GO_AST_INIT(0);
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos Rparen GO_AST_INIT(0);
};

struct GoAstSelectorExpr {
    GO_AST_HEADER(SelectorExpr)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstIdent *Sel GO_AST_INIT(nullptr);
};

struct GoAstIndexExpr {
    GO_AST_HEADER(IndexExpr)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos Lbrack GO_AST_INIT(0);
    GoAstNode *Index GO_AST_INIT(nullptr);
    GoAstPos Rbrack GO_AST_INIT(0);
};

struct GoAstIndexListExpr {
    GO_AST_HEADER(IndexListExpr)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos Lbrack GO_AST_INIT(0);
    GoAstNodeArray Indices;
    GoAstPos Rbrack GO_AST_INIT(0);
};

struct GoAstSliceExpr {
    GO_AST_HEADER(SliceExpr)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos Lbrack GO_AST_INIT(0);
    GoAstNode *Low GO_AST_INIT(nullptr), *High GO_AST_INIT(nullptr), *Max GO_AST_INIT(nullptr);
    bool Slice3 GO_AST_INIT(false);
    GoAstPos Rbrack GO_AST_INIT(0);
};

struct GoAstTypeAssertExpr {
    GO_AST_HEADER(TypeAssertExpr)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos Lparen GO_AST_INIT(0);
    GoAstNode *Type GO_AST_INIT(nullptr);  // nullptr: x.(type)
    GoAstPos Rparen GO_AST_INIT(0);
};

struct GoAstCallExpr {
    GO_AST_HEADER(CallExpr)
    GoAstNode *Fun GO_AST_INIT(nullptr);
    GoAstPos Lparen GO_AST_INIT(0);
    GoAstNodeArray Args;
    GoAstPos Ellipsis GO_AST_INIT(0);
    GoAstPos Rparen GO_AST_INIT(0);
};

struct GoAstStarExpr {
    GO_AST_HEADER(StarExpr)
    GoAstPos Star GO_AST_INIT(0);
    GoAstNode *X GO_AST_INIT(nullptr);
};

struct GoAstUnaryExpr {
    GO_AST_HEADER(UnaryExpr)
    GoAstPos OpPos GO_AST_INIT(0);
    GoAstToken Op GO_AST_INIT(goast::Tok::ILLEGAL);
    GoAstNode *X GO_AST_INIT(nullptr);
};

struct GoAstBinaryExpr {
    GO_AST_HEADER(BinaryExpr)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos OpPos GO_AST_INIT(0);
    GoAstToken Op GO_AST_INIT(goast::Tok::ILLEGAL);
    GoAstNode *Y GO_AST_INIT(nullptr);
};

struct GoAstKeyValueExpr {
    GO_AST_HEADER(KeyValueExpr)
    GoAstNode *Key GO_AST_INIT(nullptr);
    GoAstPos Colon GO_AST_INIT(0);
    GoAstNode *Value GO_AST_INIT(nullptr);
};

struct GoAstArrayType {
    GO_AST_HEADER(ArrayType)
    GoAstPos Lbrack GO_AST_INIT(0);
    GoAstNode *Len GO_AST_INIT(nullptr);  // nullptr: slice; Ellipsis: [...]T
    GoAstNode *Elt GO_AST_INIT(nullptr);
};

struct GoAstStructType {
    GO_AST_HEADER(StructType)
    GoAstPos Struct GO_AST_INIT(0);
    GoAstFieldList *Fields GO_AST_INIT(nullptr);
    bool Incomplete GO_AST_INIT(false);
};

struct GoAstFuncType {
    GO_AST_HEADER(FuncType)
    GoAstPos Func GO_AST_INIT(0);
    GoAstFieldList *TypeParams GO_AST_INIT(nullptr);
    GoAstFieldList *Params GO_AST_INIT(nullptr);
    GoAstFieldList *Results GO_AST_INIT(nullptr);
};

struct GoAstInterfaceType {
    GO_AST_HEADER(InterfaceType)
    GoAstPos Interface GO_AST_INIT(0);
    GoAstFieldList *Methods GO_AST_INIT(nullptr);
    bool Incomplete GO_AST_INIT(false);
};

struct GoAstMapType {
    GO_AST_HEADER(MapType)
    GoAstPos Map GO_AST_INIT(0);
    GoAstNode *Key GO_AST_INIT(nullptr), *Value GO_AST_INIT(nullptr);
};

struct GoAstChanType {
    GO_AST_HEADER(ChanType)
    GoAstPos Begin GO_AST_INIT(0);
    GoAstPos Arrow GO_AST_INIT(0);
    int Dir GO_AST_INIT(GO_AST_SEND | GO_AST_RECV);
    GoAstNode *Value GO_AST_INIT(nullptr);
};

struct GoAstBadStmt {
    GO_AST_HEADER(BadStmt)
    GoAstPos From GO_AST_INIT(0), To GO_AST_INIT(0);
};

struct GoAstDeclStmt {
    GO_AST_HEADER(DeclStmt)
    GoAstNode *Decl GO_AST_INIT(nullptr);
};

struct GoAstEmptyStmt {
    GO_AST_HEADER(EmptyStmt)
    GoAstPos Semicolon GO_AST_INIT(0);
    bool Implicit GO_AST_INIT(false);
};

struct GoAstLabeledStmt {
    GO_AST_HEADER(LabeledStmt)
    GoAstIdent *Label GO_AST_INIT(nullptr);
    GoAstPos Colon GO_AST_INIT(0);
    GoAstNode *Stmt GO_AST_INIT(nullptr);
};

struct GoAstExprStmt {
    GO_AST_HEADER(ExprStmt)
    GoAstNode *X GO_AST_INIT(nullptr);
};

struct GoAstSendStmt {
    GO_AST_HEADER(SendStmt)
    GoAstNode *Chan GO_AST_INIT(nullptr);
    GoAstPos Arrow GO_AST_INIT(0);
    GoAstNode *Value GO_AST_INIT(nullptr);
};

struct GoAstIncDecStmt {
    GO_AST_HEADER(IncDecStmt)
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstPos TokPos GO_AST_INIT(0);
    GoAstToken Tok_ GO_AST_INIT(goast::Tok::INC);
};

struct GoAstAssignStmt {
    GO_AST_HEADER(AssignStmt)
    GoAstNodeArray Lhs;
    GoAstPos TokPos GO_AST_INIT(0);
    GoAstToken Tok_ GO_AST_INIT(goast::Tok::ASSIGN);
    GoAstNodeArray Rhs;
};

struct GoAstGoStmt {
    GO_AST_HEADER(GoStmt)
    GoAstPos Go GO_AST_INIT(0);
    GoAstCallExpr *Call GO_AST_INIT(nullptr);
};

struct GoAstDeferStmt {
    GO_AST_HEADER(DeferStmt)
    GoAstPos Defer GO_AST_INIT(0);
    GoAstCallExpr *Call GO_AST_INIT(nullptr);
};

struct GoAstReturnStmt {
    GO_AST_HEADER(ReturnStmt)
    GoAstPos Return GO_AST_INIT(0);
    GoAstNodeArray Results;
};

struct GoAstBranchStmt {
    GO_AST_HEADER(BranchStmt)
    GoAstPos TokPos GO_AST_INIT(0);
    GoAstToken Tok_ GO_AST_INIT(goast::Tok::BREAK);
    GoAstIdent *Label GO_AST_INIT(nullptr);
};

struct GoAstBlockStmt {
    GO_AST_HEADER(BlockStmt)
    GoAstPos Lbrace GO_AST_INIT(0);
    GoAstNodeArray List;
    GoAstPos Rbrace GO_AST_INIT(0);
};

struct GoAstIfStmt {
    GO_AST_HEADER(IfStmt)
    GoAstPos If GO_AST_INIT(0);
    GoAstNode *Init GO_AST_INIT(nullptr);
    GoAstNode *Cond GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
    GoAstNode *Else GO_AST_INIT(nullptr);
};

struct GoAstCaseClause {
    GO_AST_HEADER(CaseClause)
    GoAstPos Case GO_AST_INIT(0);
    GoAstNodeArray List;  // empty: default
    GoAstPos Colon GO_AST_INIT(0);
    GoAstNodeArray Body;
};

struct GoAstSwitchStmt {
    GO_AST_HEADER(SwitchStmt)
    GoAstPos Switch GO_AST_INIT(0);
    GoAstNode *Init GO_AST_INIT(nullptr);
    GoAstNode *Tag GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstTypeSwitchStmt {
    GO_AST_HEADER(TypeSwitchStmt)
    GoAstPos Switch GO_AST_INIT(0);
    GoAstNode *Init GO_AST_INIT(nullptr);
    GoAstNode *Assign GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstCommClause {
    GO_AST_HEADER(CommClause)
    GoAstPos Case GO_AST_INIT(0);
    GoAstNode *Comm GO_AST_INIT(nullptr);  // nullptr: default
    GoAstPos Colon GO_AST_INIT(0);
    GoAstNodeArray Body;
};

struct GoAstSelectStmt {
    GO_AST_HEADER(SelectStmt)
    GoAstPos Select GO_AST_INIT(0);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstForStmt {
    GO_AST_HEADER(ForStmt)
    GoAstPos For GO_AST_INIT(0);
    GoAstNode *Init GO_AST_INIT(nullptr), *Cond GO_AST_INIT(nullptr), *Post GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstRangeStmt {
    GO_AST_HEADER(RangeStmt)
    GoAstPos For GO_AST_INIT(0);
    GoAstNode *Key GO_AST_INIT(nullptr), *Value GO_AST_INIT(nullptr);
    GoAstPos TokPos GO_AST_INIT(0);
    GoAstToken Tok_ GO_AST_INIT(goast::Tok::ILLEGAL);  // ILLEGAL when Key =GO_AST_INIT(nullptr)
    GoAstPos Range GO_AST_INIT(0);
    GoAstNode *X GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstImportSpec {
    GO_AST_HEADER(ImportSpec)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstIdent *Name GO_AST_INIT(nullptr);
    GoAstBasicLit *Path GO_AST_INIT(nullptr);
    GoAstCommentGroup *Comment GO_AST_INIT(nullptr);
    GoAstPos EndPos GO_AST_INIT(0);
};

struct GoAstValueSpec {
    GO_AST_HEADER(ValueSpec)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstIdentArray Names;
    GoAstNode *Type GO_AST_INIT(nullptr);
    GoAstNodeArray Values;
    GoAstCommentGroup *Comment GO_AST_INIT(nullptr);
};

struct GoAstTypeSpec {
    GO_AST_HEADER(TypeSpec)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstIdent *Name GO_AST_INIT(nullptr);
    GoAstFieldList *TypeParams GO_AST_INIT(nullptr);
    GoAstPos Assign GO_AST_INIT(0);
    GoAstNode *Type GO_AST_INIT(nullptr);
    GoAstCommentGroup *Comment GO_AST_INIT(nullptr);
};

struct GoAstBadDecl {
    GO_AST_HEADER(BadDecl)
    GoAstPos From GO_AST_INIT(0), To GO_AST_INIT(0);
};

struct GoAstGenDecl {
    GO_AST_HEADER(GenDecl)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstPos TokPos GO_AST_INIT(0);
    GoAstToken Tok_ GO_AST_INIT(goast::Tok::IMPORT);
    GoAstPos Lparen GO_AST_INIT(0);
    GoAstNodeArray Specs;
    GoAstPos Rparen GO_AST_INIT(0);
};

struct GoAstFuncDecl {
    GO_AST_HEADER(FuncDecl)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstFieldList *Recv GO_AST_INIT(nullptr);
    GoAstIdent *Name GO_AST_INIT(nullptr);
    GoAstFuncType *Type GO_AST_INIT(nullptr);
    GoAstBlockStmt *Body GO_AST_INIT(nullptr);
};

struct GoAstFile {
    GO_AST_HEADER(File)
    GoAstCommentGroup *Doc GO_AST_INIT(nullptr);
    GoAstPos Package GO_AST_INIT(0);
    GoAstIdent *Name GO_AST_INIT(nullptr);
    GoAstNodeArray Decls;
    GoAstPos FileStart GO_AST_INIT(0), FileEnd GO_AST_INIT(0);
    GoAstImportSpecArray Imports;
    GoAstCommentGroupArray Comments;
};

#undef GO_AST_HEADER
#undef GO_AST_INIT

#ifdef __cplusplus
#define GO_AST_NODE(name) static_assert(offsetof(GoAst##name, header) == 0);
#define GO_AST_ONE(field)
#define GO_AST_LIST(field)
#define GO_AST_END()
#include "go_ast_children.inc"
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END

extern "C" {
#endif

/** @brief Constructs a zero-initialized node with the kind-specific defaults. */
GoAstNode *go_ast_new_node(GoAstStorage *storage, GoAstNodeKind kind);
/** @brief Reads the kind of a borrowed node. NULL returns GO_AST_KIND_COUNT. */
GoAstNodeKind go_ast_node_kind(const GoAstNode *node);
/** @brief Whether an expression contains a type-only syntax form. */
bool go_ast_is_type_element(const GoAstNode *expr);
GoAstChildPart go_ast_read_child_field(GoAstNode *node, GoAstChildField field);
GoAstPos go_ast_node_start(const GoAstNode *node);
GoAstPos go_ast_node_end(const GoAstNode *node);
int go_ast_num_fields(const GoAstFieldList *fields);
const GoAstNode *go_ast_unparen(const GoAstNode *node);
/** @brief Returns the owned documentation text with markers and directives removed. */
Str go_ast_comment_group_text(const GoAstCommentGroup *group);

#ifdef __cplusplus
}
#endif
#endif
