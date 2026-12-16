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

typedef GoToken GoAstToken;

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

#define GO_AST_LIST_TYPE(Name) typedef struct Name { GoAstList list_; } Name;
GO_AST_LIST_TYPE(GoAstNodeArray)
GO_AST_LIST_TYPE(GoAstCommentArray)
GO_AST_LIST_TYPE(GoAstCommentGroupArray)
GO_AST_LIST_TYPE(GoAstFieldArray)
GO_AST_LIST_TYPE(GoAstIdentArray)
GO_AST_LIST_TYPE(GoAstImportSpecArray)
#undef GO_AST_LIST_TYPE

struct GoAstComment {
    GoAstHeader header;
    GoAstPos Slash;
    GoAstText Text;  // with the comment markers; CRs removed as go/scanner does
};

struct GoAstCommentGroup {
    GoAstHeader header;
    GoAstCommentArray List;
};

struct GoAstField {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstIdentArray Names;
    GoAstNode *Type;
    GoAstBasicLit *Tag;
    GoAstCommentGroup *Comment;
};

struct GoAstFieldList {
    GoAstHeader header;
    GoAstPos Opening;
    GoAstFieldArray List;
    GoAstPos Closing;
};

struct GoAstBadExpr {
    GoAstHeader header;
    GoAstPos From, To;
};

struct GoAstIdent {
    GoAstHeader header;
    GoAstPos NamePos;
    GoAstText Name;
};

struct GoAstEllipsis {
    GoAstHeader header;
    GoAstPos Ellipsis_;
    GoAstNode *Elt;
};

struct GoAstBasicLit {
    GoAstHeader header;
    GoAstPos ValuePos;
    GoAstPos ValueEnd;
    GoAstToken Kind;
    GoAstText Value;
};

struct GoAstFuncLit {
    GoAstHeader header;
    GoAstFuncType *Type;
    GoAstBlockStmt *Body;
};

struct GoAstCompositeLit {
    GoAstHeader header;
    GoAstNode *Type;
    GoAstPos Lbrace;
    GoAstNodeArray Elts;
    GoAstPos Rbrace;
    bool Incomplete;
};

struct GoAstParenExpr {
    GoAstHeader header;
    GoAstPos Lparen;
    GoAstNode *X;
    GoAstPos Rparen;
};

struct GoAstSelectorExpr {
    GoAstHeader header;
    GoAstNode *X;
    GoAstIdent *Sel;
};

struct GoAstIndexExpr {
    GoAstHeader header;
    GoAstNode *X;
    GoAstPos Lbrack;
    GoAstNode *Index;
    GoAstPos Rbrack;
};

struct GoAstIndexListExpr {
    GoAstHeader header;
    GoAstNode *X;
    GoAstPos Lbrack;
    GoAstNodeArray Indices;
    GoAstPos Rbrack;
};

struct GoAstSliceExpr {
    GoAstHeader header;
    GoAstNode *X;
    GoAstPos Lbrack;
    GoAstNode *Low, *High, *Max;
    bool Slice3;
    GoAstPos Rbrack;
};

struct GoAstTypeAssertExpr {
    GoAstHeader header;
    GoAstNode *X;
    GoAstPos Lparen;
    GoAstNode *Type;  // nullptr: x.(type)
    GoAstPos Rparen;
};

struct GoAstCallExpr {
    GoAstHeader header;
    GoAstNode *Fun;
    GoAstPos Lparen;
    GoAstNodeArray Args;
    GoAstPos Ellipsis;
    GoAstPos Rparen;
};

struct GoAstStarExpr {
    GoAstHeader header;
    GoAstPos Star;
    GoAstNode *X;
};

struct GoAstUnaryExpr {
    GoAstHeader header;
    GoAstPos OpPos;
    GoAstToken Op;
    GoAstNode *X;
};

struct GoAstBinaryExpr {
    GoAstHeader header;
    GoAstNode *X;
    GoAstPos OpPos;
    GoAstToken Op;
    GoAstNode *Y;
};

struct GoAstKeyValueExpr {
    GoAstHeader header;
    GoAstNode *Key;
    GoAstPos Colon;
    GoAstNode *Value;
};

struct GoAstArrayType {
    GoAstHeader header;
    GoAstPos Lbrack;
    GoAstNode *Len;  // nullptr: slice; Ellipsis: [...]T
    GoAstNode *Elt;
};

struct GoAstStructType {
    GoAstHeader header;
    GoAstPos Struct;
    GoAstFieldList *Fields;
    bool Incomplete;
};

struct GoAstFuncType {
    GoAstHeader header;
    GoAstPos Func;
    GoAstFieldList *TypeParams;
    GoAstFieldList *Params;
    GoAstFieldList *Results;
};

struct GoAstInterfaceType {
    GoAstHeader header;
    GoAstPos Interface;
    GoAstFieldList *Methods;
    bool Incomplete;
};

struct GoAstMapType {
    GoAstHeader header;
    GoAstPos Map;
    GoAstNode *Key, *Value;
};

