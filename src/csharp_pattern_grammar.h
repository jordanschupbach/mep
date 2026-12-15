#ifndef MEP_CSHARP_PATTERN_GRAMMAR_H
#define MEP_CSHARP_PATTERN_GRAMMAR_H

#include "csharp_expression_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CsGreenNode* (*primary)(void* parser, CsExpressionPrecedence precedence, bool after_is, bool switch_arm);
    CsGreenNode* (*invalid_operator)(void* parser, CsGreenNode* token, bool inequality);
    CsGreenNode* (*skip_leading)(void* parser, CsGreenNode* pattern, CsGreenNode* skipped);
} CsPatternOps;

CsGreenNode* cs_pattern_parse(void* parser, const CsUsingParserOps* tokens, const CsPatternOps* ops,
                               CsSyntaxArena* arena, CsExpressionPrecedence precedence, bool after_is, bool switch_arm);

typedef struct {
    CsGreenNode* (*missing)(void* parser);
    CsGreenNode* (*list)(void* parser, bool switch_arm);
    CsGreenNode* (*range)(void* parser);
    bool (*subpattern)(void* parser);
    CsGreenNode* (*pattern)(void* parser, CsExpressionPrecedence precedence, bool switch_arm);
    CsGreenNode* (*expression)(void* parser, CsExpressionPrecedence precedence);
    void (*mark)(void* context);
    void (*rewind)(void* context);
    CsGreenNode* (*type)(void* parser, bool after_is);
    bool (*type_suffix)(void* parser, CsExpressionPrecedence precedence);
    CsGreenNode* (*continued)(void* parser, CsGreenNode* type, CsExpressionPrecedence precedence, bool switch_arm);
} CsPrimaryPatternOps;

CsGreenNode* cs_pattern_primary(void* parser, const CsUsingParserOps* tokens, const CsPrimaryPatternOps* ops,
                                 void* context, CsExpressionPrecedence precedence, bool after_is, bool switch_arm);

typedef struct {
    bool (*identifier)(void* parser);
    bool (*valid_designation)(void* parser, bool switch_arm);
    CsGreenNode* (*designation)(void* parser, bool tuple);
    bool (*cast)(void* parser, bool switch_arm);
    CsGreenNode* (*subpatterns)(void* parser, CsGreenNode** open);
    CsGreenNode* (*property)(void* parser);
    CsGreenNode* (*misplaced)(void* parser, CsGreenNode* identifier);
    CsGreenNode* (*skip_leading)(void* parser, CsGreenNode* node, CsGreenNode* skipped);
    CsGreenNode* (*as_expression)(void* parser, CsGreenNode* type);
    CsGreenNode* (*expression_tail)(void* parser, CsGreenNode* expression, CsExpressionPrecedence precedence);
    unsigned identifier_field;
    unsigned expression_colon_field;
    unsigned pattern_field;
    unsigned expression_field;
} CsPatternContinuationOps;

bool cs_pattern_type_suffix(CsSyntaxKind kind, CsExpressionPrecedence precedence);
CsGreenNode* cs_pattern_continue(void* parser, const CsUsingParserOps* tokens, const CsPatternContinuationOps* ops,
                                   CsGreenNode* type, CsExpressionPrecedence precedence, bool switch_arm);

CsGreenNode* cs_pattern_delimited(void* parser, const CsUsingParserOps* tokens, bool list, bool switch_arm,
                                   CsGreenNode* (*items)(void*, CsGreenNode**, bool),
                                   CsGreenNode* (*designation)(void*, bool));
CsGreenNode* cs_pattern_subpattern(void* parser, const CsUsingParserOps* tokens, CsGreenNode* (*pattern)(void*),
                                    CsGreenNode* (*as_expression)(void*, CsGreenNode*));
bool cs_pattern_subpattern_start(CsSyntaxKind kind);
bool cs_pattern_list_abort(CsSyntaxKind kind, bool case_label, bool switch_arm);

typedef struct {
    CsGreenNode* (*unexpected_case)(void* parser, CsGreenNode* token);
    CsGreenNode* (*pattern)(void* parser);
    CsGreenNode* (*guard)(void* parser);
    CsGreenNode* (*eat_as)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*skip_leading)(void* parser, CsGreenNode* arm, CsGreenNode* token);
} CsSwitchExpressionOps;

CsGreenNode* cs_pattern_switch_expression(void* parser, const CsUsingParserOps* tokens, const CsSwitchExpressionOps* ops,
                                            CsSyntaxArena* arena, CsSyntaxBuilder* arms, CsGreenNode* governing,
                                            CsGreenNode* keyword);

typedef struct {
    unsigned expression;
    unsigned type;
    unsigned underscore;
    unsigned operator_token;
    unsigned name;
    unsigned left;
    unsigned dot;
    unsigned right;
    CsGreenNode* (*identifier)(CsGreenNode* token);
} CsPatternConversion;

CsGreenNode* cs_pattern_as_type(CsGreenNode* pattern, const CsPatternConversion* fields);
CsGreenNode* cs_pattern_as_expression(CsGreenNode* pattern, const CsPatternConversion* fields, bool permit_arguments);
bool cs_pattern_expression_to_type(CsGreenNode* expression, const CsPatternConversion* fields, CsGreenNode** type);
bool cs_pattern_type_to_expression(CsGreenNode* type, const CsPatternConversion* fields, bool permit_arguments,
                                    CsGreenNode** expression);

bool cs_pattern_scan_designation(void* parser, const CsUsingParserOps* tokens, bool tuple,
                                 bool (*identifier)(void*));
bool cs_pattern_valid_designation(void* parser, const CsUsingParserOps* tokens, bool switch_arm,
                                   bool (*expression_after)(void*));
bool cs_pattern_type_start(void* parser, const CsUsingParserOps* tokens, bool (*tuple)(void*),
                            bool (*pointer)(void*));

#ifdef __cplusplus
}
#endif

#endif
