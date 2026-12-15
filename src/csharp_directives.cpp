// Directives.cs (Roslyn, MIT, (c) .NET Foundation and Contributors): Directive and DirectiveStack, plus
// the ApplyDirectives walk of CSharpSyntaxNode / SyntaxToken / DirectiveTriviaSyntax.
//
// The C stack uses immutable reference-counted cells and a shared empty sentinel.
// Default construction still yields the distinct null stack.
//
// Not ported: IncrementallyEquivalent, SkipInsignificantDirectives (incremental parsing only),
// InterlockedInitialize, GetDebuggerDisplay.

#include "csharp_parser_internal.h"

#include "csharp_directive_state.h"

namespace csharp {

// --- Directive -------------------------------------------------------------------

std::u16string Directive::GetIdentifier() const {
    if (!HasIdentifier()) return {};
    GreenNode* name = GetField(node, Field::Name);
    return name ? std::u16string(name->ValueText_()) : std::u16string();
}

bool Directive::HasIdentifier() const {
    return cs_directive_has_identifier(static_cast<CsSyntaxKind>(node->kind));
}

bool Directive::IsActive() const { return csharp::IsActive(node); }

bool Directive::BranchTaken() const {
    return cs_directive_is_branch(static_cast<CsSyntaxKind>(node->kind)) && csharp::BranchTaken(node);
}

// --- DirectiveStack ----------------------------------------------------------------

DirectiveStack DirectiveStack::Empty() { return DirectiveStack(cs_directive_empty()); }

bool DirectiveStack::IsEmpty() const { return cs_directive_is_empty(state_); }

DefineState DirectiveStack::IsDefined(Text id) const {
    switch (cs_directive_is_defined(state_, {id.data(), id.size()})) {
        case CS_DIRECTIVE_DEFINED: return DefineState::Defined;
        case CS_DIRECTIVE_UNDEFINED: return DefineState::Undefined;
        default: return DefineState::Unspecified;
    }
}

bool DirectiveStack::HasUnfinishedIf() const {
    return cs_directive_is_branch(cs_directive_previous_branch_or_region(state_));
}

bool DirectiveStack::HasUnfinishedRegion() const {
    return cs_directive_previous_branch_or_region(state_) == CS_SYNTAX_KIND_RegionDirectiveTrivia;
}

DirectiveStack DirectiveStack::Add(Directive directive) const {
    Text identifier;
    if (directive.HasIdentifier()) {
        if (GreenNode* name = GetField(directive.node, Field::Name)) identifier = name->ValueText_();
    }
    const CsDirectiveRecord record{static_cast<CsSyntaxKind>(directive.Kind()),
                                   {identifier.data(), identifier.size()}, directive.BranchTaken()};
    CsDirectiveState result;
    if (!cs_directive_add(state_, record, &result)) throw std::bad_alloc();
    return DirectiveStack(result);
}

// --- ApplyDirectives (CSharpSyntaxNode / SyntaxToken / DirectiveTriviaSyntax) -----------------------------

DirectiveStack ApplyDirectives(const GreenNode *node, DirectiveStack stack) {
    static const CsDirectiveTreeOps ops{
        [](const void* data) {
            const auto& green = *static_cast<const GreenNode*>(data);
            return CsDirectiveNode{green.GetLeadingTrivia(), green.GetTrailingTrivia(), green.SlotCount(),
                                   green.IsToken(), green.IsDirective(), green.ContainsDirectives()};
        },
        [](const void* data, int index) -> const void* { return static_cast<const GreenNode*>(data)->GetSlot(index); },
        [](void* data, const void* directive) {
            auto& current = *static_cast<DirectiveStack*>(data);
            current = current.Add(Directive(const_cast<GreenNode*>(static_cast<const GreenNode*>(directive))));
        },
    };
    cs_directive_apply_tree(&ops, &stack, node);
    return stack;
}

}  // namespace csharp
