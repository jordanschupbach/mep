#include "normalize_input.h"

#include "validate_grammar.h"
#include "expand_repeats.h"

static TsNormalizedRule *children(Arena *arena, size_t count) {
    return count ? arena_alloc(arena, xmul(count, sizeof(TsNormalizedRule))) : NULL;
}

typedef ARRAY(TsNormalizedRule) RuleChoices;

static bool same_metadata(TsRuleView a, TsRuleView b) {
    if (a.has_precedence != b.has_precedence || a.has_precedence_name != b.has_precedence_name ||
        a.dynamic_precedence != b.dynamic_precedence || a.associativity != b.associativity ||
        a.immediate != b.immediate || a.is_token != b.is_token ||
        a.has_alias != b.has_alias || a.has_field_name != b.has_field_name) return false;
    if (a.has_precedence) {
        if (a.has_precedence_name ? !sv_eq(a.precedence_name, b.precedence_name) : a.precedence != b.precedence)
            return false;
    }
    if (a.has_alias && (a.alias_named != b.alias_named || !sv_eq(a.alias, b.alias))) return false;
    return !a.has_field_name || sv_eq(a.field_name, b.field_name);
}

static bool same_rule(TsNormalizedRule a, TsNormalizedRule b) {
    if (a.view.kind != b.view.kind) return false;
    switch (a.view.kind) {
    case TS_VIEW_STRING:
    case TS_VIEW_NAMED_SYMBOL:
        return sv_eq(a.view.value, b.view.value);
    case TS_VIEW_PATTERN:
        return sv_eq(a.view.value, b.view.value) && sv_eq(a.flags, b.flags);
    case TS_VIEW_SYMBOL:
        return a.view.symbol.kind == b.view.symbol.kind && a.view.symbol.index == b.view.symbol.index;
    case TS_VIEW_METADATA:
        if (!same_metadata(a.view, b.view)) return false;
        break;
    case TS_VIEW_RESERVED:
        if (!sv_eq(a.view.value, b.view.value)) return false;
        break;
    default: break;
    }
    if (a.view.child_count != b.view.child_count) return false;
    const TsNormalizedRule *left = a.view.children, *right = b.view.children;
    for (size_t i = 0; i < a.view.child_count; ++i)
        if (!same_rule(left[i], right[i])) return false;
    return true;
}

static void append_choice(RuleChoices *unique, TsNormalizedRule member) {
    if (member.view.kind == TS_VIEW_CHOICE) {
        const TsNormalizedRule *parts = member.view.children;
        for (size_t i = 0; i < member.view.child_count; ++i) append_choice(unique, parts[i]);
        return;
    }
    size_t i = 0;
    while (i < unique->len && !same_rule(unique->items[i], member)) ++i;
    if (i == unique->len) array_push(unique, member);
}

static TsNormalizedRule finish_choice(RuleChoices *unique, Arena *arena) {
    TsNormalizedRule *members = children(arena, unique->len);
    if (unique->len) memcpy(members, unique->items, unique->len * sizeof(*members));
    const TsNormalizedRule result = {.view = {.kind = TS_VIEW_CHOICE, .children = members, .child_count = unique->len}};
    array_free(unique);
    return result;
}

static TsNormalizedRule normalize_choice(const TsRule *rule, Arena *arena) {
    RuleChoices unique = ARRAY_INIT;
    for (size_t i = 0; i < rule->children.len; ++i)
        append_choice(&unique, ts_normalize_rule(&rule->children.items[i], arena));
    return finish_choice(&unique, arena);
}

static void metadata(TsRuleView *view, const TsRule *source) {
    switch (source->kind) {
    case TS_RULE_ALIAS:
        view->has_alias = true;
        view->alias = source->value;
        view->alias_named = source->named;
        break;
    case TS_RULE_FIELD:
        view->has_field_name = true;
        view->field_name = source->value;
        break;
    case TS_RULE_PREC:
    case TS_RULE_PREC_LEFT:
    case TS_RULE_PREC_RIGHT:
        view->has_precedence = true;
        view->has_precedence_name = source->named;
        view->precedence = source->precedence;
        view->precedence_name = source->value;
        if (source->kind == TS_RULE_PREC_LEFT) view->associativity = TS_RULE_ASSOC_LEFT;
        if (source->kind == TS_RULE_PREC_RIGHT) view->associativity = TS_RULE_ASSOC_RIGHT;
        break;
    case TS_RULE_PREC_DYNAMIC:
        view->dynamic_precedence = source->precedence;
        break;
    case TS_RULE_TOKEN:
    case TS_RULE_IMMEDIATE_TOKEN:
        view->is_token = true;
        view->immediate = source->kind == TS_RULE_IMMEDIATE_TOKEN;
        break;
    default: break;
    }
}

