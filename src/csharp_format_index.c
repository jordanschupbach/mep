#include "csharp_format_index.h"

#include <limits.h>
#include <stdlib.h>

#include "base/map.h"
#include "base/thread.h"
#include "csharp_syntax_arena.h"
#include "csharp_syntax_metadata.h"

struct CsFormatIndex {
    IntMap tokens;
    IntMap regions;
};

static uint64_t token_key(CsFormatToken token) { return (uint64_t)(uintptr_t)token; }

CsFormatIndex* cs_format_index_create(const CsFormatToken* tokens, size_t count, const CsFormatDirectiveOps* directives) {
    if (count > INT_MAX) return NULL;
    CsFormatIndex* index = malloc(sizeof(*index));
    if (!index) return NULL;
    intmap_init(&index->tokens, sizeof(int));
    intmap_init(&index->regions, sizeof(CsFormatToken));

    CsSyntaxBuilder regions = {0};
    for (size_t i = 0; i < count; ++i) {
        const CsFormatToken token = tokens[i];
        *(int*)intmap_put(&index->tokens, token_key(token), NULL) = (int)i;
        if (!directives) continue;
        const size_t leading = directives->leading_count(token);
        for (size_t j = 0; j < leading; ++j) {
            const CsFormatDirectiveView directive = directives->leading(token, j);
            if (directive.kind == CS_SYNTAX_KIND_RegionDirectiveTrivia) {
                CsFormatToken* slot = cs_syntax_builder_append(&regions, sizeof(*slot));
                if (!slot) {
                    free(regions.data);
                    cs_format_index_destroy(index);
                    return NULL;
                }
                *slot = directive.structure;
            } else if (directive.kind == CS_SYNTAX_KIND_EndRegionDirectiveTrivia && regions.count) {
                const CsFormatToken start = ((CsFormatToken*)regions.data)[--regions.count];
                *(CsFormatToken*)intmap_put(&index->regions, token_key(directive.structure), NULL) = start;
            }
        }
    }
    free(regions.data);
    return index;
}

void cs_format_index_destroy(CsFormatIndex* index) {
    if (!index) return;
    intmap_free(&index->tokens);
    intmap_free(&index->regions);
    free(index);
}

int cs_format_index_token(const CsFormatIndex* index, CsFormatToken token) {
    const int* position = intmap_get(&index->tokens, token_key(token));
    return position ? *position : -1;
}

CsFormatToken cs_format_index_region(const CsFormatIndex* index, CsFormatToken end) {
    const CsFormatToken* start = intmap_get(&index->regions, token_key(end));
    return start ? *start : NULL;
}

CsFormatToken cs_format_index_step(const CsFormatIndex* index, const CsFormatToken* tokens, size_t count,
                                    CsFormatToken token, int direction, bool include_empty,
                                    bool (*has_width)(CsFormatToken),
                                    CsFormatToken (*fallback)(CsFormatToken, int, bool)) {
    if (!token) return NULL;
    int position = cs_format_index_token(index, token);
    if (position < 0) return fallback(token, direction, include_empty);
    for (int i = position + direction; i >= 0 && (size_t)i < count; i += direction) {
        if (include_empty || has_width(tokens[i])) return tokens[i];
    }
    return NULL;
}

void cs_format_walk(CsFormatToken node, const CsFormatWalkOps* ops, bool visit_tokens,
                    void* context, void (*visit)(void*, CsFormatToken)) {
    CsFormatToken current = node;
    for (;;) {
        bool is_token = ops->is_token(current);
        if (is_token == visit_tokens) visit(context, current);
        if (!is_token && ops->child_count(current)) {
            current = ops->child(current, 0);
            continue;
        }
        while (current != node) {
            CsFormatToken parent = ops->parent(current);
            size_t sibling = ops->index(current) + 1;
            if (sibling < ops->child_count(parent)) {
                current = ops->child(parent, sibling);
                break;
            }
            current = parent;
        }
        if (current == node) return;
    }
}

static uint32_t class_bits[10000];

static void init_class_bits(void) {
    static const struct {
        const char* name;
        ClassBit bit;
    } bases[] = {
    {"StatementSyntax", kStatement},
    {"MemberDeclarationSyntax", kMemberDeclaration},
    {"ExpressionSyntax", kExpression},
    {"BaseTypeDeclarationSyntax", kBaseTypeDeclaration},
    {"AnonymousFunctionExpressionSyntax", kAnonymousFunctionExpression},
    {"BaseObjectCreationExpressionSyntax", kBaseObjectCreationExpression},
    {"InitializerExpressionSyntax", kInitializerExpression},
    {"PrefixUnaryExpressionSyntax", kPrefixUnaryExpression},
    {"PostfixUnaryExpressionSyntax", kPostfixUnaryExpression},
    {"BinaryExpressionSyntax", kBinaryExpression},
    {"AssignmentExpressionSyntax", kAssignmentExpression},
    {"SwitchLabelSyntax", kSwitchLabel},
    {"StructuredTriviaSyntax", kStructuredTrivia},
    {"BranchingDirectiveTriviaSyntax", kBranchingDirective},
    {"AttributeListSyntax", kAttributeList},
    {"AccessorDeclarationSyntax", kAccessorDeclaration},
    {"PointerTypeSyntax", kPointerType},
    {"DestructorDeclarationSyntax", kDestructorDeclaration},
    {"QueryClauseSyntax", kQueryClause},
    {"SelectOrGroupClauseSyntax", kSelectOrGroupClause},
    };
    for (size_t kind = 0; kind < sizeof(class_bits) / sizeof(class_bits[0]); ++kind) {
        const CsSyntaxNodeInfo* info = cs_factory_node_info((CsSyntaxKind)kind);
        if (!info || !info->class_name || !*info->class_name) continue;
        for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i) {
            if (cs_factory_kind_derives_from((CsSyntaxKind)kind, bases[i].name)) {
                class_bits[kind] |= (uint32_t)bases[i].bit;
            }
        }
    }
}

uint32_t cs_format_class_bits(CsSyntaxKind kind) {
    static Once once = ONCE_INIT;
    once_run(&once, init_class_bits);
    size_t index = (size_t)kind;
    return index < sizeof(class_bits) / sizeof(class_bits[0]) ? class_bits[index] : 0;
}
