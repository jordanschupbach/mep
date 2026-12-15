#include "render.h"
#include "render_language.h"
#include "render_lexer.h"
#include "render_parse_table.h"
#include "render_production.h"
#include "render_symbol_maps.h"

#include "base/mem.h"
#include "base/sort.h"

enum { abi_with_reserved_words = 15 };
typedef ARRAY(StrView) Texts;

typedef struct Renderer {
    const TsRenderInput *input;
    Arena scratch;
    IntMap symbol_indices, defaults;
    StrMap supertypes;
    TsRenderSymbolInput *symbols;
    Str *symbol_ids;
    size_t *public_indices;
    TsRenderProductionNames production_names;
    TsRenderResolvedAliases aliases;
    TsRenderReserved reserved;
    Str *charset_names;
    size_t generated_alias_count, dense_count, token_count;
} Renderer;

static uint64_t symbol_key(TsRuleSymbol symbol) {
    return (uint64_t)symbol.index * 8 + symbol.kind;
}

static size_t symbol_index(const Renderer *r, TsRuleSymbol symbol) {
    if (symbol.kind == TS_RULE_END_OF_EXTRA) symbol = (TsRuleSymbol){TS_RULE_END, 0};
    const size_t *index = intmap_get(&r->symbol_indices, symbol_key(symbol));
    return index ? *index : SIZE_MAX;
}

static StrView symbol_id(const void *context, TsRuleSymbol symbol) {
    const Renderer *r = context;
    const size_t index = symbol_index(r, symbol);
    if (index == SIZE_MAX) abort();
    return str_view(&r->symbol_ids[index]);
}

static size_t symbol_order(const void *context, TsRuleSymbol symbol) {
    if (symbol.kind == TS_RULE_END_OF_EXTRA) return 0;
    const size_t index = symbol_index(context, symbol);
    return index == SIZE_MAX ? 0 : index + 1;
}

static const TsDefaultAlias *default_alias(const Renderer *r, TsRuleSymbol symbol) {
    const size_t *index = intmap_get(&r->defaults, symbol_key(symbol));
    return index ? &r->input->aliases->items[*index] : NULL;
}

static TsRenderSymbolInput symbol_input(const Renderer *r, TsRuleSymbol symbol) {
    const TsRenderInput *input = r->input;
    TsRenderSymbolInput result = {.symbol = symbol, .kind = TS_RENDER_HIDDEN, .name = SV_LIT("end")};
    switch (symbol.kind) {
    case TS_RULE_NONTERMINAL: {
        const TsExtractVariable *variable = &input->variables->items[symbol.index];
        result.name = variable->name;
        result.kind = (TsRenderVariableKind)variable->kind;
        break;
    }
    case TS_RULE_TERMINAL: {
        const TsExtractToken *token = &input->extracted->tokens.items[symbol.index];
        result.name = str_view(&token->name);
        result.kind = (TsRenderVariableKind)token->kind;
        break;
    }
    case TS_RULE_EXTERNAL: {
        const TsExtractExternal *token = &input->extracted->externals.items[symbol.index];
        result.name = token->name;
        result.kind = (TsRenderVariableKind)token->kind;
        break;
    }
    case TS_RULE_END:
    case TS_RULE_END_OF_EXTRA:
        break;
    }
    const TsDefaultAlias *alias = default_alias(r, symbol);
    if (alias) {
        result.has_alias = true;
        result.alias = alias->value;
        result.alias_named = alias->named;
    }
    return result;
}

static int compare_alias(const void *left, const void *right, void *context) {
    (void)context;
    const TsRenderResolvedAlias *alias = left;
    const TsRenderAliasKey *key = right;
    const int order = sv_cmp(alias->key.name, key->name);
    return order ? order : (int)alias->key.named - (int)key->named;
}

static StrView alias_id(const void *context, TsRenderAliasKey key) {
    const Renderer *r = context;
    const size_t i = sort_lower_bound(r->aliases.items, r->aliases.len, sizeof(*r->aliases.items),
                                      &key, compare_alias, NULL);
    if (i == r->aliases.len || compare_alias(&r->aliases.items[i], &key, NULL)) return (StrView){0};
    const TsRenderResolvedAlias *alias = &r->aliases.items[i];
    if (alias->matched_symbol == SIZE_MAX) return str_view(&alias->generated_id);
    return str_view(&r->symbol_ids[r->public_indices[alias->matched_symbol]]);
}

