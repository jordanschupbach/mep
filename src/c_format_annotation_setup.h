#ifndef MEP_C_FORMAT_ANNOTATION_SETUP_H
#define MEP_C_FORMAT_ANNOTATION_SETUP_H

#include "c_format_annotated_line.h"
#include "c_format_style.h"

#ifdef __cplusplus
extern "C" {
#endif

CFmtLineType cfmt_parse_annotation_line(const void *context, void *line, CFmtAnnotationScopes *scopes);
CFmtDeclToken cfmt_describe_declaration_token(const void *token);
CFmtAnnotationPass cfmt_annotation_pass(const CFmtStyle *style,
                                      CFmtLineType (*parse)(const void *, void *, CFmtAnnotationScopes *));
void cfmt_set_layout_comment_levels(CFmtLayoutLines *lines);

#ifdef __cplusplus
}
#endif
#endif
