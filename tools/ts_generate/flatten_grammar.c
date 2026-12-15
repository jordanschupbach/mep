#include "flatten_grammar.h"

#include "base/map.h"
#include "base/mem.h"

typedef struct Plan {
    // A missing view joins two sequence parts. A missing plan is blank.
    const TsRuleView *view;
    const struct Plan *left, *right;
} Plan;
typedef ARRAY(const Plan *) Plans;

static const Plan *plan_new(Arena *arena, const TsRuleView *view, const Plan *left, const Plan *right) {
    Plan *plan = arena_alloc(arena, sizeof(*plan));
    *plan = (Plan){view, left, right};
    return plan;
}

static Plans extract(TsRuleRead read, TsRuleView rule, Arena *arena) {
    Plans result = ARRAY_INIT;
    if (rule.kind == TS_VIEW_SEQUENCE) {
        array_push(&result, NULL);
        for (size_t i = 0; i < rule.child_count; ++i) {
            Plans choices = extract(read, read(rule.children, i), arena);
            Plans product = ARRAY_INIT;
            for (size_t p = 0; p < result.len; ++p)
                for (size_t c = 0; c < choices.len; ++c)
                    array_push(&product, plan_new(arena, NULL, result.items[p], choices.items[c]));
            array_free(&choices);
            array_free(&result);
            result = product;
            if (!result.len) break;
        }
    } else if (rule.kind == TS_VIEW_CHOICE) {
        for (size_t i = 0; i < rule.child_count; ++i) {
            Plans choices = extract(read, read(rule.children, i), arena);
            for (size_t c = 0; c < choices.len; ++c) array_push(&result, choices.items[c]);
            array_free(&choices);
        }
    } else if (rule.kind != TS_VIEW_BLANK) {
        TsRuleView *view = arena_alloc(arena, sizeof(*view));
        *view = rule;
        if (rule.kind == TS_VIEW_METADATA || rule.kind == TS_VIEW_RESERVED) {
            Plans choices = extract(read, read(rule.children, 0), arena);
            for (size_t c = 0; c < choices.len; ++c)
                array_push(&result, plan_new(arena, view, choices.items[c], NULL));
            array_free(&choices);
        } else {
            array_push(&result, plan_new(arena, view, NULL, NULL));
        }
    } else {
        array_push(&result, NULL);
    }
    return result;
}

static bool symbol_equal(TsRuleSymbol a, TsRuleSymbol b) { return a.kind == b.kind && a.index == b.index; }

static bool precedence_equal(TsFlatPrecedence a, TsFlatPrecedence b) {
    if (a.kind != b.kind) return false;
    if (a.kind == TS_FLAT_PREC_INT) return a.integer == b.integer;
    if (a.kind == TS_FLAT_PREC_NAME) return sv_eq(a.name, b.name);
    return true;
}

static bool step_equal(const TsFlatStep *a, const TsFlatStep *b) {
    return symbol_equal(a->symbol, b->symbol) && precedence_equal(a->precedence, b->precedence) &&
        a->associativity == b->associativity && a->reserved_word_set_id == b->reserved_word_set_id &&
        a->has_alias == b->has_alias && (!a->has_alias || (a->alias_named == b->alias_named && sv_eq(a->alias, b->alias))) &&
        a->has_field_name == b->has_field_name && (!a->has_field_name || sv_eq(a->field_name, b->field_name));
}

bool tsgen_flat_production_equal(const TsFlatProduction *a, const TsFlatProduction *b) {
    if (a->dynamic_precedence != b->dynamic_precedence || a->steps.len != b->steps.len) return false;
    for (size_t i = 0; i < a->steps.len; ++i)
        if (!step_equal(&a->steps.items[i], &b->steps.items[i])) return false;
    return true;
}

static bool append_unique(TsFlatProductions *out, TsFlatProduction production) {
    for (size_t i = 0; i < out->len; ++i)
        if (tsgen_flat_production_equal(&out->items[i], &production)) return false;
    array_push(out, production);
    return true;
}

static int32_t precedence_magnitude(int32_t value) {
    // INT32_MIN has no positive representation in the signed field.
    return value == INT32_MIN ? value : abs(value);
}

int32_t tsgen_flat_merge_dynamic_precedence(int32_t prior, int32_t candidate) {
    return precedence_magnitude(candidate) > precedence_magnitude(prior) ? candidate : prior;
}

