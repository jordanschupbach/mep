#ifndef MEP_TS_GENERATE_PARSE_GRAMMAR_H
#define MEP_TS_GENERATE_PARSE_GRAMMAR_H

#include "base/mem.h"
#include "json_c.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsRuleKind {
    TS_RULE_BLANK, TS_RULE_STRING, TS_RULE_PATTERN, TS_RULE_SYMBOL,
    TS_RULE_CHOICE, TS_RULE_SEQ, TS_RULE_REPEAT, TS_RULE_REPEAT1,
    TS_RULE_ALIAS, TS_RULE_FIELD, TS_RULE_PREC, TS_RULE_PREC_LEFT,
    TS_RULE_PREC_RIGHT, TS_RULE_PREC_DYNAMIC, TS_RULE_RESERVED,
    TS_RULE_TOKEN, TS_RULE_IMMEDIATE_TOKEN,
} TsRuleKind;

typedef struct TsRule TsRule;

typedef struct TsRules {
    TsRule *items;
    size_t len;
} TsRules;

struct TsRule {
    TsRuleKind kind;
    StrView value, flags;
    int32_t precedence;
    bool named;  // Named alias or string-valued precedence.
    TsRules children;
};

typedef struct TsVariable {
    StrView name;
    TsRule rule;
} TsVariable;

typedef struct TsNames {
    StrView *items;
    size_t len;
} TsNames;

typedef struct TsPrecEntry {
    StrView name;
    bool symbol;
} TsPrecEntry;

typedef struct TsOrdering {
    TsPrecEntry *items;
    size_t len;
} TsOrdering;

typedef struct TsReserved {
    StrView name;
    TsRules rules;
} TsReserved;

#define TS_ARENA_LIST(T) struct { T *items; size_t len; }

typedef struct TsGrammar {
    StrView name, word_token;
    bool has_word;
    TS_ARENA_LIST(TsVariable) variables;
    TsRules extras, externals;
    TS_ARENA_LIST(TsNames) conflicts;
    TS_ARENA_LIST(TsOrdering) precedences;
    TsNames supertypes, inlines;
    TS_ARENA_LIST(TsReserved) reserved;
} TsGrammar;

#undef TS_ARENA_LIST

// Arrays and generated flag strings live in arena. Other string views
// borrow from json. Neither must be released until the grammar is consumed.
bool tsgen_parse_grammar(const TsJson *json, Arena *arena, TsGrammar *grammar, Str *error);

#ifdef __cplusplus
}
#endif
#endif
