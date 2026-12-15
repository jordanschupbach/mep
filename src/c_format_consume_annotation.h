#ifndef MEP_C_FORMAT_CONSUME_ANNOTATION_H
#define MEP_C_FORMAT_CONSUME_ANNOTATION_H

#include "c_format_directive_annotation.h"
#include "c_format_scope_annotation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtParameterSink {
    void *context;
    void (*counts)(void *token, unsigned parameters, unsigned blocks);
    void (*comma)(void *context, void *opening, void *comma);
} CFmtParameterSink;

void cfmt_annotating_count_parameter(const CFmtScopeAnnotation *scope, const CFmtParameterSink *sink,
                                     void *left, void *at);

typedef struct CFmtConsumeAnnotation {
    const CFmtBracketAnnotation *brackets;
    const CFmtTokenAnnotationParser *directives;
    CFmtAnnotationScopes *scopes;
    bool (*parens)(void *context, bool condition);
    void (*force_break)(void *token);
    void (*set_finalized_type)(void *token, uint8_t type);
    void (*set_parameter_index)(void *token, unsigned index);
    void (*set_longest_selector)(void *context, unsigned width);
    void (*set_function_decl)(void *context, void *opening);
    void *(*first_start_of_name)(void *context);
    void (*mark_multi_variable)(void *context, void *name);
    bool must_be_declaration;
} CFmtConsumeAnnotation;

bool cfmt_annotating_consume(const CFmtConsumeAnnotation *parser);

#ifdef __cplusplus
}
#endif

#endif
