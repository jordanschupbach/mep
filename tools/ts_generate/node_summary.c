#include "node_summary.h"
#include "base/mem.h"

static const TsChildQuantity zero = {false, false, false};
static const TsChildQuantity one = {true, true, false};

static void append_quantity(TsChildQuantity *out, TsChildQuantity child) {
    if (!child.exists) return;
    out->multiple |= out->exists || child.multiple;
    out->required |= child.required;
    out->exists = true;
}

static bool union_quantity(TsChildQuantity *out, TsChildQuantity child) {
    const TsChildQuantity merged = {out->exists || child.exists, out->required && child.required,
                                   out->multiple || child.multiple};
    const bool changed = merged.exists != out->exists || merged.required != out->required || merged.multiple != out->multiple;
    *out = merged;
    return changed;
}

static bool contains_symbol(const TsRuleSymbol *symbols, size_t count, TsRuleSymbol value) {
    for (size_t i = 0; i < count; ++i)
        if (symbols[i].kind == value.kind && symbols[i].index == value.index) return true;
    return false;
}

static const TsNodeSymbol *symbol_info(const TsNodeSummaryInput *input, TsRuleSymbol symbol) {
    switch (symbol.kind) {
        case TS_RULE_NONTERMINAL:
            return symbol.index < input->grammar->len ? &input->variables[symbol.index] : NULL;
        case TS_RULE_TERMINAL:
            return symbol.index < input->terminal_count ? &input->terminals[symbol.index] : NULL;
        case TS_RULE_EXTERNAL:
            return symbol.index < input->external_count ? &input->externals[symbol.index] : NULL;
        default:
            return NULL;
    }
}

static TsNodeVisibility child_visibility(const TsNodeSummaryInput *input, TsNodeChild child) {
    if (child.alias.present) return child.alias.named ? TS_NODE_NAMED : TS_NODE_ANONYMOUS;
    if (contains_symbol(input->supertypes, input->supertype_count, child.symbol)) return TS_NODE_NAMED;
    if (contains_symbol(input->inlines, input->inline_count, child.symbol)) return TS_NODE_HIDDEN;
    const TsNodeSymbol *info = symbol_info(input, child.symbol);
    return info ? info->visibility : TS_NODE_HIDDEN;
}

static int compare_types(TsNodeChild a, TsNodeChild b) {
    if (a.alias.present != b.alias.present) return a.alias.present ? 1 : -1;
    if (a.alias.present) {
        const int cmp = sv_cmp(a.alias.name, b.alias.name);
        return cmp ? cmp : (int)a.alias.named - (int)b.alias.named;
    }
    if (a.symbol.kind != b.symbol.kind) return a.symbol.kind < b.symbol.kind ? -1 : 1;
    return (a.symbol.index > b.symbol.index) - (a.symbol.index < b.symbol.index);
}

static bool insert_type(TsChildSummary *out, TsNodeChild child) {
    size_t lo = 0, hi = out->types.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int cmp = compare_types(out->types.items[mid], child);
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < out->types.len && !compare_types(out->types.items[lo], child)) return false;
    array_insert(&out->types, lo, child);
    return true;
}

// Propagate the first missing child per call, matching the fixed point's
// short-circuit traversal and the order in which its summaries settle.
static bool extend_types(TsChildSummary *out, const TsChildSummary *child) {
    for (size_t i = 0; i < child->types.len; ++i)
        if (insert_type(out, child->types.items[i])) return true;
    return false;
}

static TsNodeSummary make_summary(void) {
    TsNodeSummary summary = {.children.quantity = one, .unfielded.quantity = one};
    strmap_init(&summary.fields, sizeof(TsChildSummary));
    return summary;
}

static void free_summary(TsNodeSummary *summary) {
    array_free(&summary->children.types);
    array_free(&summary->unfielded.types);
    for (size_t i = 0; i < strmap_len(&summary->fields); ++i)
        array_free(&((TsChildSummary *)strmap_value_at(&summary->fields, i))->types);
    strmap_free(&summary->fields);
}

void tsgen_node_summaries_free(TsNodeSummaries *summaries) {
    for (size_t i = 0; i < summaries->len; ++i) free_summary(&summaries->items[i]);
    array_free(summaries);
}

static TsChildSummary clone_field(const TsChildSummary *field) {
    TsChildSummary copy = {.quantity = field->quantity};
    if (field->types.len) {
        array_resize(&copy.types, field->types.len);
        memcpy(copy.types.items, field->types.items, field->types.len * sizeof(*field->types.items));
    }
    return copy;
}

