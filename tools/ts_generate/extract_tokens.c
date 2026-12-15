#include "extract_tokens.h"

typedef struct Extractor {
    const TsExtractInput *input;
    TsExtractOps ops;
    TsExtractResult result;
    Str *error;
    StrView variable_name;
    size_t token_count;
    bool first_rule;
    TsRuleSymbol *replacement;
} Extractor;

void tsgen_extract_result_free(TsExtractResult *result, TsExtractOps ops) {
    for (size_t i = 0; i < result->tokens.len; ++i) {
        str_free(&result->tokens.items[i].name);
        ops.free_rule(result->tokens.items[i].rule);
    }
    array_free(&result->tokens);
    array_free(&result->externals);
    array_free(&result->variables);
    array_free(&result->separators);
    array_free(&result->extras);
    array_free(&result->supertypes);
    array_free(&result->inlines);
    for (size_t i = 0; i < result->conflicts.len; ++i) array_free(&result->conflicts.items[i]);
    for (size_t i = 0; i < result->reserved.len; ++i) array_free(&result->reserved.items[i]);
    array_free(&result->conflicts);
    array_free(&result->reserved);
    result->has_word = false;
}

static size_t find_token(const Extractor *ex, const void *rules, size_t index) {
    for (size_t i = 0; i < ex->result.tokens.len; ++i)
        if (ex->ops.rules_equal(ex->result.tokens.items[i].rule, rules, index)) return i;
    return SIZE_MAX;
}

static bool extract_token(Extractor *ex, const void *rules, size_t index, const StrView *string, TsRuleSymbol *out) {
    size_t token = find_token(ex, rules, index);
    if (token != SIZE_MAX) {
        ++ex->result.tokens.items[token].uses;
    } else {
        if (string && !string->len && !ex->first_rule) {
            str_clear(ex->error);
            str_append(ex->error, SV_LIT("The rule `"));
            str_append(ex->error, ex->variable_name);
            str_append(ex->error, SV_LIT("` contains an empty string.\n"
                                     "Tree-sitter does not support syntactic rules that contain an empty "
                                     "string\nunless they are used only as the grammar's start rule.\n"));
            return false;
        }
        token = ex->result.tokens.len;
        TsExtractToken value = {.kind = string ? TS_EXTRACT_ANONYMOUS : TS_EXTRACT_AUXILIARY,
                                .rule = ex->ops.clone_rule(rules, index), .uses = 1};
        if (string) {
            str_append(&value.name, *string);
        } else {
            str_append(&value.name, ex->variable_name);
            str_appendf(&value.name, "_token%zu", ++ex->token_count);
        }
        array_push(&ex->result.tokens, value);
    }
    *out = (TsRuleSymbol){TS_RULE_TERMINAL, token};
    return true;
}

static bool has_token_metadata(TsRuleView rule) {
    return rule.has_precedence || rule.has_precedence_name || rule.dynamic_precedence ||
           rule.associativity || rule.immediate || rule.has_alias || rule.has_field_name;
}

static bool extract_rule(Extractor *ex, void *rules, size_t index) {
    const TsMutableRuleView node = ex->ops.read_mutable(rules, index);
    const TsRuleView rule = node.rule;
    const void *token_rules = rules;
    size_t token_index = index;
    StrView string;
    const StrView *string_value = NULL;
    if (rule.kind == TS_VIEW_STRING) {
        string = rule.value;
        string_value = &string;
    } else if (rule.kind == TS_VIEW_METADATA && rule.is_token) {
        const TsRuleView inner = ex->ops.read(rule.children, 0);
        if (inner.kind == TS_VIEW_STRING) {
            string = inner.value;
            string_value = &string;
        }
        if (!has_token_metadata(rule)) {
            token_rules = rule.children;
            token_index = 0;
        }
    } else if (rule.kind != TS_VIEW_PATTERN) {
        switch (rule.kind) {
            case TS_VIEW_METADATA:
            case TS_VIEW_REPEAT:
            case TS_VIEW_RESERVED:
            case TS_VIEW_SEQUENCE:
            case TS_VIEW_CHOICE:
                for (size_t i = 0; i < rule.child_count; ++i)
                    if (!extract_rule(ex, node.children, i)) return false;
                break;
            default:
                break;
        }
        return true;
    }
    TsRuleSymbol symbol;
    if (!extract_token(ex, token_rules, token_index, string_value, &symbol)) return false;
    ex->ops.replace_symbol(rules, index, symbol);
    return true;
}