struct GoAstChanType {
    GoAstHeader header;
    GoAstPos Begin;
    GoAstPos Arrow;
    int Dir;
    GoAstNode *Value;
};

struct GoAstBadStmt {
    GoAstHeader header;
    GoAstPos From, To;
};

struct GoAstDeclStmt {
    GoAstHeader header;
    GoAstNode *Decl;
};

struct GoAstEmptyStmt {
    GoAstHeader header;
    GoAstPos Semicolon;
    bool Implicit;
};

struct GoAstLabeledStmt {
    GoAstHeader header;
    GoAstIdent *Label;
    GoAstPos Colon;
    GoAstNode *Stmt;
};

struct GoAstExprStmt {
    GoAstHeader header;
    GoAstNode *X;
};

struct GoAstSendStmt {
    GoAstHeader header;
    GoAstNode *Chan;
    GoAstPos Arrow;
    GoAstNode *Value;
};

struct GoAstIncDecStmt {
    GoAstHeader header;
    GoAstNode *X;
    GoAstPos TokPos;
    GoAstToken Tok_;
};

struct GoAstAssignStmt {
    GoAstHeader header;
    GoAstNodeArray Lhs;
    GoAstPos TokPos;
    GoAstToken Tok_;
    GoAstNodeArray Rhs;
};

struct GoAstGoStmt {
    GoAstHeader header;
    GoAstPos Go;
    GoAstCallExpr *Call;
};

struct GoAstDeferStmt {
    GoAstHeader header;
    GoAstPos Defer;
    GoAstCallExpr *Call;
};

struct GoAstReturnStmt {
    GoAstHeader header;
    GoAstPos Return;
    GoAstNodeArray Results;
};

struct GoAstBranchStmt {
    GoAstHeader header;
    GoAstPos TokPos;
    GoAstToken Tok_;
    GoAstIdent *Label;
};

struct GoAstBlockStmt {
    GoAstHeader header;
    GoAstPos Lbrace;
    GoAstNodeArray List;
    GoAstPos Rbrace;
};

struct GoAstIfStmt {
    GoAstHeader header;
    GoAstPos If;
    GoAstNode *Init;
    GoAstNode *Cond;
    GoAstBlockStmt *Body;
    GoAstNode *Else;
};

struct GoAstCaseClause {
    GoAstHeader header;
    GoAstPos Case;
    GoAstNodeArray List;  // empty: default
    GoAstPos Colon;
    GoAstNodeArray Body;
};

struct GoAstSwitchStmt {
    GoAstHeader header;
    GoAstPos Switch;
    GoAstNode *Init;
    GoAstNode *Tag;
    GoAstBlockStmt *Body;
};

struct GoAstTypeSwitchStmt {
    GoAstHeader header;
    GoAstPos Switch;
    GoAstNode *Init;
    GoAstNode *Assign;
    GoAstBlockStmt *Body;
};

struct GoAstCommClause {
    GoAstHeader header;
    GoAstPos Case;
    GoAstNode *Comm;  // nullptr: default
    GoAstPos Colon;
    GoAstNodeArray Body;
};

struct GoAstSelectStmt {
    GoAstHeader header;
    GoAstPos Select;
    GoAstBlockStmt *Body;
};

struct GoAstForStmt {
    GoAstHeader header;
    GoAstPos For;
    GoAstNode *Init, *Cond, *Post;
    GoAstBlockStmt *Body;
};

struct GoAstRangeStmt {
    GoAstHeader header;
    GoAstPos For;
    GoAstNode *Key, *Value;
    GoAstPos TokPos;
    GoAstToken Tok_;  // ILLEGAL when Key =GO_AST_INIT(nullptr)
    GoAstPos Range;
    GoAstNode *X;
    GoAstBlockStmt *Body;
};

struct GoAstImportSpec {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstIdent *Name;
    GoAstBasicLit *Path;
    GoAstCommentGroup *Comment;
    GoAstPos EndPos;
};

struct GoAstValueSpec {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstIdentArray Names;
    GoAstNode *Type;
    GoAstNodeArray Values;
    GoAstCommentGroup *Comment;
};

struct GoAstTypeSpec {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstIdent *Name;
    GoAstFieldList *TypeParams;
    GoAstPos Assign;
    GoAstNode *Type;
    GoAstCommentGroup *Comment;
};

struct GoAstBadDecl {
    GoAstHeader header;
    GoAstPos From, To;
};

struct GoAstGenDecl {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstPos TokPos;
    GoAstToken Tok_;
    GoAstPos Lparen;
    GoAstNodeArray Specs;
    GoAstPos Rparen;
};

struct GoAstFuncDecl {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstFieldList *Recv;
    GoAstIdent *Name;
    GoAstFuncType *Type;
    GoAstBlockStmt *Body;
};

struct GoAstFile {
    GoAstHeader header;
    GoAstCommentGroup *Doc;
    GoAstPos Package;
    GoAstIdent *Name;
    GoAstNodeArray Decls;
    GoAstPos FileStart, FileEnd;
    GoAstImportSpecArray Imports;
    GoAstCommentGroupArray Comments;
};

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

#endif