static bool apply(const Plan *plan, bool at_end, TsFlatStep scope, const StrMap *reserved,
                  TsFlatProduction *production, Str *error) {
    if (!plan) return true;
    if (!plan->view)
        return apply(plan->left, false, scope, reserved, production, error) &&
               apply(plan->right, at_end, scope, reserved, production, error);

    const TsRuleView view = *plan->view;
    if (view.kind == TS_VIEW_METADATA) {
        const TsFlatPrecedence prior_precedence = scope.precedence;
        const TsRuleAssociativity prior_assoc = scope.associativity;
        if (view.has_precedence) scope.precedence = (TsFlatPrecedence){.kind = TS_FLAT_PREC_INT, .integer = view.precedence};
        if (view.has_precedence_name)
            scope.precedence = (TsFlatPrecedence){.kind = TS_FLAT_PREC_NAME, .name = view.precedence_name};
        if (view.associativity) scope.associativity = view.associativity;
        if (view.has_alias) {
            scope.has_alias = true;
            scope.alias = view.alias;
            scope.alias_named = view.alias_named;
        }
        if (view.has_field_name) {
            scope.has_field_name = true;
            scope.field_name = view.field_name;
        }
        production->dynamic_precedence =
            tsgen_flat_merge_dynamic_precedence(production->dynamic_precedence, view.dynamic_precedence);
        const size_t start = production->steps.len;
        if (!apply(plan->left, at_end, scope, reserved, production, error)) return false;
        if (!at_end && production->steps.len != start) {
            TsFlatStep *last = &array_last(&production->steps);
            if (view.has_precedence || view.has_precedence_name) last->precedence = prior_precedence;
            if (view.associativity) last->associativity = prior_assoc;
        }
    } else if (view.kind == TS_VIEW_RESERVED) {
        const size_t *id = strmap_get(reserved, view.value);
        if (!id) {
            str_clear(error);
            str_append(error, SV_LIT("No such reserved word set: "));
            str_append(error, view.value);
            return false;
        }
        scope.reserved_word_set_id = *id;
        return apply(plan->left, at_end, scope, reserved, production, error);
    } else if (view.kind == TS_VIEW_SYMBOL) {
        scope.symbol = view.symbol;
        array_push(&production->steps, scope);
    }
    return true;
}

static bool flatten_variable(TsRuleRead read, TsRuleView rule, const StrMap *reserved, TsFlatProductions *out, Str *error) {
    Arena arena;
    arena_init(&arena);
    Plans choices = extract(read, rule, &arena);
    bool ok = true;
    for (size_t i = 0; i < choices.len && ok; ++i) {
        TsFlatProduction production = {0};
        ok = apply(choices.items[i], true, (TsFlatStep){0}, reserved, &production, error);
        if (!ok || !append_unique(out, production)) array_free(&production.steps);
    }
    array_free(&choices);
    arena_free(&arena);
    return ok;
}

static bool validate_productions(const TsFlatVariable *variables, const TsFlatGrammar *grammar, Str *error) {
    bool *used = grammar->len ? xcalloc(grammar->len, sizeof(*used)) : NULL;
    for (size_t i = 0; i < grammar->len; ++i) {
        const TsFlatProductions *productions = &grammar->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            for (size_t k = 0; k < production->steps.len; ++k) {
                const TsRuleSymbol symbol = production->steps.items[k].symbol;
                if (symbol.kind == TS_RULE_NONTERMINAL && symbol.index < grammar->len) used[symbol.index] = true;
            }
        }
    }

    const char *prefix = NULL, *suffix = NULL;
    size_t index = 0;
    for (; index < grammar->len && !suffix; ++index) {
        const TsFlatProductions *productions = &grammar->items[index];
        for (size_t j = 0; j < productions->len && !suffix; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            if (used[index] && !production->steps.len) {
                prefix = "The rule `";
                suffix = "` matches the empty string.\n"
                         "Tree-sitter does not support syntactic rules that match the empty "
                         "string\nunless they are used only as the grammar's start rule.\n";
                break;
            }
            if (variables[index].inlined)
                for (size_t k = 0; k < production->steps.len; ++k)
                    if (symbol_equal(production->steps.items[k].symbol, (TsRuleSymbol){TS_RULE_NONTERMINAL, index})) {
                        prefix = "Rule `";
                        suffix = "` cannot be inlined because it contains a reference to itself";
                        break;
                    }
        }
    }
    free(used);
    if (!suffix) return true;
    str_clear(error);
    str_append_cstr(error, prefix);
    str_append(error, variables[index - 1].name);
    str_append_cstr(error, suffix);
    return false;
}

void tsgen_flat_productions_free(TsFlatProductions *productions) {
    for (size_t j = 0; j < productions->len; ++j) array_free(&productions->items[j].steps);
    array_free(productions);
}

void tsgen_flat_grammar_free(TsFlatGrammar *grammar) {
    for (size_t i = 0; i < grammar->len; ++i) tsgen_flat_productions_free(&grammar->items[i]);
    array_free(grammar);
}

bool tsgen_flatten_grammar(const TsFlatVariable *variables, size_t count, const StrView *reserved, size_t reserved_count,
                           TsRuleRead read, TsFlatGrammar *out, Str *error) {
    StrMap ids;
    strmap_init(&ids, sizeof(size_t));
    for (size_t i = 0; i < reserved_count; ++i) *(size_t *)strmap_put(&ids, reserved[i], NULL) = i;
    TsFlatGrammar grammar = ARRAY_INIT;
    array_resize(&grammar, count);
    bool ok = true;
    for (size_t i = 0; i < count && ok; ++i)
        ok = flatten_variable(read, variables[i].rule, &ids, &grammar.items[i], error);
    strmap_free(&ids);
    if (!ok || !validate_productions(variables, &grammar, error)) {
        tsgen_flat_grammar_free(&grammar);
        return false;
    }
    tsgen_flat_grammar_free(out);
    *out = grammar;
    return true;
}
