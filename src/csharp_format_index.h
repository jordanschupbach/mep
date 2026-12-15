#ifndef MEP_CSHARP_FORMAT_INDEX_H
#define MEP_CSHARP_FORMAT_INDEX_H

#include "csharp_format_runtime.h"
#include "csharp_syntax_kind_facts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    kStatement = 1u << 0,
    kMemberDeclaration = 1u << 1,
    kExpression = 1u << 2,
    kBaseTypeDeclaration = 1u << 3,
    kAnonymousFunctionExpression = 1u << 4,
    kBaseObjectCreationExpression = 1u << 5,
    kInitializerExpression = 1u << 6,
    kPrefixUnaryExpression = 1u << 7,
    kPostfixUnaryExpression = 1u << 8,
    kBinaryExpression = 1u << 9,
    kAssignmentExpression = 1u << 10,
    kSwitchLabel = 1u << 11,
    kStructuredTrivia = 1u << 12,
    kBranchingDirective = 1u << 13,
    kAttributeList = 1u << 14,
    kAccessorDeclaration = 1u << 15,
    kPointerType = 1u << 16,
    kDestructorDeclaration = 1u << 17,
    kQueryClause = 1u << 18,
    kSelectOrGroupClause = 1u << 19,
} ClassBit;
uint32_t cs_format_class_bits(CsSyntaxKind kind);

typedef struct CsFormatIndex CsFormatIndex;

typedef struct {
    CsSyntaxKind kind;
    CsFormatToken structure;
} CsFormatDirectiveView;

typedef struct {
    size_t (*leading_count)(CsFormatToken token);
    CsFormatDirectiveView (*leading)(CsFormatToken token, size_t index);
} CsFormatDirectiveOps;

CsFormatIndex* cs_format_index_create(const CsFormatToken* tokens, size_t count, const CsFormatDirectiveOps* directives);
void cs_format_index_destroy(CsFormatIndex* index);
int cs_format_index_token(const CsFormatIndex* index, CsFormatToken token);
CsFormatToken cs_format_index_region(const CsFormatIndex* index, CsFormatToken end);

CsFormatToken cs_format_index_step(const CsFormatIndex* index, const CsFormatToken* tokens, size_t count,
                                    CsFormatToken token, int direction, bool include_empty,
                                    bool (*has_width)(CsFormatToken),
                                    CsFormatToken (*fallback)(CsFormatToken, int, bool));

typedef struct {
    bool (*is_token)(CsFormatToken node);
    size_t (*child_count)(CsFormatToken node);
    CsFormatToken (*child)(CsFormatToken node, size_t index);
    CsFormatToken (*parent)(CsFormatToken node);
    size_t (*index)(CsFormatToken node);
} CsFormatWalkOps;

/* Visits the selected nodes in preorder without recursing on the native stack. */
void cs_format_walk(CsFormatToken node, const CsFormatWalkOps* ops, bool visit_tokens,
                    void* context, void (*visit)(void*, CsFormatToken));

#ifdef __cplusplus
}
#endif

#endif
