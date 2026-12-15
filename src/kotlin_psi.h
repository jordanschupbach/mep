#ifndef MEP_KOTLIN_PSI_H
#define MEP_KOTLIN_PSI_H

// Tree representation for Kotlin PSI, modeled on the Kotlin compiler's
// KotlinParsing over IntelliJ's PsiBuilder. See kotlin_parse.h for the
// parser interface.
//
// The tree is an arena (KtTree.nodes) of KtNode. Every byte of the text is
// covered by exactly one leaf: tokens, whitespace (WHITE_SPACE) and comments
// (EOL_COMMENT, BLOCK_COMMENT, KDoc, SHEBANG_COMMENT) are all leaves, placed
// where the PSI places them (a declaration's leading doc comment is its first
// child, a trailing `// comment` on its line is its last child, and so on).
// Composite nodes are element types (FUN, CLASS_BODY, CALL_EXPRESSION, ...).
// ERROR_ELEMENT is a composite carrying the parser's message (possibly empty:
// a zero-width error). Lazily parsed elements (function BLOCKs, LAMBDA_
// EXPRESSIONs) are always expanded, as the IDE shows them once opened. KDoc
// comments are one leaf (their inner grammar is not modelled).
//
// Offsets are UTF-8 byte offsets into KtTree.text, which is the source with
// line ends normalised to \n (as the PSI sees it; see kt_tree_to_original).
//
// Type names (kt_type_name) are the PSI's own IElementType.toString(): elements
// print their KtNodeTypes name (FUN, WHEN_CONDITION_WITH_EXPRESSION, the root
// prints "kotlin.FILE"), hard and soft keywords print their text ("fun",
// "override"), other tokens their KtTokens name (IDENTIFIER, LBRACE,
// FLOAT_CONSTANT for a float literal), KDoc comments "KDoc". kt_tree_dump()
// prints exactly what `kotlin-check --tree` (tools/ts_grammar_diff/
// KotlinCheck.java) prints from the real compiler.
//
// Ported from the Kotlin compiler (JetBrains, Apache License 2.0),
// KtTokens.java, KtNodeTypes.java, version 2.4.10.
//
#include "base/array.h"
#include "base/str.h"
#include "kotlin_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KtTree KtTree;

typedef struct KtNode {
    KtTypeId type;
    uint32_t start, end;  // Byte offsets into the tree's normalized text.
    struct KtNode *parent;
    struct KtNode *first_child, *last_child;
    struct KtNode *next, *prev;
    const KtTree *tree;
    int32_t message;  // ERROR_ELEMENT message index, or -1 if absent.
} KtNode;

typedef struct KtSyntaxError {
    Str message;
    uint32_t offset;
    int line, col;  // One-based, with columns counted in UTF-16 units.
} KtSyntaxError;

typedef ARRAY(KtNode *) KtNodeList;
typedef ARRAY(uint32_t) KtOffsets;

struct KtTree {
    Str text;
    ARRAY(KtNode) nodes;  // nodes.items[0] is the root. Reserve before linking.
    ARRAY(Str) messages;
    ARRAY(KtSyntaxError) errors;
    bool depth_limited;
    KtOffsets original_offsets;
};

void kt_node_init(KtNode *node);
bool kt_node_is_leaf(const KtNode *node);
bool kt_node_is_error(const KtNode *node);
bool kt_node_is_trivia(const KtNode *node);
StrView kt_node_text(const KtNode *node);
StrView kt_node_message(const KtNode *node);
KtNode *kt_node_child(const KtNode *node, KtTypeId type);
KtNode *kt_node_last_child(const KtNode *node, KtTypeId type);
/** @brief Returns direct children in order. Free the list with kt_node_list_free. */
KtNodeList kt_node_children(const KtNode *node);
KtNodeList kt_node_children_of_type(const KtNode *node, KtTypeId type);
void kt_node_list_free(KtNodeList *nodes);
KtNode *kt_node_next_non_trivia(const KtNode *node);
KtNode *kt_node_prev_non_trivia(const KtNode *node);
KtNode *kt_node_first_non_trivia_child(const KtNode *node);
KtNode *kt_node_last_non_trivia_child(const KtNode *node);
KtNode *kt_node_ancestor(const KtNode *node, KtTypeId type);
const KtNode *kt_node_first_leaf(const KtNode *node);
const KtNode *kt_node_last_leaf(const KtNode *node);

/** @brief A zero-initialized tree owns no buffers. */
void kt_tree_init(KtTree *tree);
void kt_tree_free(KtTree *tree);
const KtNode *kt_tree_root(const KtTree *tree);
/** @brief Returns an owned preorder dump, with two spaces of indent per depth. */
Str kt_tree_dump(const KtTree *tree);
void kt_tree_line_col(const KtTree *tree, uint32_t offset, int *line, int *col);
uint32_t kt_tree_to_original(const KtTree *tree, uint32_t offset);
const KtNode *kt_tree_leaf_at(const KtTree *tree, uint32_t offset);

/** @brief Returns owned LF-normalized text and optionally fills original byte offsets. */
Str kt_normalize_line_ends(StrView in, KtOffsets *map);

#ifdef __cplusplus
}
#endif

#endif
