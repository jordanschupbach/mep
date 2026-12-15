#ifndef MEP_TS_GENERATE_NODE_TYPE_JSON_H
#define MEP_TS_GENERATE_NODE_TYPE_JSON_H

#include "json_c.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsNodeVisibility { TS_NODE_HIDDEN, TS_NODE_ANONYMOUS, TS_NODE_NAMED } TsNodeVisibility;

typedef struct TsNodeAlias {
    StrView name;
    bool named, present;
} TsNodeAlias;

typedef struct TsNodeChild {
    TsRuleSymbol symbol;
    TsNodeAlias alias;
} TsNodeChild;

typedef struct TsNodeField {
    const TsNodeChild *types;
    size_t count;
    bool multiple, required;
} TsNodeField;

typedef struct TsNodeNamedField {
    StrView name;
    TsNodeField field;
} TsNodeNamedField;

typedef struct TsNodeSymbol {
    StrView name;
    TsNodeVisibility visibility;
    TsNodeAlias default_alias;
} TsNodeSymbol;

typedef struct TsNodeVariable {
    TsNodeSymbol symbol;
    const TsNodeNamedField *fields;
    size_t field_count;
    TsNodeField children, unfielded;
    bool supertype, inlined;
} TsNodeVariable;

typedef struct TsNodeTypesInput {
    const TsNodeVariable *variables;
    size_t variable_count;
    const TsNodeSymbol *terminals, *externals;
    size_t terminal_count, external_count;
    const TsNodeChild *occurrences;
    size_t occurrence_count;
    const TsRuleSymbol *extras;
    size_t extra_count;
} TsNodeTypesInput;

// Input views borrow for the call. On success, replaces out with owned JSON.
bool tsgen_node_types_json(const TsNodeTypesInput *input, TsJson *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
