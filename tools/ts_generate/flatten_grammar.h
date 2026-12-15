#ifndef MEP_TS_GENERATE_FLATTEN_GRAMMAR_H
#define MEP_TS_GENERATE_FLATTEN_GRAMMAR_H

#include "base/array.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsFlatPrecKind { TS_FLAT_PREC_NONE, TS_FLAT_PREC_INT, TS_FLAT_PREC_NAME } TsFlatPrecKind;

typedef struct TsFlatPrecedence {
    TsFlatPrecKind kind;
    int32_t integer;
    StrView name;
} TsFlatPrecedence;

typedef struct TsFlatStep {
    TsRuleSymbol symbol;
    TsFlatPrecedence precedence;
    TsRuleAssociativity associativity;
    StrView alias, field_name;
    bool has_alias, alias_named, has_field_name;
    size_t reserved_word_set_id;
} TsFlatStep;

typedef struct TsFlatProduction {
    ARRAY(TsFlatStep) steps;
    int32_t dynamic_precedence;
} TsFlatProduction;

typedef ARRAY(TsFlatProduction) TsFlatProductions;
typedef ARRAY(TsFlatProductions) TsFlatGrammar;

typedef struct TsFlatVariable {
    StrView name;
    TsRuleView rule;
    bool inlined;
} TsFlatVariable;

bool tsgen_flat_production_equal(const TsFlatProduction *left, const TsFlatProduction *right);
int32_t tsgen_flat_merge_dynamic_precedence(int32_t prior, int32_t candidate);
void tsgen_flat_productions_free(TsFlatProductions *productions);
void tsgen_flat_grammar_free(TsFlatGrammar *grammar);
// On success replaces initialized output. Step strings borrow input storage.
bool tsgen_flatten_grammar(const TsFlatVariable *variables, size_t count, const StrView *reserved, size_t reserved_count,
                           TsRuleRead read, TsFlatGrammar *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
