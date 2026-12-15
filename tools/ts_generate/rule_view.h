#ifndef MEP_TS_GENERATE_RULE_VIEW_H
#define MEP_TS_GENERATE_RULE_VIEW_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsRuleViewKind {
    TS_VIEW_BLANK,
    TS_VIEW_STRING,
    TS_VIEW_PATTERN,
    TS_VIEW_CHOICE,
    TS_VIEW_SEQUENCE,
    TS_VIEW_REPEAT,
    TS_VIEW_METADATA,
    TS_VIEW_RESERVED,
    TS_VIEW_NAMED_SYMBOL,
    TS_VIEW_SYMBOL,
} TsRuleViewKind;

typedef enum TsRuleSymbolKind {
    TS_RULE_EXTERNAL, TS_RULE_END, TS_RULE_END_OF_EXTRA, TS_RULE_TERMINAL, TS_RULE_NONTERMINAL,
} TsRuleSymbolKind;

typedef struct TsRuleSymbol {
    TsRuleSymbolKind kind;
    size_t index;
} TsRuleSymbol;

typedef enum TsRuleAssociativity {
    TS_RULE_ASSOC_NONE, TS_RULE_ASSOC_LEFT, TS_RULE_ASSOC_RIGHT,
} TsRuleAssociativity;

// Borrowed view of a normalized grammar rule. The reader indexes the child
// collection without copying it or depending on its representation.
typedef struct TsRuleView {
    TsRuleViewKind kind;
    StrView value, precedence_name;
    bool has_precedence_name;
    size_t child_count;
    const void *children;
    TsRuleSymbol symbol;
    StrView alias, field_name;
    TsRuleAssociativity associativity;
    int32_t precedence, dynamic_precedence;
    bool has_alias, alias_named, has_field_name;
    bool has_precedence, immediate, case_insensitive, is_token;
} TsRuleView;

typedef TsRuleView (*TsRuleRead)(const void *rules, size_t index);

typedef struct TsMutableRuleView {
    TsRuleView rule;
    void *children;
} TsMutableRuleView;

typedef TsMutableRuleView (*TsMutableRuleRead)(void *rules, size_t index);

#ifdef __cplusplus
}
#endif
#endif
