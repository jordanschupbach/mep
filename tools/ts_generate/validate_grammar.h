#ifndef MEP_TS_GENERATE_VALIDATE_GRAMMAR_H
#define MEP_TS_GENERATE_VALIDATE_GRAMMAR_H

#include "parse_grammar.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsValidationVariable {
    StrView name;
    TsRuleView rule;
} TsValidationVariable;

bool tsgen_validate_grammar(const TsValidationVariable *variables, size_t variable_count,
                            const TsOrdering *orderings, size_t order_count, TsRuleRead read, Str *error);

#ifdef __cplusplus
}
#endif
#endif