static TsNormalizedRule normalize_metadata(const TsRule *rule, Arena *arena) {
    TsNormalizedRule inner = ts_normalize_rule(&rule->children.items[0], arena);
    if (inner.view.kind == TS_VIEW_METADATA && !inner.view.is_token) {
        metadata(&inner.view, rule);
        return inner;
    }
    TsNormalizedRule *child = children(arena, 1);
    *child = inner;
    TsNormalizedRule result = {.view = {.kind = TS_VIEW_METADATA, .children = child, .child_count = 1}};
    metadata(&result.view, rule);
    return result;
}

TsNormalizedRule ts_normalize_rule(const TsRule *rule, Arena *arena) {
    TsNormalizedRule result = {.view = {.value = rule->value}, .flags = rule->flags};
    switch (rule->kind) {
    case TS_RULE_BLANK: result.view.kind = TS_VIEW_BLANK; break;
    case TS_RULE_STRING: result.view.kind = TS_VIEW_STRING; break;
    case TS_RULE_PATTERN: result.view.kind = TS_VIEW_PATTERN; break;
    case TS_RULE_SYMBOL: result.view.kind = TS_VIEW_NAMED_SYMBOL; break;
    case TS_RULE_CHOICE: return normalize_choice(rule, arena);
    case TS_RULE_SEQ: result.view.kind = TS_VIEW_SEQUENCE; break;
    case TS_RULE_REPEAT1: result.view.kind = TS_VIEW_REPEAT; break;
    case TS_RULE_RESERVED: result.view.kind = TS_VIEW_RESERVED; break;
    case TS_RULE_REPEAT: {
        TsNormalizedRule *repeat_child = children(arena, 1);
        *repeat_child = ts_normalize_rule(&rule->children.items[0], arena);
        TsNormalizedRule *choice = children(arena, 2);
        choice[0] = (TsNormalizedRule){.view = {.kind = TS_VIEW_REPEAT, .children = repeat_child, .child_count = 1}};
        choice[1] = (TsNormalizedRule){.view = {.kind = TS_VIEW_BLANK}};
        return (TsNormalizedRule){.view = {.kind = TS_VIEW_CHOICE, .children = choice, .child_count = 2}};
    }
    case TS_RULE_ALIAS:
    case TS_RULE_FIELD:
    case TS_RULE_PREC:
    case TS_RULE_PREC_LEFT:
    case TS_RULE_PREC_RIGHT:
    case TS_RULE_PREC_DYNAMIC:
    case TS_RULE_TOKEN:
    case TS_RULE_IMMEDIATE_TOKEN:
        return normalize_metadata(rule, arena);
    default:
        // Parsed input cannot contain an already-resolved symbol.
        return (TsNormalizedRule){.view = {.kind = TS_VIEW_SYMBOL}};
    }
    TsNormalizedRule *members = children(arena, rule->children.len);
    for (size_t i = 0; i < rule->children.len; ++i) members[i] = ts_normalize_rule(&rule->children.items[i], arena);
    result.view.children = members;
    result.view.child_count = rule->children.len;
    return result;
}

static TsRuleView read_rule(const void *rules, size_t index) {
    const TsNormalizedRule rule = ((const TsNormalizedRule *)rules)[index];
    TsRuleView view = rule.view;
    if (view.kind == TS_VIEW_PATTERN) view.case_insensitive = sv_find_char(rule.flags, 'i', 0) != SV_NPOS;
    if (view.has_precedence_name) view.has_precedence = false;
    return view;
}