static TsNodeSummary clone_summary(const TsNodeSummary *summary) {
    TsNodeSummary copy = make_summary();
    copy.children = clone_field(&summary->children);
    copy.unfielded = clone_field(&summary->unfielded);
    copy.has_multi_step_production = summary->has_multi_step_production;
    for (size_t i = 0; i < strmap_len(&summary->fields); ++i) {
        TsChildSummary *out = strmap_put(&copy.fields, strmap_key_at(&summary->fields, i), NULL);
        *out = clone_field(strmap_value_at(&summary->fields, i));
    }
    return copy;
}

typedef struct ProductionSummary {
    StrMap fields;  // TsChildQuantity values.
    TsChildQuantity children, unfielded;
    bool uninitialized;
} ProductionSummary;

static TsChildSummary *field_summary(TsNodeSummary *summary, StrView name) {
    bool added;
    TsChildSummary *field = strmap_put(&summary->fields, name, &added);
    if (added) field->quantity = one;
    return field;
}

static TsChildQuantity *field_quantity(ProductionSummary *summary, StrView name) {
    bool added;
    TsChildQuantity *quantity = strmap_put(&summary->fields, name, &added);
    if (added) *quantity = zero;
    return quantity;
}

static bool append_step(const TsNodeSummaryInput *input, const TsNodeSummaries *previous, const TsFlatStep *step,
                        TsNodeSummary *summary, ProductionSummary *production) {
    TsNodeChild type = {.symbol = step->symbol};
    const TsNodeSymbol *symbol = symbol_info(input, step->symbol);
    if (step->has_alias) type.alias = (TsNodeAlias){step->alias, step->alias_named, true};
    else if (symbol) type.alias = symbol->default_alias;
    const TsNodeVisibility visibility = child_visibility(input, type);
    const bool hidden = visibility == TS_NODE_HIDDEN &&
        !contains_symbol(input->supertypes, input->supertype_count, step->symbol);
    const TsNodeSummary *child = hidden && step->symbol.kind == TS_RULE_NONTERMINAL &&
        step->symbol.index < previous->len ? &previous->items[step->symbol.index] : NULL;

    bool changed = insert_type(&summary->children, type);
    if (!hidden) append_quantity(&production->children, one);
    if (step->has_field_name) {
        TsChildSummary *field = field_summary(summary, step->field_name);
        changed |= insert_type(field, type);
        TsChildQuantity *quantity = field_quantity(production, step->field_name);
        if (child) {
            changed |= extend_types(field, &child->children);
            append_quantity(quantity, child->children.quantity);
        } else {
            append_quantity(quantity, one);
        }
    } else if (visibility == TS_NODE_NAMED) {
        append_quantity(&production->unfielded, one);
        changed |= insert_type(&summary->unfielded, type);
    }
    if (child) {
        summary->has_multi_step_production |= child->has_multi_step_production;
        for (size_t i = 0; i < strmap_len(&child->fields); ++i) {
            const StrView name = strmap_key_at(&child->fields, i);
            const TsChildSummary *field = strmap_value_at(&child->fields, i);
            append_quantity(field_quantity(production, name), field->quantity);
            changed |= extend_types(field_summary(summary, name), field);
        }
        append_quantity(&production->children, child->children.quantity);
        changed |= extend_types(&summary->children, &child->children);
        if (!step->has_field_name && child->unfielded.types.len) {
            append_quantity(&production->unfielded, child->unfielded.quantity);
            changed |= extend_types(&summary->unfielded, &child->unfielded);
        }
    }
    return changed;
}

static bool merge_production(TsNodeSummary *summary, const ProductionSummary *production) {
    bool changed = union_quantity(&summary->children.quantity, production->children);
    changed |= union_quantity(&summary->unfielded.quantity, production->unfielded);
    for (size_t i = 0; i < strmap_len(&summary->fields); ++i) {
        TsChildSummary *field = strmap_value_at(&summary->fields, i);
        const TsChildQuantity *quantity = strmap_get(&production->fields, strmap_key_at(&summary->fields, i));
        changed |= union_quantity(&field->quantity, quantity ? *quantity : zero);
    }
    return changed;
}

static bool summarize_variable(const TsNodeSummaryInput *input, TsNodeSummaries *summaries, size_t index, bool initialized) {
    TsNodeSummary summary = clone_summary(&summaries->items[index]);
    const TsFlatProductions *productions = &input->grammar->items[index];
    bool changed = false;
    for (size_t i = 0; i < productions->len; ++i) {
        const TsFlatProduction *production = &productions->items[i];
        ProductionSummary current = {0};
        strmap_init(&current.fields, sizeof(TsChildQuantity));
        summary.has_multi_step_production |= production->steps.len > 1;
        for (size_t j = 0; j < production->steps.len; ++j) {
            const TsFlatStep *step = &production->steps.items[j];
            changed |= append_step(input, summaries, step, &summary, &current);
            if (!initialized && step->symbol.index >= index) current.uninitialized = true;
        }
        if (!current.uninitialized) changed |= merge_production(&summary, &current);
        strmap_free(&current.fields);
    }
    free_summary(&summaries->items[index]);
    summaries->items[index] = summary;
    return changed;
}

