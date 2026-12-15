#ifndef MEP_C_FORMAT_DECL_ANNOTATION_H
#define MEP_C_FORMAT_DECL_ANNOTATION_H

#include "base/str.h"
#include "c_format_blocks.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtDeclToken {
    void *previous, *next, *matching;
    StrView text;
    uint16_t kind;
    uint8_t type;
    CFmtBraceKind brace;
    unsigned nesting, newlines;
    bool ends_attribute;
} CFmtDeclToken;

typedef CFmtDeclToken (*CFmtDeclDescribe)(const void *token);

typedef struct CFmtDeclAnnotation {
    CFmtDeclDescribe describe;
    void (*set_type)(void *token, uint8_t type, bool finalize);
    void (*mark_block)(void *token);
    void (*force_break)(void *token);
    void *first, *last;
} CFmtDeclAnnotation;

bool cfmt_decl_is_if(CFmtDeclDescribe describe, const void *token);
bool cfmt_decl_closes_scope_after_block(CFmtDeclDescribe describe, const void *token);
unsigned cfmt_decl_max_nesting(const CFmtDeclAnnotation *line);
bool cfmt_decl_is_cpp_attribute(CFmtDeclDescribe describe, const void *token);
void cfmt_decl_annotate_constructor(const CFmtDeclAnnotation *line, bool class_scope);
// Returns whether the return type became wrapped after a declaration attribute.
bool cfmt_decl_annotate_function_layout(const CFmtDeclAnnotation *line);

#ifdef __cplusplus
}
#endif

#endif
