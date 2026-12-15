#ifndef MEP_C_FORMAT_UNWRAPPED_H
#define MEP_C_FORMAT_UNWRAPPED_H

#include "base/array.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtUnwrappedLine CFmtUnwrappedLine;
typedef ARRAY(CFmtUnwrappedLine) CFmtUnwrappedLines;

typedef struct CFmtUnwrappedNode {
    void *token;
    CFmtUnwrappedLines children;
} CFmtUnwrappedNode;

struct CFmtUnwrappedLine {
    ARRAY(CFmtUnwrappedNode) tokens;
    unsigned level, pp_level, unbraced_body_level;
    bool in_pp_directive, in_pragma_directive, in_macro_body, must_be_declaration, is_continuation;
};

typedef struct CFmtUnwrappedBuilder {
    CFmtUnwrappedLine root, *line;
    CFmtUnwrappedLines lines, directives, *destination;
    bool after_directive;
} CFmtUnwrappedBuilder;

typedef struct CFmtUnwrappedScope {
    CFmtUnwrappedLine line, *parent;
    CFmtUnwrappedLines *previous_destination;
} CFmtUnwrappedScope;

void cfmt_unwrapped_reset(CFmtUnwrappedBuilder *builder);
void cfmt_unwrapped_free(CFmtUnwrappedBuilder *builder);
// Returns true if the token follows a separate preprocessor line.
bool cfmt_unwrapped_push(CFmtUnwrappedBuilder *builder, void *token);
// Returns true if a nonempty line was emitted.
bool cfmt_unwrapped_flush(CFmtUnwrappedBuilder *builder);
void cfmt_unwrapped_enter(CFmtUnwrappedBuilder *builder, CFmtUnwrappedScope *scope, bool directive);
// Returns true if leaving the scope emitted a nonempty line.
bool cfmt_unwrapped_leave(CFmtUnwrappedBuilder *builder, CFmtUnwrappedScope *scope);

#ifdef __cplusplus
}
#endif

#endif
