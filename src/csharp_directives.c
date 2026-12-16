// Persistent preprocessor state for Roslyn-style directives (see csharp_syntax.h).
#include "csharp_parser_internal.h"

static CsDirectiveNode read_node(const void *data) {
    const CsGreenNode *n = data;
    return (CsDirectiveNode){n->leading,           n->trailing,
                             n->slot_count,        n->type == CS_GREEN_TOKEN,
                             cs_node_directive(n), (n->flags & CS_GREEN_DIRECTIVES) != 0};
}
static const void *slot(const void *data, int index) {
    return cs_node_slot(data, index);
}
static void apply(void *data, const void *directive) {
    CsLexer *lexer = data;
    const CsGreenNode *n = directive;
    CsGreenNode *name = cs_directive_has_identifier(n->kind) ? cs_node_field(n, CS_FIELD_Name) : NULL;
    CsDirectiveRecord record = {n->kind, name ? cs_fact_text(name->value_text) : (CsFactText){0},
                                cs_directive_is_branch(n->kind) && (n->bool_fields & 1) != 0};
    CsDirectiveState next;
    if (!cs_directive_add(lexer->_directives, record, &next)) abort();
    cs_directive_release(lexer->_directives);
    lexer->_directives = next;
}
void cs_apply_directives(CsLexer *lexer, const CsGreenNode *node) {
    static const CsDirectiveTreeOps ops = {read_node, slot, apply};
    cs_directive_apply_tree(&ops, lexer, node);
}
