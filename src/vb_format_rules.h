#ifndef MEP_VB_FORMAT_RULES_H
#define MEP_VB_FORMAT_RULES_H

#include "vb_format_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

bool vb_format_verify(const VbLexTokens *source, StrView formatted, Str *error, int *line);
bool vb_format_operand(const VbLexToken *token);
int vb_format_space(VbLexToken prev, VbLexToken current, const VbLexToken *before,
                    bool attribute, bool commas_only);

typedef ARRAY(int) VbTokenIndices;

typedef struct {
    StrView raw;
    size_t first, count;
    bool inside_token;
} VbFormatLine;

typedef ARRAY(VbFormatLine) VbFormatLines;
typedef ARRAY(bool) VbFormatFlags;

typedef struct {
    VbFormatLines lines;
    VbTokenIndices indices;
    VbFormatFlags commas_only;
    bool crlf;
} VbFormatLayout;

void vb_format_index(StrView source, const VbLexTokens *tokens, VbFormatLayout *layout);
void vb_format_layout_free(VbFormatLayout *layout);

typedef struct {
    VbTokenIndices brackets;
    int base;
    bool active, in_query;
} VbFormatStatement;

void vb_format_statement_clear(VbFormatStatement *state);
void vb_format_statement_copy(VbFormatStatement *dst, const VbFormatStatement *src);
void vb_format_statement_track(VbFormatStatement *state, VbLexToken token, int line);
int vb_format_statement_indent(const VbFormatStatement *state, const VbLexTokens *tokens,
                               const int *significant, size_t count, int line, int indent);
void vb_format_statement_finish(VbFormatStatement *state, const VbLexTokens *tokens,
                                const VbFormatLayout *layout, int line);
bool vb_format_attribute_start(const VbLexToken *prev, const VbLexToken *next);

typedef enum {
    VB_BLOCK_NONE,
    VB_BLOCK_NAMESPACE, VB_BLOCK_MODULE, VB_BLOCK_CLASS, VB_BLOCK_STRUCTURE, VB_BLOCK_INTERFACE,
    VB_BLOCK_ENUM, VB_BLOCK_SUB, VB_BLOCK_FUNCTION, VB_BLOCK_OPERATOR, VB_BLOCK_PROPERTY,
    VB_BLOCK_ACCESSOR, VB_BLOCK_EVENT, VB_BLOCK_IF, VB_BLOCK_SELECT, VB_BLOCK_CASE, VB_BLOCK_FOR,
    VB_BLOCK_WHILE, VB_BLOCK_DO, VB_BLOCK_TRY, VB_BLOCK_USING, VB_BLOCK_WITH, VB_BLOCK_SYNCLOCK,
    VB_BLOCK_LAMBDASUB, VB_BLOCK_LAMBDAFUNCTION
} VbFormatBlock;

typedef struct {
    VbFormatBlock kind;
    int opener_indent, body_indent;
    VbFormatStatement saved;
} VbFormatFrame;

typedef ARRAY(VbFormatFrame) VbFormatStack;

void vb_format_stack_free(VbFormatStack *stack);
void vb_format_stack_push(VbFormatStack *stack, VbFormatBlock kind, int opener, int indent,
                          const VbFormatStatement *saved);
bool vb_format_stack_pop_to(VbFormatStack *stack, const VbFormatBlock *kinds, size_t count,
                           int *opener, VbFormatStatement *statement);
const VbFormatFrame *vb_format_stack_top(const VbFormatStack *stack);
bool vb_format_stack_in_interface(const VbFormatStack *stack);
int vb_format_stack_case(VbFormatStack *stack, int current, int indent);

bool vb_format_block_transition(VbFormatStack *stack, VbFormatStatement *stmt, const VbLexTokens *tokens,
                                const int *sig, size_t count, int indent_width, int *indent, size_t *rest);

bool vb_format_modifier(VbLexToken token);
VbFormatBlock vb_format_block_open(const VbFormatStack *stack, const VbLexTokens *tokens,
                                   const VbFormatLayout *layout, const int *sig, size_t count, int line);

VbFormatBlock vb_format_lambda(const VbLexTokens *tokens, const int *sig, size_t count, bool statement_start);
StrView vb_format_spelling(VbLexToken token, const VbLexToken *prev, const VbLexToken *prev2,
                           const VbLexToken *next);

#ifdef __cplusplus
}
#endif

#endif
