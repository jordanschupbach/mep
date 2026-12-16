// C# formatter entry point and Roslyn syntax-tree navigation. See csharp_format.h.
#include "csharp_format_internal.h"

CsPositionedChildren fmt_items(CsFormatToken node, CsSyntaxField field) {
    CsPositionedChildren all = cs_field_items(node, field);
    if (all.count < 2 || cs_is_token(all.items[0])) return all;
    size_t first = 1;
    while (first < all.count && !cs_is_token(all.items[first]))
        ++first;
    if (first == all.count) return all;
    CsFormatToken *items = cs_node_alloc(all.count * sizeof(*items), alignof(CsFormatToken));
    size_t count = 0;
    for (size_t i = 0; i < all.count; i++)
        if (!cs_is_token(all.items[i])) items[count++] = all.items[i];
    return (CsPositionedChildren){items, count};
}
static bool has_width(CsFormatToken t) {
    return t->green->text.size != 0;
}
static CsFormatToken step_structured(CsFormatToken t, int direction, bool empty) {
    return cs_tree_step_token_with_width(&cs_tree_node_reader, t, direction, empty);
}
CsFormatToken fmt_step(const CsFormatTree *t, CsFormatToken token, int direction, bool empty) {
    return cs_format_index_step(t->index, t->tokens.items, t->tokens.count, token, direction, empty, has_width,
                                step_structured);
}
static CsTreeTriviaView trivia_view(const void *data, size_t i) {
    const CsPositionedTrivia *t = (const CsPositionedTrivia *)data + i;
    return (CsTreeTriviaView){t, t->position, t->green->full_width};
}
const CsPositionedTrivia *fmt_find_trivia(const CsFormatTree *t, int pos) {
    CsFormatToken token = pos < 0 ? NULL : cs_find_token(t->syntax, pos, false);
    if (!token) return NULL;
    const void *leading = cs_tree_find_trivia(token->leading.items, token->leading.count, pos, trivia_view);
    return leading ? leading : cs_tree_find_trivia(token->trailing.items, token->trailing.count, pos, trivia_view);
}
static size_t leading_count(CsFormatToken token) {
    return token->leading.count;
}
static CsFormatDirectiveView leading_at(CsFormatToken token, size_t i) {
    const CsPositionedTrivia *v = &token->leading.items[i];
    return (CsFormatDirectiveView){v->green->kind, v->structure};
}
static CsFormatProofNode proof_node(const void *data) {
    CsFormatToken n = data;
    CsGreenText text = cs_is_token(n) ? n->green->text : (CsGreenText){0};
    return (CsFormatProofNode){cs_kind(n),       cs_is_token(n),    cs_is_missing(n),      n->children.count,
                               n->leading.count, n->trailing.count, {text.data, text.size}};
}
static int proof_start(const void *data) {
    return cs_span(data).start;
}
static CsFormatProofTrivia proof_trivia(const void *tree, const void *token, bool trailing, size_t i) {
    CsFormatToken t = token;
    const CsPositionedTrivia *v = &(trailing ? t->trailing : t->leading).items[i];
    CsGreenText text = cs_text_slice(cs_source_text(tree), (size_t)v->position, (size_t)v->green->full_width);
    return (CsFormatProofTrivia){v->green->kind, {text.data, text.size}};
}
static size_t proof_count(const void *tree) {
    return ((const CsParsedTree *)tree)->diagnostics.count;
}
static CsFormatProofDiagnostic proof_diagnostic(const void *tree, size_t i) {
    const CsTreeDiagnostic *d = (const CsTreeDiagnostic *)((const CsParsedTree *)tree)->diagnostics.data + i;
    return (CsFormatProofDiagnostic){d->code, d->start};
}
bool cs_format_parse_body(const CsFormatInput *input, const CsFormatOptions *opts, Str *output, int *error_line) {
    static const CsFormatDirectiveOps directives = {leading_count, leading_at};
    static const CsFormatProofOps proof = {proof_node,  cs_tree_positioned_child, proof_start, proof_trivia,
                                           proof_count, proof_diagnostic};
    CsParsedTree tree = {0}, again = {0};
    bool ok = cs_parse_language_utf8(&tree, input->body.ptr, input->body.len);
    if (ok) {
        void *previous = cs_syntax_swap_arena(&tree.source.arena);
        CsLineOptions lines = {opts->use_tabs, input->tab_size, input->indent_size, cs_text_utf16(input->new_line)};
        CsFormatTree t = {&tree, {tree.tokens.data, tree.tokens.count}, NULL};
        t.index = cs_format_index_create(t.tokens.items, t.tokens.count, &directives);
        if (!t.index) abort();
        CsGreenText formatted = fmt_format_tree(&t, &lines);
        cs_format_index_destroy(t.index);
        if (opts->verify) {
            int pos = 0;
            ok = cs_parse_language_utf16(&again, formatted) &&
                 cs_format_verify(&proof, &tree, tree.root, &again, again.root, &pos);
            if (!ok) {
                int line, col;
                cs_source_line_col(&tree.source.index, pos, &line, &col);
                *error_line = line + 1;
            }
        }
        if (ok) {
            Str bytes = cs_text_utf8(formatted);
            str_append_n(output, str_cstr(&bytes), bytes.len);
            str_free(&bytes);
        }
        cs_syntax_swap_arena(previous);
    }
    cs_parsed_tree_free(&again);
    cs_parsed_tree_free(&tree);
    return ok;
}