static void retain_visible(const TsNodeSummaryInput *input, TsChildSummary *summary) {
    size_t write = 0;
    for (size_t i = 0; i < summary->types.len; ++i)
        if (child_visibility(input, summary->types.items[i]) != TS_NODE_HIDDEN)
            summary->types.items[write++] = summary->types.items[i];
    summary->types.len = write;
}

static bool finish(const TsNodeSummaryInput *input, TsNodeSummaries *summaries, Str *error) {
    for (size_t i = 0; i < input->supertype_count; ++i) {
        const size_t index = input->supertypes[i].index;
        if (index >= summaries->len) continue;
        if (summaries->items[index].has_multi_step_production) {
            str_set(error, SV_LIT("Grammar error: Supertype symbols must always have a single visible child, but `"));
            str_append(error, input->variables[index].name);
            str_append(error, SV_LIT("` can have multiple"));
            return false;
        }
    }
    for (size_t i = 0; i < input->supertype_count; ++i) {
        const size_t index = input->supertypes[i].index;
        if (index < summaries->len) retain_visible(input, &summaries->items[index].children);
    }
    for (size_t i = 0; i < summaries->len; ++i) {
        TsNodeSummary *summary = &summaries->items[i];
        for (size_t j = 0; j < strmap_len(&summary->fields);) {
            TsChildSummary *field = strmap_value_at(&summary->fields, j);
            retain_visible(input, field);
            if (field->types.len) {
                ++j;
            } else {
                array_free(&field->types);
                strmap_remove(&summary->fields, strmap_key_at(&summary->fields, j), NULL);
            }
        }
        retain_visible(input, &summary->unfielded);
    }
    return true;
}

bool tsgen_node_summaries(const TsNodeSummaryInput *input, TsNodeSummaries *out, Str *error) {
    TsNodeSummaries summaries = ARRAY_INIT;
    for (size_t i = 0; i < input->grammar->len; ++i) array_push(&summaries, make_summary());
    bool initialized = false, changed;
    do {
        changed = false;
        for (size_t i = 0; i < summaries.len; ++i) changed |= summarize_variable(input, &summaries, i, initialized);
        initialized = true;
    } while (changed);
    if (!finish(input, &summaries, error)) {
        tsgen_node_summaries_free(&summaries);
        return false;
    }
    tsgen_node_summaries_free(out);
    *out = summaries;
    return true;
}

static TsNodeField field_view(const TsChildSummary *field) {
    return (TsNodeField){field->types.items, field->types.len, field->quantity.multiple, field->quantity.required};
}

bool tsgen_render_node_summaries(const TsNodeSummaryInput *input, const TsNodeSummaries *summaries,
                                 const TsRuleSymbol *extras, size_t extra_count, TsJson *out, Str *error) {
    Arena arena;
    arena_init(&arena);
    TsNodeVariable *variables = arena_calloc(&arena, summaries->len, sizeof(*variables));
    ARRAY(TsNodeChild) occurrences = ARRAY_INIT;
    for (size_t i = 0; i < summaries->len; ++i) {
        const TsNodeSummary *summary = &summaries->items[i];
        const size_t count = strmap_len(&summary->fields);
        TsNodeNamedField *fields = arena_calloc(&arena, count, sizeof(*fields));
        for (size_t j = 0; j < count; ++j)
            fields[j] = (TsNodeNamedField){strmap_key_at(&summary->fields, j), field_view(strmap_value_at(&summary->fields, j))};
        const TsRuleSymbol symbol = {TS_RULE_NONTERMINAL, i};
        variables[i] = (TsNodeVariable){
            .symbol = input->variables[i],
            .fields = fields,
            .field_count = count,
            .children = field_view(&summary->children),
            .unfielded = field_view(&summary->unfielded),
            .supertype = contains_symbol(input->supertypes, input->supertype_count, symbol),
            .inlined = contains_symbol(input->inlines, input->inline_count, symbol),
        };
        const TsFlatProductions *productions = &input->grammar->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            for (size_t k = 0; k < production->steps.len; ++k) {
                const TsFlatStep *step = &production->steps.items[k];
                array_push(&occurrences, ((TsNodeChild){step->symbol, {step->alias, step->alias_named, step->has_alias}}));
            }
        }
    }
    const TsNodeTypesInput nodes = {
        .variables = variables, .variable_count = summaries->len,
        .terminals = input->terminals, .externals = input->externals,
        .terminal_count = input->terminal_count, .external_count = input->external_count,
        .occurrences = occurrences.items, .occurrence_count = occurrences.len,
        .extras = extras, .extra_count = extra_count,
    };
    const bool ok = tsgen_node_types_json(&nodes, out, error);
    array_free(&occurrences);
    arena_free(&arena);
    return ok;
}
