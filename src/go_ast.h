#ifndef MEP_GO_AST_H
#define MEP_GO_AST_H

// Go's syntax tree, as go/ast defines it, for mep's own Go tools: the
// parser (go_parse.c, a port of go/scanner + go/parser), the formatter
// (go_printer.c, a port of go/printer) and the language server
// (go_lsp.cpp). The node kinds, their fields and their Pos()/End() rules
// are go/ast's, so the ported code reads like the original.
//
// Portions are a translation of Go's go/token and go/ast packages:
// Copyright 2009 The Go Authors. All rights reserved. Use of this source
// code is governed by a BSD-style license (the notice is in go_parse.c).
//
// Positions are go/token's: a Pos is a byte offset plus one in the single
// file being parsed (a FileSet holding just that file, base 1), and 0 is
// NoPos. Nodes live in the File's arena and are referred to by raw
// pointers; Expr, Stmt, Decl and Spec are all `Node *`.

#include "go_ast_nodes.h"

#ifdef __cplusplus
// --- C++ shim
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "go_token.h"

namespace goast {

using Pos = GoAstPos;
using Node = GoAstNode;
using AstText = GoAstText;
constexpr Pos NoPos = 0;
inline bool IsValid(Pos p) { return p != NoPos; }

enum class K : uint8_t {
#define GO_AST_NODE(name) name = GO_AST_##name,
#define GO_AST_ONE(field)
#define GO_AST_LIST(field)
#define GO_AST_END()
#include "go_ast_children.inc"
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END
};

using Comment = GoAstComment;
using CommentGroup = GoAstCommentGroup;
using Field = GoAstField;
using FieldList = GoAstFieldList;
using BadExpr = GoAstBadExpr;
using Ident = GoAstIdent;
using Ellipsis = GoAstEllipsis;
using BasicLit = GoAstBasicLit;
using FuncLit = GoAstFuncLit;
using CompositeLit = GoAstCompositeLit;
using ParenExpr = GoAstParenExpr;
using SelectorExpr = GoAstSelectorExpr;
using IndexExpr = GoAstIndexExpr;
using IndexListExpr = GoAstIndexListExpr;
using SliceExpr = GoAstSliceExpr;
using TypeAssertExpr = GoAstTypeAssertExpr;
using CallExpr = GoAstCallExpr;
using StarExpr = GoAstStarExpr;
using UnaryExpr = GoAstUnaryExpr;
using BinaryExpr = GoAstBinaryExpr;
using KeyValueExpr = GoAstKeyValueExpr;
using ArrayType = GoAstArrayType;
using StructType = GoAstStructType;
using FuncType = GoAstFuncType;
using InterfaceType = GoAstInterfaceType;
using MapType = GoAstMapType;
using ChanType = GoAstChanType;
using BadStmt = GoAstBadStmt;
using DeclStmt = GoAstDeclStmt;
using EmptyStmt = GoAstEmptyStmt;
using LabeledStmt = GoAstLabeledStmt;
using ExprStmt = GoAstExprStmt;
using SendStmt = GoAstSendStmt;
using IncDecStmt = GoAstIncDecStmt;
using AssignStmt = GoAstAssignStmt;
using GoStmt = GoAstGoStmt;
using DeferStmt = GoAstDeferStmt;
using ReturnStmt = GoAstReturnStmt;
using BranchStmt = GoAstBranchStmt;
using BlockStmt = GoAstBlockStmt;
using IfStmt = GoAstIfStmt;
using CaseClause = GoAstCaseClause;
using SwitchStmt = GoAstSwitchStmt;
using TypeSwitchStmt = GoAstTypeSwitchStmt;
using CommClause = GoAstCommClause;
using SelectStmt = GoAstSelectStmt;
using ForStmt = GoAstForStmt;
using RangeStmt = GoAstRangeStmt;
using ImportSpec = GoAstImportSpec;
using ValueSpec = GoAstValueSpec;
using TypeSpec = GoAstTypeSpec;
using BadDecl = GoAstBadDecl;
using GenDecl = GoAstGenDecl;
using FuncDecl = GoAstFuncDecl;
using File = GoAstFile;

template <class T> struct NodeListType;
template <> struct NodeListType<Node> { using Type = GoAstNodeArray; };
template <> struct NodeListType<Comment> { using Type = GoAstCommentArray; };
template <> struct NodeListType<CommentGroup> { using Type = GoAstCommentGroupArray; };
template <> struct NodeListType<Field> { using Type = GoAstFieldArray; };
template <> struct NodeListType<Ident> { using Type = GoAstIdentArray; };
template <> struct NodeListType<ImportSpec> { using Type = GoAstImportSpecArray; };
template <class T> using NodeList = typename NodeListType<T>::Type;

enum ChanDir : int { SEND = GO_AST_SEND, RECV = GO_AST_RECV };

inline K Kind(const Node *n) { return static_cast<K>(static_cast<const GoAstHeader *>(n)->kind); }
inline bool IsExpr(const Node *n) { return n && Kind(n) <= K::ChanType; }
inline bool IsStmt(const Node *n) { return n && Kind(n) >= K::BadStmt && Kind(n) <= K::RangeStmt; }

template <class T> T *As(Node *n) { return n && Kind(n) == static_cast<K>(T::kKind) ? static_cast<T *>(n) : nullptr; }
template <class T> const T *As(const Node *n) {
    return n && Kind(n) == static_cast<K>(T::kKind) ? static_cast<const T *>(n) : nullptr;
}

/** @brief The node's first position (go/ast's Pos()). */
inline Pos NodePos(const Node *n) { return go_ast_node_start(n); }
/** @brief The position just after the node (go/ast's End()). */
inline Pos NodeEnd(const Node *n) { return go_ast_node_end(n); }
/** @brief CommentGroup.Text(): the text without markers, blank lines collapsed, directives dropped. */
inline std::string CommentGroupText(const CommentGroup *g) {
    Str text = go_ast_comment_group_text(g);
    return mepc::take_std(text);
}
inline int NumFields(const FieldList *f) { return go_ast_num_fields(f); }

/** @brief Constructs a typed compatibility node in a retained C arena. */
template <class T, class... Args> T *ConstructNode(GoAstStorage *storage, Args &&...args) {
    static_assert(std::is_standard_layout_v<T> && offsetof(T, header) == 0);
    static_assert(alignof(T) <= alignof(std::max_align_t));
    auto *slot = static_cast<T *>(go_ast_storage_alloc(storage, sizeof(T)));
    T *node = std::construct_at(slot, std::forward<Args>(args)...);
    go_ast_storage_record(storage, node, [](void *p) { std::destroy_at(static_cast<T *>(p)); });
    return node;
}

/** @brief Owns every node of one parse. */
class Arena {
public:
    Arena() = default;
    explicit Arena(GoAstStorage *storage) : storage_(storage) {}
    ~Arena() { go_ast_storage_free(storage_); }
    Arena(const Arena &) = delete;
    Arena &operator=(const Arena &) = delete;
    Arena(Arena &&other) noexcept : storage_(std::exchange(other.storage_, nullptr)) {}
    Arena &operator=(Arena &&other) noexcept {
        if (this != &other) {
            go_ast_storage_free(storage_);
            storage_ = std::exchange(other.storage_, nullptr);
        }
        return *this;
    }

    template <class T> T *New() { return Construct<T>(); }
    template <class T> T *Copy(const T &from) { return Construct<T>(from); }
    size_t size() const { return go_ast_storage_count(storage_); }

private:
    template <class T, class... Args> T *Construct(Args &&...args) {
        if (!storage_) storage_ = go_ast_storage_new();
        return ConstructNode<T>(storage_, std::forward<Args>(args)...);
    }

    GoAstStorage *storage_ = nullptr;
};

/** @brief ast.Unparen: strips any number of parentheses. */
inline Node *Unparen(Node *e) { return const_cast<Node *>(go_ast_unparen(e)); }
inline const Node *Unparen(const Node *e) { return go_ast_unparen(e); }

/** @brief Calls `f(child)` for each direct child of `n` in go/ast walk order. */
template <class F> void ForEachChild(Node *n, F &&f) {
    if (!n) return;
    GoAstChildCursor cursor = go_ast_child_cursor(n, go_ast_node_kind(n), go_ast_read_child_field);
    while (void *child = go_ast_child_next(&cursor)) f(static_cast<Node *>(child));
}

}  // namespace goast

#endif
#endif
