#ifndef MEP_C_FORMAT_ANNOTATING_TOKEN_H
#define MEP_C_FORMAT_ANNOTATING_TOKEN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtAnnotatingContextKind {
    CFMT_CONTEXT_UNKNOWN,
    CFMT_CONTEXT_CTOR_INITIALIZER,
    CFMT_CONTEXT_FOR_EACH_MACRO,
    CFMT_CONTEXT_INHERITANCE_LIST,
    CFMT_CONTEXT_TEMPLATE_ARGUMENT,
    CFMT_CONTEXT_GENERIC_SELECTION,
} CFmtAnnotatingContextKind;

typedef struct CFmtAnnotatingToken {
    void *previous, *next, *matching;
    StrView text;
    uint16_t kind;
    uint8_t type;
    bool type_finalized, identifier, braced_initializer, block, closes_template;
} CFmtAnnotatingToken;

typedef struct CFmtAnnotatingOps {
    CFmtAnnotatingToken (*describe)(const void *token);
    void (*set_type)(void *token, uint8_t type);
    void (*clear_layout)(void *token);
    void (*set_nesting)(void *token, unsigned depth, unsigned binding_strength);
    void (*set_kind)(void *token, uint16_t kind);
    void (*set_finalized_type)(void *token, uint8_t type);
    bool (*is_cpp_attribute)(const void *token);
} CFmtAnnotatingOps;

typedef struct CFmtAnnotatingContext {
    CFmtAnnotatingContextKind *current_kind;
    CFmtAnnotatingContextKind first_kind;
    unsigned depth, binding_strength;
    bool *expression;
    bool must_be_declaration;
    const void *first;
    void *first_start_of_name;
    bool might_be_function, macro_body, in_pragma, in_directive;
    bool can_be_expression, saw_auto, saw_caret, class_scope;
} CFmtAnnotatingContext;

void cfmt_annotating_reset_token(const CFmtAnnotatingOps *ops, void *token);
void *cfmt_annotating_advance(const CFmtAnnotatingOps *ops, CFmtAnnotatingContext *context, void *token);

bool cfmt_annotating_ends_cast(const CFmtAnnotatingOps *ops, const void *token, bool in_directive);
uint8_t cfmt_annotating_star_amp(const CFmtAnnotatingOps *ops, const void *token, bool expression,
                                bool template_argument, bool saw_caret, bool class_scope);
uint8_t cfmt_annotating_plus_minus_caret(const CFmtAnnotatingOps *ops, const void *token);
uint8_t cfmt_annotating_increment(const CFmtAnnotatingOps *ops, const void *token);

#ifdef __cplusplus
}
#endif

#endif