static bool extract_variables(Extractor *ex, const TsExtractVariable *variables, size_t count, bool has_start_rule) {
    for (size_t i = 0; i < count; ++i) {
        ex->variable_name = variables[i].name;
        ex->token_count = 0;
        ex->first_rule = has_start_rule && i == 0;
        if (!extract_rule(ex, variables[i].rule, 0)) return false;
    }
    return true;
}

static TsRuleSymbol remap(const Extractor *ex, TsRuleSymbol symbol) {
    return symbol.kind == TS_RULE_NONTERMINAL ? ex->replacement[symbol.index] : symbol;
}

static void remap_rule(const Extractor *ex, void *rules, size_t index) {
    const TsMutableRuleView node = ex->ops.read_mutable(rules, index);
    switch (node.rule.kind) {
        case TS_VIEW_SYMBOL:
            ex->ops.replace_symbol(rules, index, remap(ex, node.rule.symbol));
            break;
        case TS_VIEW_CHOICE:
        case TS_VIEW_SEQUENCE:
        case TS_VIEW_REPEAT:
        case TS_VIEW_METADATA:
        case TS_VIEW_RESERVED:
            for (size_t i = 0; i < node.rule.child_count; ++i) remap_rule(ex, node.children, i);
            break;
        default:
            break;
    }
}

static void promote_variables(Extractor *ex) {
    for (size_t i = 0; i < ex->input->variable_count; ++i) {
        const TsExtractVariable variable = ex->input->variables[i];
        const TsRuleView rule = ex->ops.read(variable.rule, 0);
        if (i && rule.kind == TS_VIEW_SYMBOL && rule.symbol.kind == TS_RULE_TERMINAL) {
            TsExtractToken *token = &ex->result.tokens.items[rule.symbol.index];
            if (token->uses == 1 && (token->kind == TS_EXTRACT_AUXILIARY || variable.kind != TS_EXTRACT_HIDDEN)) {
                token->kind = variable.kind;
                str_set(&token->name, variable.name);
                ex->replacement[i] = rule.symbol;
                continue;
            }
        }
        ex->replacement[i] = (TsRuleSymbol){TS_RULE_NONTERMINAL, ex->result.variables.len};
        array_push(&ex->result.variables, i);
    }
    for (size_t i = 0; i < ex->result.variables.len; ++i)
        remap_rule(ex, ex->input->variables[ex->result.variables.items[i]].rule, 0);
}

static int compare_symbols(const void *left, const void *right) {
    const TsRuleSymbol *a = left, *b = right;
    if (a->kind != b->kind) return a->kind < b->kind ? -1 : 1;
    return (a->index > b->index) - (a->index < b->index);
}

static TsExtractSymbols remap_symbols(const Extractor *ex, TsExtractSymbolList input) {
    TsExtractSymbols output = ARRAY_INIT;
    for (size_t i = 0; i < input.len; ++i) array_push(&output, remap(ex, input.items[i]));
    return output;
}

static void remap_conflicts(Extractor *ex) {
    for (size_t i = 0; i < ex->input->conflict_count; ++i) {
        TsExtractSymbols symbols = remap_symbols(ex, ex->input->conflicts[i]);
        if (symbols.len > 1) {
            qsort(symbols.items, symbols.len, sizeof(*symbols.items), compare_symbols);
            size_t write = 1;
            for (size_t j = 1; j < symbols.len; ++j)
                if (compare_symbols(&symbols.items[write - 1], &symbols.items[j])) symbols.items[write++] = symbols.items[j];
            symbols.len = write;
        }
        array_push(&ex->result.conflicts, symbols);
    }
}

static bool token_reference(const Extractor *ex, const void *rules, size_t index, TsRuleSymbol *symbol) {
    const TsRuleView rule = ex->ops.read(rules, index);
    if (rule.kind == TS_VIEW_SYMBOL) {
        *symbol = remap(ex, rule.symbol);
        return true;
    }
    const size_t token = find_token(ex, rules, index);
    if (token == SIZE_MAX) return false;
    *symbol = (TsRuleSymbol){TS_RULE_TERMINAL, token};
    return true;
}

