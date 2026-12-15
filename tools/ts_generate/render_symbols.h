#ifndef MEP_TS_GENERATE_RENDER_SYMBOLS_H
#define MEP_TS_GENERATE_RENDER_SYMBOLS_H

#include "base/array.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

void ts_render_identifier(StrView name, Str *out);
void ts_render_string_contents(StrView name, Str *out);

typedef struct TsRenderSymbol {
    StrView id, public_id, name;
    bool builtin, visible, named, supertype;
} TsRenderSymbol;

void ts_render_symbols(const TsRenderSymbol *symbols, size_t count, Str *out);

typedef enum TsRenderVariableKind {
    TS_RENDER_HIDDEN, TS_RENDER_AUXILIARY, TS_RENDER_ANONYMOUS, TS_RENDER_NAMED,
} TsRenderVariableKind;

typedef struct TsRenderSymbolInput {
    TsRuleSymbol symbol;
    TsRenderVariableKind kind;
    StrView name, alias;
    bool has_alias, alias_named;
} TsRenderSymbolInput;

bool ts_render_matches_alias(const TsRenderSymbolInput *symbol, StrView name, bool named);
// IDs are assigned in input order. Initialize each identifier to an empty
// string and free it after use. Public entries are input array indices.
void ts_render_symbol_identity(const TsRenderSymbolInput *symbols, size_t count, Str *identifiers, size_t *public_ids);

typedef struct TsRenderAliasKey {
    StrView name;
    bool named;
} TsRenderAliasKey;

typedef struct TsRenderResolvedAlias {
    TsRenderAliasKey key;
    size_t matched_symbol; // SIZE_MAX for an alias with a new identifier.
    Str generated_id;
} TsRenderResolvedAlias;

typedef ARRAY(TsRenderResolvedAlias) TsRenderResolvedAliases;

// Sorts aliases by name and namedness and resolves each unique key once.
void ts_render_resolve_aliases(const TsRenderSymbolInput *symbols, size_t count, TsRenderAliasKey *aliases,
                               size_t alias_count, TsRenderResolvedAliases *out);
void ts_render_resolved_aliases_free(TsRenderResolvedAliases *aliases);
size_t ts_render_collect_field_names(StrView *fields, size_t count);

#ifdef __cplusplus
}
#endif

#endif
