#ifndef MEP_OCTAVE_EXPR_H
#define MEP_OCTAVE_EXPR_H

#include "octave_ast.h"
#include "octave_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveExprView {
    const OctaveAst *ast;
    const OctaveTokenBuffer *tokens;
} OctaveExprView;

typedef struct OctaveAssignmentTargets {
    const int *items;
    size_t count;
    int single;
} OctaveAssignmentTargets;

typedef enum OctaveAssignmentStatus {
    OCTAVE_ASSIGNMENT_OK, OCTAVE_ASSIGNMENT_EMPTY, OCTAVE_ASSIGNMENT_CONSTANT, OCTAVE_ASSIGNMENT_INVALID,
} OctaveAssignmentStatus;

typedef enum OctaveOperatorRole {
    OCTAVE_OP_NONE, OCTAVE_OP_INDEX, OCTAVE_OP_FIELD, OCTAVE_OP_INCREMENT, OCTAVE_OP_TRANSPOSE,
    OCTAVE_OP_POWER, OCTAVE_OP_PRODUCT, OCTAVE_OP_SUM,
} OctaveOperatorRole;

bool octave_assignment_operator(OctaveTokenKind kind, StrView text);
bool octave_prefix_operator(OctaveTokenKind kind, StrView text);
int octave_logical_precedence(OctaveTokenKind kind, StrView text);
OctaveOperatorRole octave_operator_role(OctaveTokenKind kind, StrView text, int min_prec);
OctaveAssignmentTargets octave_assignment_targets(const OctaveExprView *view, int lhs);
int octave_assignment_name(const OctaveExprView *view, int id);
OctaveAssignmentStatus octave_assignment_validate(const OctaveExprView *view, int lhs);
bool octave_array_contains_tilde(const OctaveExprView *view, int id);

#ifdef __cplusplus
}
#endif

#endif