static void init_symbols(Renderer *r) {
    const TsRenderInput *input = r->input;
    const size_t count = input->symbol_count;
    r->symbols = arena_alloc(&r->scratch, xmul(count, sizeof(*r->symbols)));
    r->symbol_ids = arena_calloc(&r->scratch, count, sizeof(*r->symbol_ids));
    r->public_indices = arena_alloc(&r->scratch, xmul(count, sizeof(*r->public_indices)));
    for (size_t i = 0; i < input->aliases->len; ++i) {
        const TsDefaultAlias *alias = &input->aliases->items[i];
        *(size_t *)intmap_put(&r->defaults, symbol_key(alias->symbol), NULL) = i;
    }
    for (size_t i = 0; i < count; ++i) {
        const TsRuleSymbol symbol = input->symbols[i];
        *(size_t *)intmap_put(&r->symbol_indices, symbol_key(symbol), NULL) = i;
        r->symbols[i] = symbol_input(r, symbol);
        if (symbol.kind == TS_RULE_TERMINAL || symbol.kind == TS_RULE_END ||
            (symbol.kind == TS_RULE_EXTERNAL && !input->extracted->externals.items[symbol.index].has_symbol))
            ++r->token_count;
    }
    ts_render_symbol_identity(r->symbols, count, r->symbol_ids, r->public_indices);
    ts_render_production_names(input->productions, &r->production_names);
    ts_render_resolve_aliases(r->symbols, count, r->production_names.aliases.items, r->production_names.aliases.len,
                              &r->aliases);
    for (size_t i = 0; i < r->aliases.len; ++i)
        if (r->aliases.items[i].matched_symbol == SIZE_MAX) ++r->generated_alias_count;
}

static void init_charsets(Renderer *r) {
    const TsLexLargeSets *sets = &r->input->lex->large_sets;
    TsRenderCharsetName *inputs = arena_alloc(&r->scratch, xmul(sets->len, sizeof(*inputs)));
    r->charset_names = arena_calloc(&r->scratch, sets->len, sizeof(*r->charset_names));
    for (size_t i = 0; i < sets->len; ++i) {
        const size_t terminal = sets->items[i].terminal;
        const StrView id = terminal == SIZE_MAX ? (StrView){0} : symbol_id(r, (TsRuleSymbol){TS_RULE_TERMINAL, terminal});
        inputs[i] = (TsRenderCharsetName){terminal, id};
    }
    ts_render_charset_names(inputs, sets->len, r->charset_names);
}

static bool is_supertype(const TsExtractSymbols *supertypes, size_t variable) {
    for (size_t i = 0; i < supertypes->len; ++i)
        if (supertypes->items[i].kind == TS_RULE_NONTERMINAL && supertypes->items[i].index == variable) return true;
    return false;
}

static void init_rows(Renderer *r) {
    const TsRenderInput *input = r->input;
    const TsParseRows *rows = input->rows;
    const TsTokenSet **sets = arena_alloc(&r->scratch, xmul(rows->len, sizeof(*sets)));
    size_t *sizes = arena_alloc(&r->scratch, xmul(rows->len, sizeof(*sizes)));
    for (size_t i = 0; i < rows->len; ++i) {
        const TsParseRow *row = &rows->items[i];
        sets[i] = &row->reserved;
        sizes[i] = row->terminals.len + row->gotos.len;
    }
    ts_render_reserved_init(&r->reserved, sets, rows->len);
    r->dense_count = ts_render_dense_prefix(sizes, rows->len, input->symbol_count);
    if (input->abi < abi_with_reserved_words) return;
    for (size_t i = 0; i < input->summaries->len; ++i) {
        if (!is_supertype(&input->extracted->supertypes, i)) continue;
        const size_t index = symbol_index(r, (TsRuleSymbol){TS_RULE_NONTERMINAL, i});
        if (index == SIZE_MAX) continue;
        bool added;
        const TsChildSummary **slot = strmap_put(&r->supertypes, str_view(&r->symbol_ids[index]), &added);
        if (added) *slot = &input->summaries->items[i].children;
    }
}

static void render_symbols(const Renderer *r, Str *out) {
    const size_t count = r->input->symbol_count;
    TsRenderSymbol *symbols = xcalloc(count + r->generated_alias_count, sizeof(*symbols));
    for (size_t i = 0; i < count; ++i) {
        const TsRenderSymbolInput input = r->symbols[i];
        symbols[i] = (TsRenderSymbol){
            .id = str_view(&r->symbol_ids[i]),
            .public_id = str_view(&r->symbol_ids[r->public_indices[i]]),
            .name = input.has_alias ? input.alias : input.name,
            .builtin = input.symbol.kind == TS_RULE_END,
            .visible = input.has_alias || input.kind == TS_RENDER_NAMED || input.kind == TS_RENDER_ANONYMOUS,
            .named = input.has_alias ? input.alias_named : input.kind == TS_RENDER_NAMED || input.kind == TS_RENDER_HIDDEN,
            .supertype = !input.has_alias && input.kind == TS_RENDER_HIDDEN && input.symbol.kind == TS_RULE_NONTERMINAL &&
                         is_supertype(&r->input->extracted->supertypes, input.symbol.index),
        };
    }
    size_t next = count;
    for (size_t i = 0; i < r->aliases.len; ++i) {
        const TsRenderResolvedAlias *alias = &r->aliases.items[i];
        if (alias->matched_symbol != SIZE_MAX) continue;
        const StrView id = str_view(&alias->generated_id);
        symbols[next++] = (TsRenderSymbol){id, id, alias->key.name, false, true, alias->key.named, false};
    }
    ts_render_symbols(symbols, next, out);
    free(symbols);
}