static TsMutableRuleView read_mutable_rule(void *rules, size_t index) {
    const TsRuleView rule = read_rule(rules, index);
    return (TsMutableRuleView){rule, (void *)rule.children};
}

static void replace_symbol(void *rules, size_t index, TsInternSymbol symbol) {
    TsNormalizedRule *rule = &((TsNormalizedRule *)rules)[index];
    const TsRuleSymbolKind kind = symbol.kind == TS_INTERN_NONTERMINAL ? TS_RULE_NONTERMINAL : TS_RULE_EXTERNAL;
    *rule = (TsNormalizedRule){.view = {.kind = TS_VIEW_SYMBOL, .symbol = {kind, symbol.index}}};
}

static TsNormalizedRule *normalize_rules(TsRules rules, Arena *arena) {
    TsNormalizedRule *normalized = children(arena, rules.len);
    for (size_t i = 0; i < rules.len; ++i) normalized[i] = ts_normalize_rule(&rules.items[i], arena);
    return normalized;
}

bool ts_normalize_input(const TsGrammar *grammar, Arena *arena, TsNormalizedInput *out, Str *error) {
    const size_t count = grammar->variables.len;
    out->variables = children(arena, count);
    TsValidationVariable *validation = arena_alloc(arena, xmul(count, sizeof(*validation)));
    StrView *variable_names = arena_alloc(arena, xmul(count, sizeof(*variable_names)));
    for (size_t i = 0; i < count; ++i) {
        const TsVariable var = grammar->variables.items[i];
        variable_names[i] = var.name;
        out->variables[i] = ts_normalize_rule(&var.rule, arena);
        validation[i] = (TsValidationVariable){var.name, out->variables[i].view};
    }
    if (!tsgen_validate_grammar(validation, count, grammar->precedences.items, grammar->precedences.len, read_rule, error))
        return false;

    out->externals = normalize_rules(grammar->externals, arena);
    out->extras = normalize_rules(grammar->extras, arena);
    StrView *external_names = arena_alloc(arena, xmul(grammar->externals.len, sizeof(*external_names)));
    for (size_t i = 0; i < grammar->externals.len; ++i)
        external_names[i] = out->externals[i].view.kind == TS_VIEW_NAMED_SYMBOL ? out->externals[i].view.value : (StrView){0};
    out->external_names = external_names;
    out->reserved = arena_alloc(arena, xmul(grammar->reserved.len, sizeof(*out->reserved)));
    for (size_t i = 0; i < grammar->reserved.len; ++i) {
        const TsRules rules = grammar->reserved.items[i].rules;
        out->reserved[i] = (TsInternRules){normalize_rules(rules, arena), rules.len};
    }
    TsInternNames *conflicts = arena_alloc(arena, xmul(grammar->conflicts.len, sizeof(*conflicts)));
    for (size_t i = 0; i < grammar->conflicts.len; ++i)
        conflicts[i] = (TsInternNames){grammar->conflicts.items[i].items, grammar->conflicts.items[i].len};

    const TsInternInput input = {
        .variables = {out->variables, count}, .externals = {out->externals, grammar->externals.len},
        .extras = {out->extras, grammar->extras.len}, .variable_names = variable_names, .external_names = external_names,
        .reserved = out->reserved, .reserved_count = grammar->reserved.len,
        .supertypes = {grammar->supertypes.items, grammar->supertypes.len},
        .inlines = {grammar->inlines.items, grammar->inlines.len},
        .conflicts = conflicts, .conflict_count = grammar->conflicts.len,
        .word = grammar->word_token, .has_word = grammar->has_word,
    };
    return tsgen_intern_symbols(&input, (TsInternRuleOps){read_mutable_rule, replace_symbol}, &out->symbols, error);
}

static bool rules_equal(const void *left, const void *right, size_t index) {
    return same_rule(*(const TsNormalizedRule *)left, ((const TsNormalizedRule *)right)[index]);
}

static TsNormalizedRule clone_tree(TsNormalizedRule rule) {
    const TsNormalizedRule *original = rule.view.children;
    const size_t count = rule.view.child_count;
    if (count) {
        TsNormalizedRule *copy = xmalloc(xmul(count, sizeof(*copy)));
        for (size_t i = 0; i < count; ++i) copy[i] = clone_tree(original[i]);
        rule.view.children = copy;
    }
    return rule;
}

