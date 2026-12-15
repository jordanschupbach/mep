#ifndef MEP_C_FORMAT_SCOPE_ANNOTATION_H
#define MEP_C_FORMAT_SCOPE_ANNOTATION_H

#include "base/map.h"
#include "c_format_annotation_pass.h"
#include "c_format_annotating_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtScopeToken {
    void *previous, *next;
    StrView text;
    uint16_t kind, parent_bracket;
    uint8_t type;
    void *matching;
    unsigned newlines, selector_parts, block_parameters, parameters, width;
    bool unescaped_newline, identifier, braced_initializer, block, type_finalized;
} CFmtScopeToken;

typedef struct CFmtScopeAnnotation {
    void *context;
    void *(*current)(void *context);
    void (*set_current)(void *context, void *token);
    CFmtScopeToken (*describe)(const void *token);
    void (*advance)(void *context);
    bool (*consume)(void *context);
    unsigned (*depth)(void *context);
    bool (*expression)(void *context, unsigned levels_out);
    void (*enter)(void *context, uint16_t kind, unsigned binding_increase);
    void (*leave)(void *context);
    void (*set_mode)(void *context, bool expression, CFmtAnnotatingContextKind kind);
    void (*parent_bracket)(void *context, void *token);
    void (*match)(void *left, void *right);
    void (*set_type)(void *token, uint8_t type);
    void (*finalize)(void *token);
    void (*count_parameter)(void *context, void *left, void *token);
    IntMap *failed_angles;
} CFmtScopeAnnotation;

void cfmt_annotate_less(const CFmtScopeAnnotation *parser, void *left);
bool cfmt_annotate_untouchable_parens(const CFmtScopeAnnotation *parser);

typedef enum CFmtScopeFlags {
    CFMT_SCOPE_EXPRESSION = 1u << 0,
    CFMT_SCOPE_CAN_BE_EXPRESSION = 1u << 1,
    CFMT_SCOPE_CARET = 1u << 2,
    CFMT_SCOPE_RANGE_COLON = 1u << 3,
    CFMT_SCOPE_ATTRIBUTE = 1u << 4,
    CFMT_SCOPE_OBJC_COLON = 1u << 5,
    CFMT_SCOPE_DICT_COLON = 1u << 6,
} CFmtScopeFlags;

typedef enum CFmtParameterPacking {
    CFMT_PACK_BIN,
    CFMT_PACK_ONE_PER_LINE,
    CFMT_PACK_INCONCLUSIVE,
} CFmtParameterPacking;

typedef struct CFmtParenAnnotation {
    const CFmtScopeAnnotation *scope;
    unsigned (*flags)(void *context, unsigned levels_out);
    void (*set_flag)(void *context, CFmtScopeFlags flag, bool enabled);
    void (*set_finalized_type)(void *token, uint8_t type);
    void (*set_packing)(void *token, CFmtParameterPacking packing);
    bool in_directive, must_be_declaration, macro_in_scope;
} CFmtParenAnnotation;

bool cfmt_annotate_parens(const CFmtParenAnnotation *parser, bool if_condition);

typedef struct CFmtBracketAnnotation {
    const CFmtScopeAnnotation *scope;
    unsigned (*flags)(void *context, unsigned levels_out);
    void (*set_flag)(void *context, CFmtScopeFlags flag, bool enabled);
    CFmtAnnotatingContextKind (*mode)(void *context);
    void (*overwrite_type)(void *token, uint8_t type);
    void (*set_attribute_end)(void *token, bool value);
    bool (*is_attribute_group)(const void *token);
    void *(*first_selector)(void *context);
    void (*set_first_selector)(void *context, void *token);
    unsigned (*longest_selector)(void *context);
    void (*set_selector_parts)(void *token, unsigned count);
    void (*set_selector_length)(void *token, unsigned length);
    void (*set_parameters)(void *token, unsigned count);
    void *first;
    bool in_pragma;
} CFmtBracketAnnotation;

bool cfmt_annotate_square(const CFmtBracketAnnotation *parser);
bool cfmt_annotate_brace(const CFmtBracketAnnotation *parser, CFmtAnnotationScopes *scopes);

#ifdef __cplusplus
}
#endif

#endif
