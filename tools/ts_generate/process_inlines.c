#include "process_inlines.h"

#include "base/map.h"
#include "base/mem.h"

typedef ARRAY(TsInlineStepId) StepIds;

typedef struct Builder {
    const TsFlatGrammar *grammar;
    bool *inlined;
    StrMap edges_by_source;
    TsInlineResult result;
} Builder;

void tsgen_inline_result_free(TsInlineResult *result) {
    tsgen_flat_productions_free(&result->productions);
    for (size_t i = 0; i < result->edges.len; ++i) array_free(&result->edges.items[i].productions);
    array_free(&result->edges);
}

static bool invalid_inline(Str *error, const char *prefix, StrView name, const char *suffix) {
    str_clear(error);
    str_append_cstr(error, prefix);
    str_append(error, name);
    str_append_cstr(error, suffix);
    return false;
}

static bool validate_inlines(const TsInlineSymbol *symbols, size_t count, Str *error) {
    for (size_t i = 0; i < count; ++i) {
        const TsInlineSymbol inlined = symbols[i];
        if (inlined.symbol.kind == TS_RULE_EXTERNAL)
            return invalid_inline(error, "External token `", inlined.name, "` cannot be inlined");
        if (inlined.symbol.kind == TS_RULE_TERMINAL)
            return invalid_inline(error, "Token `", inlined.name, "` cannot be inlined");
        if (inlined.symbol.kind == TS_RULE_NONTERMINAL && inlined.symbol.index == 0)
            return invalid_inline(error, "Rule `", inlined.name, "` cannot be inlined because it is the first rule");
    }
    return true;
}

static const TsFlatProduction *production_for(const Builder *builder, TsInlineStepId id) {
    if (id.variable == SIZE_MAX) return &builder->result.productions.items[id.production];
    return &builder->grammar->items[id.variable].items[id.production];
}

static bool is_inlined(const Builder *builder, TsRuleSymbol symbol) {
    return symbol.kind == TS_RULE_NONTERMINAL && symbol.index < builder->grammar->len && builder->inlined[symbol.index];
}

static TsFlatProduction copy_production(const TsFlatProduction *src) {
    TsFlatProduction copy = {.dynamic_precedence = src->dynamic_precedence};
    array_resize(&copy.steps, src->steps.len);
    if (src->steps.len) memcpy(copy.steps.items, src->steps.items, src->steps.len * sizeof(*src->steps.items));
    return copy;
}

static TsFlatProduction splice(const TsFlatProduction *src, size_t index, const TsFlatProduction *insert) {
    TsFlatProduction result = {
        .dynamic_precedence = tsgen_flat_merge_dynamic_precedence(src->dynamic_precedence, insert->dynamic_precedence),
    };
    const size_t tail = src->steps.len - index - 1;
    array_resize(&result.steps, index + insert->steps.len + tail);
    if (index) memcpy(result.steps.items, src->steps.items, index * sizeof(*src->steps.items));
    if (tail) memcpy(result.steps.items + index + insert->steps.len, src->steps.items + index + 1,
                     tail * sizeof(*src->steps.items));
    const TsFlatStep *removed = &src->steps.items[index];
    for (size_t i = 0; i < insert->steps.len; ++i) {
        TsFlatStep step = insert->steps.items[i];
        if (removed->has_alias) {
            step.has_alias = true;
            step.alias = removed->alias;
            step.alias_named = removed->alias_named;
        }
        if (removed->has_field_name) {
            step.has_field_name = true;
            step.field_name = removed->field_name;
        }
        if (i + 1 == insert->steps.len) {
            if (step.precedence.kind == TS_FLAT_PREC_NONE) step.precedence = removed->precedence;
            if (step.associativity == TS_RULE_ASSOC_NONE) step.associativity = removed->associativity;
        }
        result.steps.items[index + i] = step;
    }
    return result;
}

static size_t intern_production(TsFlatProductions *productions, TsFlatProduction owned) {
    for (size_t i = 0; i < productions->len; ++i) {
        if (tsgen_flat_production_equal(&productions->items[i], &owned)) {
            array_free(&owned.steps);
            return i;
        }
    }
    array_push(productions, owned);
    return productions->len - 1;
}

static const TsInlineEdge *inline_step(Builder *builder, TsInlineStepId id) {
    const size_t key[] = {id.variable, id.production, id.step};
    bool added;
    size_t *index = strmap_put(&builder->edges_by_source, sv_make((const char *)key, sizeof(key)), &added);
    if (!added) return &builder->result.edges.items[*index];

    TsInlineEdge edge = {.source = id};
    TsFlatProductions work = ARRAY_INIT;
    array_push(&work, copy_production(production_for(builder, id)));
    while (work.len) {
        TsFlatProduction production = array_pop(&work);
        if (id.step < production.steps.len && is_inlined(builder, production.steps.items[id.step].symbol)) {
            const TsFlatProductions *choices = &builder->grammar->items[production.steps.items[id.step].symbol.index];
            // A stack processes the first replacement before later siblings.
            for (size_t i = choices->len; i > 0; --i)
                array_push(&work, splice(&production, id.step, &choices->items[i - 1]));
            array_free(&production.steps);
        } else {
            array_push(&edge.productions, intern_production(&builder->result.productions, production));
        }
    }
    array_free(&work);
    *index = builder->result.edges.len;
    array_push(&builder->result.edges, edge);
    return &array_last(&builder->result.edges);
}

static void process_production(Builder *builder, StepIds *pending, StepIds *next, size_t variable, size_t production) {
    array_push(pending, ((TsInlineStepId){variable, production, 0}));
    while (pending->len) {
        while (pending->len) {
            TsInlineStepId id = array_pop(pending);
            const TsFlatProduction *source = production_for(builder, id);
            if (id.step >= source->steps.len) continue;
            if (is_inlined(builder, source->steps.items[id.step].symbol)) {
                const TsInlineEdge *edge = inline_step(builder, id);
                for (size_t i = edge->productions.len; i > 0; --i)
                    array_push(pending, ((TsInlineStepId){SIZE_MAX, edge->productions.items[i - 1], id.step}));
            } else {
                ++id.step;
                array_push(next, id);
            }
        }
        // Advance to the next scan in the original left-to-right order.
        while (next->len) {
            const TsInlineStepId id = array_pop(next);
            array_push(pending, id);
        }
    }
}

bool tsgen_process_inlines(const TsFlatGrammar *grammar, const TsInlineSymbol *symbols, size_t count,
                           TsInlineResult *out, Str *error) {
    if (!validate_inlines(symbols, count, error)) return false;
    if (!count) {
        tsgen_inline_result_free(out);
        return true;
    }
    Builder builder = {.grammar = grammar, .inlined = xcalloc(grammar->len, sizeof(*builder.inlined))};
    for (size_t i = 0; i < count; ++i) {
        const TsRuleSymbol symbol = symbols[i].symbol;
        if (symbol.kind == TS_RULE_NONTERMINAL && symbol.index < grammar->len) builder.inlined[symbol.index] = true;
    }
    strmap_init(&builder.edges_by_source, sizeof(size_t));
    StepIds pending = ARRAY_INIT, next = ARRAY_INIT;
    for (size_t i = 0; i < grammar->len; ++i)
        for (size_t j = 0; j < grammar->items[i].len; ++j)
            process_production(&builder, &pending, &next, i, j);
    array_free(&pending);
    array_free(&next);
    strmap_free(&builder.edges_by_source);
    free(builder.inlined);
    tsgen_inline_result_free(out);
    *out = builder.result;
    return true;
}