static void *clone_extract_rule(const void *rules, size_t index) {
    TsNormalizedRule *copy = xmalloc(sizeof(*copy));
    *copy = clone_tree(((const TsNormalizedRule *)rules)[index]);
    return copy;
}

static void free_tree(TsNormalizedRule rule) {
    const TsNormalizedRule *members = rule.view.children;
    for (size_t i = 0; i < rule.view.child_count; ++i) free_tree(members[i]);
    free((void *)members);
}

static void free_extract_rule(void *rule) {
    free_tree(*(const TsNormalizedRule *)rule);
    free(rule);
}

static void replace_extract_symbol(void *rules, size_t index, TsRuleSymbol symbol) {
    ((TsNormalizedRule *)rules)[index] = (TsNormalizedRule){.view = {.kind = TS_VIEW_SYMBOL, .symbol = symbol}};
}

static TsExtractOps extract_ops(void) {
    return (TsExtractOps){read_rule, read_mutable_rule, rules_equal, clone_extract_rule, free_extract_rule,
                          replace_extract_symbol};
}

void ts_extract_input_free(TsExtractResult *result) {
    tsgen_extract_result_free(result, extract_ops());
}

static TsRuleSymbol extract_symbol(TsInternSymbol symbol) {
    return (TsRuleSymbol){symbol.kind == TS_INTERN_NONTERMINAL ? TS_RULE_NONTERMINAL : TS_RULE_EXTERNAL, symbol.index};
}

static TsExtractSymbolList extract_symbols(Arena *arena, TsInternSymbols symbols) {
    TsRuleSymbol *list = arena_alloc(arena, xmul(symbols.len, sizeof(*list)));
    for (size_t i = 0; i < symbols.len; ++i) list[i] = extract_symbol(symbols.items[i]);
    return (TsExtractSymbolList){list, symbols.len};
}

static TsExtractKind variable_kind(StrView name) {
    return tsgen_name_is_hidden(name) ? TS_EXTRACT_HIDDEN : TS_EXTRACT_NAMED;
}

bool ts_extract_input(const TsGrammar *grammar, TsNormalizedInput *normalized, Arena *arena,
                      TsExtractResult *out, Str *error) {
    const size_t count = grammar->variables.len;
    const size_t external_count = grammar->externals.len;
    const TsInternOutput *symbols = &normalized->symbols;
    TsExtractVariable *variables = arena_alloc(arena, xmul(count, sizeof(*variables)));
    TsExtractVariable *externals = arena_alloc(arena, xmul(external_count, sizeof(*externals)));
    const TsExtractSymbolList supertypes = extract_symbols(arena, symbols->supertypes);
    for (size_t i = 0; i < count; ++i) {
        const StrView name = grammar->variables.items[i].name;
        variables[i] = (TsExtractVariable){name, variable_kind(name), &normalized->variables[i]};
    }
    for (size_t i = 0; i < supertypes.len; ++i)
        if (supertypes.items[i].kind == TS_RULE_NONTERMINAL) variables[supertypes.items[i].index].kind = TS_EXTRACT_HIDDEN;
    for (size_t i = 0; i < external_count; ++i) {
        const StrView name = normalized->external_names[i];
        externals[i] = (TsExtractVariable){name, name.ptr ? variable_kind(name) : TS_EXTRACT_ANONYMOUS,
                                           &normalized->externals[i]};
    }

    TsExtractRuleList *reserved = arena_alloc(arena, xmul(grammar->reserved.len, sizeof(*reserved)));
    for (size_t i = 0; i < grammar->reserved.len; ++i)
        reserved[i] = (TsExtractRuleList){normalized->reserved[i].items, normalized->reserved[i].len};
    TsExtractSymbolList *conflicts = arena_alloc(arena, xmul(symbols->conflicts.len, sizeof(*conflicts)));
    for (size_t i = 0; i < symbols->conflicts.len; ++i) conflicts[i] = extract_symbols(arena, symbols->conflicts.items[i]);

    const TsExtractInput input = {
        .variables = variables, .externals = externals, .variable_count = count, .external_count = external_count,
        .extras = {normalized->extras, grammar->extras.len}, .reserved = reserved, .reserved_count = grammar->reserved.len,
        .conflicts = conflicts, .conflict_count = symbols->conflicts.len, .supertypes = supertypes,
        .inlines = extract_symbols(arena, symbols->inlines), .word = extract_symbol(symbols->word), .has_word = symbols->has_word,
    };
    return tsgen_extract_tokens(&input, extract_ops(), out, error);
}

