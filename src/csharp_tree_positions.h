#ifndef MEP_CSHARP_TREE_POSITIONS_H
#define MEP_CSHARP_TREE_POSITIONS_H

#include "csharp_syntax.h"

#include "csharp_text_span.h"
#include "csharp_source_index.h"

#ifdef __cplusplus
#include <vector>

namespace csharp {
struct SyntaxNode;
enum class Field : uint16_t;
struct SyntaxTrivia;
}
typedef csharp::SyntaxNode CsPositionedNode;
typedef csharp::SyntaxTrivia CsPositionedTrivia;
#else
typedef struct CsPositionedNode CsPositionedNode;
typedef struct CsPositionedTrivia CsPositionedTrivia;
#endif

typedef struct CsPositionedChildren {
    const CsPositionedNode** items;
    size_t count;
#ifdef __cplusplus
    const CsPositionedNode* const* data() const { return items; }
    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    auto begin() const { return data(); }
    auto end() const { return count ? items + count : items; }
    const CsPositionedNode* operator[](size_t index) const { return items[index]; }
#endif
} CsPositionedChildren;

typedef struct CsPositionedTriviaRange {
    const CsPositionedTrivia* items;
    size_t count;
#ifdef __cplusplus
    const CsPositionedTrivia* data() const { return items; }
    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    const CsPositionedTrivia* begin() const { return items; }
    const CsPositionedTrivia* end() const;
    const CsPositionedTrivia& operator[](size_t index) const;
    const CsPositionedTrivia& back() const;
#endif
} CsPositionedTriviaRange;

#ifdef __cplusplus
namespace csharp {
struct SyntaxTrivia {
#else
struct CsPositionedTrivia {
#endif
    const CsGreenNode* green;
    int position;
    const CsPositionedNode* token;
    const CsPositionedNode* structure;
#ifdef __cplusplus
    SyntaxKind Kind() const { return green->kind; }
    CsTextSpan Span() const { return {position, position + green->full_width}; }
#endif
};

#ifdef __cplusplus
struct SyntaxNode {
#else
struct CsPositionedNode {
#endif
    const CsGreenNode* green;
    const CsPositionedNode* parent;
    const CsPositionedTrivia* parent_trivia;
    int position;
    int index;
    CsPositionedChildren children;
    CsPositionedTriviaRange leading;
    CsPositionedTriviaRange trailing;
#ifdef __cplusplus
    SyntaxKind Kind() const { return green->kind; }
    bool IsToken() const { return green->IsToken(); }
    bool IsMissing() const { return green->IsMissing(); }
    CsTextSpan FullSpan() const { return {position, position + green->full_width}; }
    /** @brief The span without leading trivia of the first token and trailing trivia of the last. */
    CsTextSpan Span() const;
    /** @brief A token's text (empty for missing tokens and nodes). */
    Text TokenText() const { return green->Text_(); }
    Text ValueText() const { return green->ValueText_(); }
    SyntaxKind ContextualKind() const { return green->contextual_kind; }
    /** @brief The child holding field `f` of this node's kind (nullptr when absent); lists come back as the
     *         first child of the list -- use FieldItems for those. */
    const SyntaxNode *Field(csharp::Field f) const;
    /** @brief The children that make up list field `f` (separators included for separated lists). */
    std::vector<const SyntaxNode *> FieldItems(csharp::Field f) const;
    /** @brief The first / last token at or below this node (missing ones included). */
    const SyntaxNode *FirstToken() const;
    const SyntaxNode *LastToken() const;
    /** @brief The previous / next token in the tree (not into structured trivia), skipping missing ones. */
    const SyntaxNode *PreviousToken() const;
    const SyntaxNode *NextToken() const;
    const SyntaxNode *EdgeToken(bool last, bool include_zero_width) const;
    const SyntaxNode *StepToken(int direction, bool include_zero_width) const;

#endif
};

#ifdef __cplusplus
}  // namespace csharp
inline const CsPositionedTrivia* CsPositionedTriviaRange::end() const { return count ? items + count : items; }
inline const CsPositionedTrivia& CsPositionedTriviaRange::operator[](size_t index) const { return items[index]; }
inline const CsPositionedTrivia& CsPositionedTriviaRange::back() const { return items[count - 1]; }

extern "C" {
#endif

typedef struct {
    const CsGreenNode* green;
    int position;
    int index;
} CsTreePosition;

CsPositionedNode* cs_tree_build(const CsGreenNode* root, CsSyntaxArena* arena, CsSyntaxBuilder* tokens);

typedef struct {
    size_t first;
    size_t count;
} CsTreeFieldRange;

typedef struct {
    const CsGreenNode* green;
    const void* parent;
    size_t child_count;
    int position;
    int index;
} CsTreeNodeView;

typedef struct {
    CsTreeNodeView (*view)(const void* node);
    const void* (*child)(const void* node, size_t index);
} CsTreeReadOps;

CsSourceRange cs_tree_positioned_range(const CsSourceIndex* index, const CsPositionedNode* node);
CsTreeNodeView cs_tree_positioned_view(const void* node);
const void* cs_tree_positioned_child(const void* node, size_t index);
extern const CsTreeReadOps cs_tree_node_reader;
extern const CsTreeReadOps cs_tree_token_reader;

CsTreeFieldRange cs_tree_field_range(const CsGreenNode* green, unsigned field, size_t child_count);
const void* cs_tree_edge_token(const CsTreeReadOps* ops, const void* node, bool last);
const void* cs_tree_step_token(const CsTreeReadOps* ops, const void* node, int direction);
const void* cs_tree_find_token(const CsTreeReadOps* ops, const void* context, size_t count,
                               int position, bool on_left);

const void* cs_tree_edge_token_with_width(const CsTreeReadOps* ops, const void* node, bool last, bool include_empty);
const void* cs_tree_step_token_with_width(const CsTreeReadOps* ops, const void* node, int direction, bool include_empty);

typedef struct {
    const void* item;
    int position;
    int width;
} CsTreeTriviaView;

const void* cs_tree_find_trivia(const void* context, size_t count, int position,
                               CsTreeTriviaView (*view)(const void*, size_t));

#ifdef __cplusplus
}
#endif

#endif