static void render_nonterminal_aliases(const Renderer *r, Str *out) {
    ARRAY(TsRenderAliasEntry) entries = {0};
    const TsFlatGrammar *flat = r->input->flat;
    for (size_t i = 0; i < flat->len; ++i) {
        const TsFlatProductions *productions = &flat->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            for (size_t k = 0; k < production->steps.len; ++k) {
                const TsFlatStep *step = &production->steps.items[k];
                if (!step->has_alias || step->symbol.kind != TS_RULE_NONTERMINAL) continue;
                const TsDefaultAlias *alias = default_alias(r, step->symbol);
                if (alias && alias->named == step->alias_named && sv_eq(alias->value, step->alias)) continue;
                const size_t index = symbol_index(r, step->symbol);
                if (index == SIZE_MAX) continue;
                const StrView id = alias_id(r, (TsRenderAliasKey){step->alias, step->alias_named});
                if (!id.ptr) continue;
                array_push(&entries, ((TsRenderAliasEntry){
                    step->symbol.index, str_view(&r->symbol_ids[index]),
                    str_view(&r->symbol_ids[r->public_indices[index]]), id,
                }));
            }
        }
    }
    ts_render_alias_map(entries.items, entries.len, out);
    array_free(&entries);
}

static void add_subtypes(const Renderer *r, const TsChildSummary *summary, Texts *ids) {
    for (size_t i = 0; i < summary->types.len; ++i) {
        const TsNodeChild child = summary->types.items[i];
        if (!child.alias.present) {
            const size_t index = symbol_index(r, child.symbol);
            if (index != SIZE_MAX) array_push(ids, str_view(&r->symbol_ids[index]));
            continue;
        }
        const StrView id = alias_id(r, (TsRenderAliasKey){child.alias.name, child.alias.named});
        if (id.ptr) {
            array_push(ids, id);
        } else {
            for (size_t j = 0; j < r->input->symbol_count; ++j)
                if (ts_render_matches_alias(&r->symbols[j], child.alias.name, child.alias.named))
                    array_push(ids, str_view(&r->symbol_ids[j]));
        }
    }
}

static void render_supertypes(const Renderer *r, Str *out) {
    const size_t count = strmap_len(&r->supertypes);
    if (!count) return;
    size_t *order = strmap_sorted_order(&r->supertypes);
    TsRenderSupertype *rows = xcalloc(count, sizeof(*rows));
    for (size_t i = 0; i < count; ++i) {
        const TsChildSummary *const *summary = strmap_value_at(&r->supertypes, order[i]);
        Texts ids = {0};
        add_subtypes(r, *summary, &ids);
        rows[i] = (TsRenderSupertype){strmap_key_at(&r->supertypes, order[i]), ids.items, ids.len};
    }
    ts_render_supertypes(rows, count, out);
    for (size_t i = 0; i < count; ++i) free(rows[i].subtypes);
    free(rows);
    free(order);
}

static void render_lexers(Renderer *r, Str *out) {
    const TsLexTables *lex = r->input->lex;
    const size_t count = lex->large_sets.len;
    TsRenderLexCharset *sets = arena_alloc(&r->scratch, xmul(count, sizeof(*sets)));
    for (size_t i = 0; i < count; ++i)
        sets[i] = (TsRenderLexCharset){str_view(&r->charset_names[i]), &lex->large_sets.items[i].characters, false};
    Str functions = {0};
    ts_render_lex_dfa(SV_LIT("ts_lex"), &lex->main, symbol_id, r, sets, count, &functions);
    if (r->input->extracted->has_word)
        ts_render_lex_dfa(SV_LIT("ts_lex_keywords"), &lex->keyword, symbol_id, r, sets, count, &functions);
    ts_render_lex_charsets(sets, count, out);
    str_append(out, str_view(&functions));
    str_free(&functions);
}