static size_t repeat_hash(const void *rules, size_t index) {
    const TsNormalizedRule rule = ((const TsNormalizedRule *)rules)[index];
    const TsRuleView v = rule.view;
    size_t hash = (size_t)v.kind + 1;
    switch (v.kind) {
    case TS_VIEW_STRING:
    case TS_VIEW_NAMED_SYMBOL:
    case TS_VIEW_RESERVED:
        hash = hash * 31 + sv_hash(v.value);
        break;
    case TS_VIEW_PATTERN:
        hash = (hash * 31 + sv_hash(v.value)) * 31 + sv_hash(rule.flags);
        break;
    case TS_VIEW_SYMBOL:
        return (hash * 31 + v.symbol.kind) * 31 + v.symbol.index;
    default:
        break;
    }
    for (size_t i = 0; i < v.child_count; ++i) hash = hash * 31 + repeat_hash(v.children, i);
    return hash;
}

typedef struct RepeatContext {
    Arena *arena;
    TsExpandedVariables *variables;
} RepeatContext;

static TsNormalizedRule wrap_repeat(RepeatContext *context, size_t symbol, TsNormalizedRule body) {
    TsNormalizedRule *pair = children(context->arena, 2);
    replace_extract_symbol(pair, 0, (TsRuleSymbol){TS_RULE_NONTERMINAL, symbol});
    pair[1] = pair[0];
    const TsNormalizedRule sequence = {.view = {.kind = TS_VIEW_SEQUENCE, .children = pair, .child_count = 2}};
    RuleChoices choices = ARRAY_INIT;
    append_choice(&choices, sequence);
    append_choice(&choices, body);
    return finish_choice(&choices, context->arena);
}

static void replace_repeat_symbol(void *rules, size_t index, size_t symbol) {
    replace_extract_symbol(rules, index, (TsRuleSymbol){TS_RULE_NONTERMINAL, symbol});
}

static void wrap_promoted(void *data, void *rule, size_t symbol) {
    RepeatContext *context = data;
    TsNormalizedRule *root = rule;
    const TsNormalizedRule *body = root->view.children;
    *root = wrap_repeat(context, symbol, *body);
}

static void append_auxiliary(void *data, StrView name, size_t symbol, const void *body) {
    RepeatContext *context = data;
    TsNormalizedRule *rule = children(context->arena, 1);
    *rule = wrap_repeat(context, symbol, *(const TsNormalizedRule *)body);
    const StrView owned_name = sv_make(arena_strndup(context->arena, name.ptr, name.len), name.len);
    array_push(context->variables, ((TsExtractVariable){owned_name, TS_EXTRACT_AUXILIARY, rule}));
}

void ts_expand_input_repeats(const TsGrammar *grammar, TsNormalizedInput *normalized,
                             TsExtractResult *extracted, Arena *arena, TsExpandedVariables *out) {
    const size_t count = extracted->variables.len;
    TsRepeatVariable *repeat_vars = arena_alloc(arena, xmul(count, sizeof(*repeat_vars)));
    for (size_t i = 0; i < count; ++i) {
        const size_t original = extracted->variables.items[i];
        const StrView name = grammar->variables.items[original].name;
        void *rule = &normalized->variables[original];
        array_push(out, ((TsExtractVariable){name, variable_kind(name), rule}));
    }
    for (size_t i = 0; i < extracted->supertypes.len; ++i) {
        const TsRuleSymbol symbol = extracted->supertypes.items[i];
        if (symbol.kind == TS_RULE_NONTERMINAL) out->items[symbol.index].kind = TS_EXTRACT_HIDDEN;
    }
    for (size_t i = 0; i < count; ++i) {
        const TsExtractVariable variable = out->items[i];
        repeat_vars[i] = (TsRepeatVariable){variable.rule, variable.name, variable.kind == TS_EXTRACT_HIDDEN, false};
    }
    RepeatContext context = {arena, out};
    const TsRepeatOps ops = {read_mutable_rule, repeat_hash, rules_equal, clone_extract_rule, free_extract_rule,
                             replace_repeat_symbol, wrap_promoted, append_auxiliary};
    tsgen_expand_repeats(repeat_vars, count, ops, &context);
    for (size_t i = 0; i < count; ++i)
        if (repeat_vars[i].promoted) out->items[i].kind = TS_EXTRACT_AUXILIARY;

    size_t kept = 0;
    for (size_t i = 0; i < extracted->inlines.len; ++i) {
        const TsRuleSymbol symbol = extracted->inlines.items[i];
        if (symbol.kind != TS_RULE_NONTERMINAL || !repeat_vars[symbol.index].promoted)
            extracted->inlines.items[kept++] = symbol;
    }
    extracted->inlines.len = kept;
}