static bool extract_externals(Extractor *ex) {
    for (size_t i = 0; i < ex->input->external_count; ++i) {
        const TsExtractVariable variable = ex->input->externals[i];
        const TsRuleView rule = ex->ops.read(variable.rule, 0);
        if (rule.kind != TS_VIEW_SYMBOL) {
            str_set(ex->error, SV_LIT("Non-symbol rules cannot be used as external tokens"));
            return false;
        }
        const TsRuleSymbol symbol = remap(ex, rule.symbol);
        if (symbol.kind == TS_RULE_NONTERMINAL) {
            const size_t source = ex->result.variables.items[symbol.index];
            str_set(ex->error, SV_LIT("Rule '"));
            str_append(ex->error, ex->input->variables[source].name);
            str_append(ex->error, SV_LIT("' cannot be used as both an external token and a non-terminal rule"));
            return false;
        }
        TsExtractExternal external = {.kind = variable.kind, .symbol = symbol, .has_symbol = symbol.kind != TS_RULE_EXTERNAL};
        external.name = external.has_symbol ? str_view(&ex->result.tokens.items[symbol.index].name) : variable.name;
        array_push(&ex->result.externals, external);
    }
    return true;
}

static bool extract_word(Extractor *ex) {
    if (!ex->input->has_word) return true;
    const TsRuleSymbol token = remap(ex, ex->input->word);
    if (token.kind == TS_RULE_NONTERMINAL) {
        const TsExtractVariable word = ex->input->variables[ex->result.variables.items[token.index]];
        str_set(ex->error, SV_LIT("Non-terminal symbol '"));
        str_append(ex->error, word.name);
        str_append(ex->error, SV_LIT("' cannot be used as the word token"));
        for (size_t i = 0; i < ex->result.variables.len; ++i) {
            const TsExtractVariable other = ex->input->variables[ex->result.variables.items[i]];
            if (i != token.index && ex->ops.rules_equal(word.rule, other.rule, 0)) {
                str_append(ex->error, SV_LIT(", because its rule is duplicated in '"));
                str_append(ex->error, other.name);
                str_append(ex->error, SV_LIT("'"));
                break;
            }
        }
        return false;
    }
    ex->result.word = token;
    ex->result.has_word = true;
    return true;
}

static bool extract_reserved(Extractor *ex) {
    for (size_t i = 0; i < ex->input->reserved_count; ++i) {
        const TsExtractRuleList context = ex->input->reserved[i];
        TsExtractSymbols symbols = ARRAY_INIT;
        for (size_t j = 0; j < context.len; ++j) {
            TsRuleSymbol symbol;
            if (!token_reference(ex, context.items, j, &symbol)) {
                const TsRuleView reserved = ex->ops.read(context.items, j);
                const bool named = reserved.kind == TS_VIEW_STRING || reserved.kind == TS_VIEW_PATTERN;
                str_set(ex->error, SV_LIT("Reserved word '"));
                str_append(ex->error, named ? reserved.value : SV_LIT("unknown"));
                str_append(ex->error, SV_LIT("' must be a token"));
                array_free(&symbols);
                return false;
            }
            array_push(&symbols, symbol);
        }
        array_push(&ex->result.reserved, symbols);
    }
    return true;
}

static bool extract(Extractor *ex) {
    if (!extract_variables(ex, ex->input->variables, ex->input->variable_count, true) ||
        !extract_variables(ex, ex->input->externals, ex->input->external_count, false)) return false;
    promote_variables(ex);
    remap_conflicts(ex);
    ex->result.supertypes = remap_symbols(ex, ex->input->supertypes);
    ex->result.inlines = remap_symbols(ex, ex->input->inlines);
    for (size_t i = 0; i < ex->input->extras.len; ++i) {
        TsRuleSymbol symbol;
        if (token_reference(ex, ex->input->extras.items, i, &symbol)) array_push(&ex->result.extras, symbol);
        else array_push(&ex->result.separators, i);
    }
    return extract_externals(ex) && extract_word(ex) && extract_reserved(ex);
}

bool tsgen_extract_tokens(const TsExtractInput *input, TsExtractOps ops, TsExtractResult *out, Str *error) {
    typedef ARRAY(TsRuleSymbol) Replacements;
    Replacements replacement = ARRAY_INIT;
    array_resize(&replacement, input->variable_count);
    Extractor ex = {.input = input, .ops = ops, .error = error, .replacement = replacement.items};
    const bool ok = extract(&ex);
    array_free(&replacement);
    if (!ok) {
        tsgen_extract_result_free(&ex.result, ops);
        return false;
    }
    tsgen_extract_result_free(out, ops);
    *out = ex.result;
    return true;
}
