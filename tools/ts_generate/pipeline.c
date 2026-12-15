#include "pipeline.h"
#include "build_parse_table.h"
#include "build_tables_c.h"
#include "render.h"

#include "base/mem.h"

#include <stdio.h>

static TsFollowingSets read_following_sets(const void *context, TsRuleSymbol left, TsRuleSymbol right) {
    const TsLrClosure *closure = context;
    const TsFirstLast *next = ts_lr_first_last(closure, right);
    return (TsFollowingSets){&ts_lr_first_last(closure, left)->last, &next->first, ts_lr_reserved(closure, next->reserved)};
}

void tsgen_render_grammar(const TsGrammar *grammar, size_t abi, const TsGenVersion *version,
                          Str *parser, Str *node_types) {
    Arena arena;
    arena_init(&arena);
    TsNormalizedInput normalized = {0};
    TsExtractResult extracted = {0};
    TsExpandedVariables variables = {0};
    TsFlatGrammar flat = {0};
    TsExpandedLexical lexical = {0};
    TsDefaultAliases aliases = {0};
    TsInlineResult inlines = {0};
    TsNodeSummaries summaries = {0};
    TsLrClosure *closure = NULL;
    TsParseRows rows = {0};
    TsLexTables lex = {0};
    TsExternalLexStates external = {0};
    TsProductionInfos productions = {0};
    TsExtractSymbols symbols = {0};
    Str rendered_nodes = {0}, error = {0};

    bool ok = ts_normalize_input(grammar, &arena, &normalized, &error) &&
              ts_extract_input(grammar, &normalized, &arena, &extracted, &error);
    if (ok) {
        ts_expand_input_repeats(grammar, &normalized, &extracted, &arena, &variables);
        ok = ts_flatten_input(grammar, &extracted, &variables, &arena, &flat, &error) &&
             ts_expand_input_tokens(&normalized, &extracted, &arena, &lexical, &error) &&
             ts_finalize_input_productions(&flat, &extracted, &variables, &arena, &aliases, &inlines, &error) &&
             ts_build_input_node_types(&flat, &extracted, &variables, &aliases, &arena, &summaries, &rendered_nodes, &error);
    }
    if (ok) {
        closure = ts_lr_closure_new(&flat, &inlines, &extracted);
        ts_production_infos_init(&productions);
        const TsParseTableInput input = {grammar, &variables, &extracted, &flat, closure, &summaries};
        ok = ts_build_parse_table(&input, &rows, &productions, &error);
    }
    if (ok) {
        const TsBuildTablesInput tables = {&extracted, &variables, &lexical, &aliases, &flat, &inlines,
                                          closure, read_following_sets};
        ts_build_tables(&tables, &rows, &symbols, &lex, &external);
        const TsRenderInput input = {grammar->name, symbols.items, symbols.len, &extracted, &variables, &aliases,
                                     &flat, &summaries, &productions, &rows, &lex, &external, abi, version};
        ok = ts_render_c(&input, parser, &error);
        if (ok) str_set(node_types, str_view(&rendered_nodes));
    }

    array_free(&symbols);
    ts_production_infos_free(&productions);
    ts_external_lex_free(&external);
    ts_lex_tables_free(&lex);
    ts_parse_rows_free(&rows);
    if (closure) ts_lr_closure_free(closure);
    tsgen_node_summaries_free(&summaries);
    tsgen_inline_result_free(&inlines);
    array_free(&aliases);
    ts_expanded_lexical_free(&lexical);
    tsgen_flat_grammar_free(&flat);
    array_free(&variables);
    ts_extract_input_free(&extracted);
    tsgen_intern_output_free(&normalized.symbols);
    str_free(&rendered_nodes);
    arena_free(&arena);
    if (!ok) fprintf(stderr, "mep-ts-generate: %s\n", error.ptr ? error.ptr : "");
    str_free(&error);
    if (!ok) exit(1);
}