bool ts_flatten_input(const TsGrammar *grammar, const TsExtractResult *extracted, const TsExpandedVariables *expanded,
                      Arena *arena, TsFlatGrammar *out, Str *error) {
    TsFlatVariable *variables = arena_alloc(arena, xmul(expanded->len, sizeof(*variables)));
    for (size_t i = 0; i < expanded->len; ++i) {
        const TsExtractVariable variable = expanded->items[i];
        variables[i] = (TsFlatVariable){variable.name, read_rule(variable.rule, 0), false};
    }
    for (size_t i = 0; i < extracted->inlines.len; ++i) {
        const TsRuleSymbol symbol = extracted->inlines.items[i];
        if (symbol.kind == TS_RULE_NONTERMINAL) variables[symbol.index].inlined = true;
    }

    const size_t count = grammar->reserved.len;
    StrView *reserved = arena_alloc(arena, xmul(count, sizeof(*reserved)));
    for (size_t i = 0; i < count; ++i) reserved[i] = grammar->reserved.items[i].name;
    return tsgen_flatten_grammar(variables, expanded->len, reserved, count, read_rule, out, error);
}

static TsRuleView lexical_separator(const TsNormalizedInput *normalized, const TsExtractResult *extracted, Arena *arena) {
    const TsNormalizedRule blank = {.view = {.kind = TS_VIEW_BLANK}};
    if (!extracted->separators.len) return blank.view;
    RuleChoices alternatives = ARRAY_INIT;
    for (size_t i = 0; i < extracted->separators.len; ++i)
        append_choice(&alternatives, normalized->extras[extracted->separators.items[i]]);
    append_choice(&alternatives, blank);
    TsNormalizedRule *choice = children(arena, 1);
    *choice = finish_choice(&alternatives, arena);
    return (TsRuleView){.kind = TS_VIEW_REPEAT, .children = choice, .child_count = 1};
}

bool ts_expand_input_tokens(const TsNormalizedInput *normalized, const TsExtractResult *extracted,
                            Arena *arena, TsExpandedLexical *out, Str *error) {
    const TsRuleView separator = lexical_separator(normalized, extracted, arena);
    for (size_t i = 0; i < extracted->tokens.len; ++i) {
        const TsExtractToken *source = &extracted->tokens.items[i];
        TsExpandedToken expanded = {.name = str_view(&source->name), .kind = source->kind};
        if (!ts_nfa_expand_token(&out->nfa, read_rule, read_rule(source->rule, 0), separator, i,
                                 expanded.name, &expanded.token, error)) return false;
        array_push(&out->tokens, expanded);
    }
    return true;
}

void ts_expanded_lexical_free(TsExpandedLexical *lexical) {
    ts_nfa_free(&lexical->nfa);
    array_free(&lexical->tokens);
}

