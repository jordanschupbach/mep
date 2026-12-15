#ifndef MEP_C_FORMAT_SPACING_H
#define MEP_C_FORMAT_SPACING_H

#include "base/str.h"
#include "c_format_blocks.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtSpaceToken {
    const void *previous, *next, *matching;
    StrView text;
    uint16_t kind;
    uint8_t type, directive;
    CFmtBraceKind brace;
    unsigned nesting;
    bool identifier, finalized, whitespace_before, has_children;
} CFmtSpaceToken;

typedef enum CFmtPointerAlignment {
    CFMT_POINTER_LEFT,
    CFMT_POINTER_RIGHT,
    CFMT_POINTER_MIDDLE,
} CFmtPointerAlignment;

typedef enum CFmtParensSpacing {
    CFMT_PARENS_NEVER,
    CFMT_PARENS_CONTROL_STATEMENTS,
    CFMT_PARENS_ALWAYS,
} CFmtParensSpacing;

typedef struct CFmtSpaceRules {
    CFmtSpaceToken (*describe)(const void *token);
    const void *first;
    CFmtPointerAlignment pointer_alignment;
    CFmtParensSpacing before_parens;
    bool multi_variable_decl, function_decl, has_children;
    bool preprocessor, objc_method, import;
    bool after_cast, before_assignment;
} CFmtSpaceRules;

bool cfmt_space_required_before(const CFmtSpaceRules *rules, const void *right);

#ifdef __cplusplus
}
#endif

#endif
