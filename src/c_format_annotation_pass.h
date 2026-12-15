#ifndef MEP_C_FORMAT_ANNOTATION_PASS_H
#define MEP_C_FORMAT_ANNOTATION_PASS_H

#include "c_format_decl_annotation.h"
#include "c_format_expression.h"
#include "c_format_metrics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtLineType {
    CFMT_LINE_INVALID,
    CFMT_LINE_IMPORT,
    CFMT_LINE_OBJC_METHOD,
    CFMT_LINE_OTHER,
    CFMT_LINE_DIRECTIVE,
    CFMT_LINE_COMMENT_ABOVE_DIRECTIVE,
} CFmtLineType;

typedef enum CFmtScopeKind {
    CFMT_SCOPE_CLASS,
    CFMT_SCOPE_OTHER,
} CFmtScopeKind;

typedef ARRAY(CFmtScopeKind) CFmtAnnotationScopes;
typedef struct CFmtAnnotationState {
    CFmtAnnotationScopes scopes, macro_scopes;
} CFmtAnnotationState;

typedef struct CFmtAnnotationLine {
    void *first;
    StrView first_text;
    uint16_t first_kind;
    unsigned first_newlines, first_column, level;
    size_t children;
    CFmtLineType type;
    bool comment, macro_body, computed;
} CFmtAnnotationLine;

typedef CFmtAnnotationLine (*CFmtAnnotationDescribe)(const void *line);
typedef struct CFmtCommentLines {
    CFmtAnnotationDescribe describe;
    void *(*child)(const void *line, size_t index);
    void (*set_level)(void *line, unsigned level);
    void (*set_type)(void *line, CFmtLineType type);
} CFmtCommentLines;

void cfmt_set_comment_line_levels(const CFmtCommentLines *ops, const void *lines, size_t count,
                                  void *(*get_line)(const void *, size_t));

typedef struct CFmtAnnotationPass {
    const void *context;
    CFmtAnnotationDescribe describe;
    void *(*child)(const void *line, size_t index);
    CFmtLineType (*parse)(const void *context, void *line, CFmtAnnotationScopes *scopes);
    CFmtDeclAnnotation (*declaration)(const void *line);
    CFmtLineMetrics (*metrics)(const void *context, const void *line);
    void (*set_type)(void *line, CFmtLineType type);
    void (*mark_computed)(void *line);
    void (*mark_wrapped_return)(void *line);
    void (*initialize_first)(void *token);
    const CFmtExpressionSink *expression;
} CFmtAnnotationPass;

void cfmt_annotation_push_scope(CFmtAnnotationScopes *scopes, CFmtScopeKind kind);
void cfmt_annotation_pop_scope(CFmtAnnotationScopes *scopes);
bool cfmt_annotation_in_class(const CFmtAnnotationScopes *scopes);
void cfmt_annotation_free(CFmtAnnotationState *state);
void cfmt_annotate_line(const CFmtAnnotationPass *pass, CFmtAnnotationState *state, void *line);
void cfmt_measure_annotated_line(const CFmtAnnotationPass *pass, void *line);

#ifdef __cplusplus
}
#endif

#endif