bool ts_finalize_input_productions(TsFlatGrammar *flat, const TsExtractResult *extracted,
                                   const TsExpandedVariables *expanded, Arena *arena,
                                   TsDefaultAliases *aliases, TsInlineResult *inlines, Str *error) {
    const TsAliasGrammar inputs = {
        .terminal_count = extracted->tokens.len,
        .external_count = extracted->externals.len,
        .inlines = extracted->inlines.items,
        .extras = extracted->extras.items,
        .inline_count = extracted->inlines.len,
        .extra_count = extracted->extras.len,
    };
    if (!tsgen_extract_default_aliases(flat, inputs, aliases, error)) return false;

    TsInlineSymbol *symbols = arena_alloc(arena, xmul(inputs.inline_count, sizeof(*symbols)));
    for (size_t i = 0; i < inputs.inline_count; ++i) {
        const TsRuleSymbol symbol = inputs.inlines[i];
        StrView name = {0};
        switch (symbol.kind) {
        case TS_RULE_EXTERNAL: name = extracted->externals.items[symbol.index].name; break;
        case TS_RULE_TERMINAL: name = str_view(&extracted->tokens.items[symbol.index].name); break;
        case TS_RULE_NONTERMINAL: name = expanded->items[symbol.index].name; break;
        case TS_RULE_END:
        case TS_RULE_END_OF_EXTRA: break;
        }
        symbols[i] = (TsInlineSymbol){symbol, name};
    }
    return tsgen_process_inlines(flat, symbols, inputs.inline_count, inlines, error);
}

static TsNodeSymbol node_symbol(StrView name, TsExtractKind kind) {
    const TsNodeVisibility visibility = kind == TS_EXTRACT_NAMED ? TS_NODE_NAMED
        : kind == TS_EXTRACT_ANONYMOUS ? TS_NODE_ANONYMOUS : TS_NODE_HIDDEN;
    return (TsNodeSymbol){.name = name, .visibility = visibility};
}

bool ts_build_input_node_types(const TsFlatGrammar *flat, const TsExtractResult *extracted,
                               const TsExpandedVariables *expanded, const TsDefaultAliases *aliases,
                               Arena *arena, TsNodeSummaries *summaries, Str *rendered, Str *error) {
    const size_t token_count = extracted->tokens.len;
    const size_t external_count = extracted->externals.len;
    TsNodeSymbol *variables = arena_alloc(arena, xmul(expanded->len, sizeof(*variables)));
    TsNodeSymbol *terminals = arena_alloc(arena, xmul(token_count, sizeof(*terminals)));
    TsNodeSymbol *externals = arena_alloc(arena, xmul(external_count, sizeof(*externals)));
    for (size_t i = 0; i < expanded->len; ++i)
        variables[i] = node_symbol(expanded->items[i].name, expanded->items[i].kind);
    for (size_t i = 0; i < token_count; ++i)
        terminals[i] = node_symbol(str_view(&extracted->tokens.items[i].name), extracted->tokens.items[i].kind);
    for (size_t i = 0; i < external_count; ++i)
        externals[i] = node_symbol(extracted->externals.items[i].name, extracted->externals.items[i].kind);
    for (size_t i = 0; i < aliases->len; ++i) {
        const TsDefaultAlias alias = aliases->items[i];
        const TsNodeAlias node_alias = {alias.value, alias.named, true};
        switch (alias.symbol.kind) {
        case TS_RULE_EXTERNAL: externals[alias.symbol.index].default_alias = node_alias; break;
        case TS_RULE_TERMINAL: terminals[alias.symbol.index].default_alias = node_alias; break;
        case TS_RULE_NONTERMINAL: variables[alias.symbol.index].default_alias = node_alias; break;
        case TS_RULE_END:
        case TS_RULE_END_OF_EXTRA: break;
        }
    }

    const TsNodeSummaryInput input = {
        .grammar = flat,
        .variables = variables,
        .terminals = terminals,
        .externals = externals,
        .terminal_count = token_count,
        .external_count = external_count,
        .supertypes = extracted->supertypes.items,
        .inlines = extracted->inlines.items,
        .supertype_count = extracted->supertypes.len,
        .inline_count = extracted->inlines.len,
    };
    if (!tsgen_node_summaries(&input, summaries, error)) return false;

    TsJson json = {0};
    const bool ok = tsgen_render_node_summaries(&input, summaries, extracted->extras.items,
                                                extracted->extras.len, &json, error);
    if (ok) ts_json_pretty(rendered, &json);
    ts_json_free(&json);
    return ok;
}