static void render_modes(Renderer *r, Str *out) {
    const TsParseRows *rows = r->input->rows;
    size_t *cores = arena_alloc(&r->scratch, xmul(rows->len, sizeof(*cores)));
    TsRenderLexMode *modes = arena_alloc(&r->scratch, xmul(rows->len, sizeof(*modes)));
    for (size_t i = 0; i < rows->len; ++i) {
        const TsParseRow *row = &rows->items[i];
        cores[i] = row->core_id;
        modes[i] = (TsRenderLexMode){row->lex_state_id, row->external_lex_state_id, row->end_of_extra};
    }
    // The primary states are emitted before the lex functions.
    ts_render_primary_states(cores, rows->len, out);
    render_supertypes(r, out);
    render_lexers(r, out);
    const bool with_reserved = r->input->abi >= abi_with_reserved_words;
    ts_render_lex_modes(modes, rows->len, &r->reserved, with_reserved, out);
    if (with_reserved && r->reserved.sets.len > 1) ts_render_reserved_words(&r->reserved, r, symbol_id, out);
}

static void render_external_scanner(Renderer *r, Str *out) {
    const TsExtractResult *extracted = r->input->extracted;
    const TsExternalLexStates *external = r->input->external;
    const size_t count = extracted->externals.len;
    if (!count) return;
    TsRenderExternal *tokens = arena_alloc(&r->scratch, xmul(count, sizeof(*tokens)));
    Str *names = arena_calloc(&r->scratch, count, sizeof(*names));
    for (size_t i = 0; i < count; ++i) {
        const TsExtractExternal *token = &extracted->externals.items[i];
        str_append(&names[i], SV_LIT("ts_external_token_"));
        ts_render_identifier(token->name, &names[i]);
        tokens[i] = (TsRenderExternal){str_view(&names[i]), token->has_symbol ? token->symbol : (TsRuleSymbol){TS_RULE_EXTERNAL, i}};
    }
    const TsTokenSet **states = arena_alloc(&r->scratch, xmul(external->states.len, sizeof(*states)));
    for (size_t i = 0; i < external->states.len; ++i) states[i] = &external->states.items[i];
    ts_render_external_scanner(tokens, count, states, external->states.len, r, symbol_id, out);
    for (size_t i = 0; i < count; ++i) str_free(&names[i]);
}

bool ts_render_c(const TsRenderInput *input, Str *parser, Str *error) {
    if (input->abi < 14 || input->abi > abi_with_reserved_words) {
        str_clear(error);
        str_appendf(error, "This version of Tree-sitter can only generate parsers with ABI version 14 - 15, not %zu", input->abi);
        return false;
    }
    if (input->abi >= abi_with_reserved_words && !input->version) {
        str_clear(error);
        str_appendf(error, "Metadata is required to generate ABI version %zu.\nThis means that your grammar doesn't have a "
                           "tree-sitter.json config file with an appropriate version field in the metadata table.", input->abi);
        return false;
    }
    Renderer renderer = {.input = input};
    Renderer *r = &renderer;
    arena_init(&r->scratch);
    intmap_init(&r->symbol_indices, sizeof(size_t));
    intmap_init(&r->defaults, sizeof(size_t));
    strmap_init(&r->supertypes, sizeof(const TsChildSummary *));
    init_symbols(r);
    init_charsets(r);
    init_rows(r);

    const TsGenVersion version = input->version ? *input->version : (TsGenVersion){0};
    const TsRenderLanguage language = {
        .name = input->name,
        .keyword = input->extracted->has_word ? symbol_id(r, input->extracted->word) : (StrView){0},
        .abi = input->abi, .states = input->rows->len, .large_states = r->dense_count,
        .lexer_states = input->lex->main.len, .symbols = input->symbol_count, .aliases = r->generated_alias_count,
        .tokens = r->token_count, .external_tokens = input->extracted->externals.len,
        .fields = r->production_names.fields.len, .max_alias_length = input->productions->max_length,
        .reserved_sets = r->reserved.sets.len, .max_reserved_size = r->reserved.max_size,
        .productions = input->productions->entries.len, .supertypes = strmap_len(&r->supertypes),
        .major = version.major, .minor = version.minor, .patch = version.patch,
    };
    str_clear(parser);
    ts_render_language_header(&language, parser);
    render_symbols(r, parser);
    ts_render_production_infos(input->productions, &r->production_names, alias_id, r, parser);
    render_nonterminal_aliases(r, parser);
    render_modes(r, parser);
    ts_render_parse_rows(input->rows, r->dense_count, r, symbol_order, symbol_id, parser);
    render_external_scanner(r, parser);
    ts_render_language_export(&language, parser);

    ts_render_reserved_free(&r->reserved);
    ts_render_resolved_aliases_free(&r->aliases);
    ts_render_production_names_free(&r->production_names);
    strmap_free(&r->supertypes);
    intmap_free(&r->defaults);
    intmap_free(&r->symbol_indices);
    for (size_t i = 0; i < input->symbol_count; ++i) str_free(&r->symbol_ids[i]);
    for (size_t i = 0; i < input->lex->large_sets.len; ++i) str_free(&r->charset_names[i]);
    arena_free(&r->scratch);
    return true;
}
