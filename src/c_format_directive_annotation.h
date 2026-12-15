#ifndef MEP_C_FORMAT_DIRECTIVE_ANNOTATION_H
#define MEP_C_FORMAT_DIRECTIVE_ANNOTATION_H

#include "c_format_annotation_pass.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtAnnotationToken {
    void *previous, *next;
    StrView text;
    uint16_t kind;
    uint8_t type, directive;
    bool identifier;
} CFmtAnnotationToken;

typedef struct CFmtTokenAnnotationParser {
    void *context;
    void *(*current)(void *context);
    CFmtAnnotationToken (*describe)(const void *token);
    void (*reset_template_attempts)(void *context);
    void (*advance)(void *context);
    bool (*consume)(void *context);
    void (*parens)(void *context);
    void (*begin_expression)(void *context);
    void (*set_type)(void *token, uint8_t type);
    void (*set_spaces)(void *token, unsigned spaces);
    const void *first, *last;
    bool macro_body;
} CFmtTokenAnnotationParser;

CFmtLineType cfmt_annotating_parse_line(const CFmtTokenAnnotationParser *parser);
void cfmt_annotating_has_include(const CFmtTokenAnnotationParser *parser);
bool cfmt_annotating_has_include_name(StrView text);

#ifdef __cplusplus
}
#endif

#endif
