#ifndef MEP_C_AST_SOURCE_H
#define MEP_C_AST_SOURCE_H

#include "c_ast_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstSource {
    Str text;
    size_t *line_offsets;  // start of each physical line in the spliced text
    size_t line_count;
} CAstSource;

// Owns the spliced text and mapping back to physical byte positions.
CAstSource c_ast_source_splice(const StrView *lines, size_t count);
void c_ast_source_position(const CAstSource *source, size_t offset, CPos *position);
void c_ast_source_free(CAstSource *source);

#ifdef __cplusplus
}
#endif
#endif
