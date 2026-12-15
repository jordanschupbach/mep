#include "c_format_annotation_pass.h"

#include "c_format_token_kind.h"

void cfmt_set_comment_line_levels(const CFmtCommentLines *ops, const void *lines, size_t count,
                                  void *(*get_line)(const void *, size_t))
{
    bool has_next = false;
    CFmtAnnotationLine next = {0};
    while (count) {
        void *line = get_line(lines, --count);
        CFmtAnnotationLine info = ops->describe(line);
        if (has_next && next.first_newlines < 2 && info.comment && next.first_column == info.first_column &&
            !sv_eq_cstr(info.first_text, "/* clang-format off */") &&
            !sv_eq_cstr(sv_sub(info.first_text, 0, 18), "// clang-format off")) {
            bool above_directive = next.type == CFMT_LINE_DIRECTIVE || next.type == CFMT_LINE_IMPORT;
            if (above_directive) ops->set_type(line, CFMT_LINE_COMMENT_ABOVE_DIRECTIVE);
            ops->set_level(line, above_directive ? 0 : next.level);
        } else {
            next = info;
            has_next = info.first_kind != CFMT_TOK_r_brace;
        }
        cfmt_set_comment_line_levels(ops, line, info.children, ops->child);
    }
}

void cfmt_annotation_push_scope(CFmtAnnotationScopes *scopes, CFmtScopeKind kind)
{
    array_push(scopes, kind);
}

void cfmt_annotation_pop_scope(CFmtAnnotationScopes *scopes)
{
    if (scopes->len) --scopes->len;
}

bool cfmt_annotation_in_class(const CFmtAnnotationScopes *scopes)
{
    return scopes->len && array_last(scopes) == CFMT_SCOPE_CLASS;
}

void cfmt_annotation_free(CFmtAnnotationState *state)
{
    array_free(&state->scopes);
    array_free(&state->macro_scopes);
}

void cfmt_annotate_line(const CFmtAnnotationPass *pass, CFmtAnnotationState *state, void *line)
{
    CFmtAnnotationLine info = pass->describe(line);
    if (!info.macro_body) array_clear(&state->macro_scopes);
    CFmtAnnotationScopes *scopes = info.macro_body ? &state->macro_scopes : &state->scopes;
    CFmtLineType type = pass->parse(pass->context, line, scopes);
    pass->set_type(line, type);
    if (info.children) {
        cfmt_annotation_push_scope(scopes, CFMT_SCOPE_OTHER);
        for (size_t i = 0; i < info.children; ++i)
            cfmt_annotate_line(pass, state, pass->child(line, i));
        cfmt_annotation_pop_scope(scopes);
    }
    CFmtDeclAnnotation declaration = pass->declaration(line);
    if (cfmt_decl_max_nesting(&declaration) > 50) {
        pass->set_type(line, CFMT_LINE_INVALID);
        return;
    }
    if (type == CFMT_LINE_INVALID) return;
    cfmt_annotate_expression(info.first, pass->expression);
    cfmt_decl_annotate_constructor(&declaration, cfmt_annotation_in_class(scopes));
    void *at = info.first;
    while (at) {
        CFmtDeclToken token = declaration.describe(at);
        if (token.kind != CFMT_TOK_comment || !token.next) {
            if (token.type == CFMT_TT_ObjCMethodSpecifier) pass->set_type(line, CFMT_LINE_OBJC_METHOD);
            break;
        }
        at = token.next;
    }
    pass->initialize_first(info.first);
}

void cfmt_measure_annotated_line(const CFmtAnnotationPass *pass, void *line)
{
    CFmtAnnotationLine info = pass->describe(line);
    if (info.computed) return;
    pass->mark_computed(line);
    for (size_t i = 0; i < info.children; ++i)
        cfmt_measure_annotated_line(pass, pass->child(line, i));
    CFmtLineMetrics metrics = pass->metrics(pass->context, line);
    cfmt_measure_first_token(&metrics);
    CFmtDeclAnnotation declaration = pass->declaration(line);
    if (cfmt_decl_annotate_function_layout(&declaration)) pass->mark_wrapped_return(line);
    cfmt_measure_line(&metrics);
}
