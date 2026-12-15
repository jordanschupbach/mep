#include "intern_symbols.h"

#include "base/map.h"

#include <stdio.h>

typedef struct Interner {
    StrMap names;
    TsInternRuleOps ops;
    Str *error;
} Interner;

bool tsgen_name_is_hidden(StrView name) { return name.len && name.ptr[0] == '_'; }

void tsgen_intern_output_free(TsInternOutput *output) {
    array_free(&output->supertypes);
    array_free(&output->inlines);
    for (size_t i = 0; i < output->conflicts.len; ++i) array_free(&output->conflicts.items[i]);
    array_free(&output->conflicts);
    output->has_word = false;
}

static void register_name(StrMap *names, StrView name, TsInternSymbolKind kind, size_t index) {
    bool added;
    TsInternSymbol *symbol = strmap_put(names, name, &added);
    if (added) *symbol = (TsInternSymbol){kind, index};
}

static bool undefined_symbol(Interner *in, StrView name, const char *suffix) {
    str_clear(in->error);
    str_append(in->error, SV_LIT("Undefined symbol `"));
    str_append(in->error, name);
    str_append(in->error, SV_LIT("`"));
    str_append_cstr(in->error, suffix);
    return false;
}

static void warn_single(StrView name) {
    fputs("Warning: rule ", stderr);
    if (name.len) {
        const char *end = memchr(name.ptr, 0, name.len);
        fwrite(name.ptr, 1, end ? (size_t)(end - name.ptr) : name.len, stderr);
    }
    fputs(" contains a `seq` or `choice` rule with a single element. This is unnecessary.\n", stderr);
}

static bool intern_rule(Interner *in, void *rules, size_t index, StrView name) {
    const TsMutableRuleView node = in->ops.read(rules, index);
    const TsRuleView rule = node.rule;
    switch (rule.kind) {
        case TS_VIEW_CHOICE:
        case TS_VIEW_SEQUENCE:
            if (rule.child_count == 1) {
                const TsRuleViewKind kind = in->ops.read(node.children, 0).rule.kind;
                if (kind == TS_VIEW_STRING || kind == TS_VIEW_PATTERN) warn_single(name);
            }
            for (size_t i = 0; i < rule.child_count; ++i)
                if (!intern_rule(in, node.children, i, name)) return false;
            return true;
        case TS_VIEW_REPEAT:
        case TS_VIEW_METADATA:
        case TS_VIEW_RESERVED:
            return intern_rule(in, node.children, 0, name);
        case TS_VIEW_NAMED_SYMBOL: {
            const TsInternSymbol *symbol = strmap_get(&in->names, rule.value);
            if (!symbol) return undefined_symbol(in, rule.value, "");
            in->ops.replace_symbol(rules, index, *symbol);
            return true;
        }
        default:
            return true;
    }
}

static bool intern_rules(Interner *in, TsInternRules rules, const StrView *names) {
    for (size_t i = 0; i < rules.len; ++i)
        if (!intern_rule(in, rules.items, i, names ? names[i] : (StrView){0})) return false;
    return true;
}

static bool intern_names(Interner *in, TsInternNames names, TsInternSymbols *out, const char *suffix) {
    for (size_t i = 0; i < names.len; ++i) {
        const TsInternSymbol *symbol = strmap_get(&in->names, names.items[i]);
        if (symbol) array_push(out, *symbol);
        else if (suffix) return undefined_symbol(in, names.items[i], suffix);
    }
    return true;
}

static bool intern(Interner *in, const TsInternInput *input, TsInternOutput *out) {
    if (!intern_rules(in, input->variables, input->variable_names) ||
        !intern_rules(in, input->externals, NULL) ||
        !intern_rules(in, input->extras, NULL) ||
        !intern_names(in, input->supertypes, &out->supertypes, " in grammar's supertypes array")) return false;
    for (size_t i = 0; i < input->reserved_count; ++i)
        if (!intern_rules(in, input->reserved[i], NULL)) return false;
    for (size_t i = 0; i < input->conflict_count; ++i) {
        TsInternSymbols group = ARRAY_INIT;
        const bool ok = intern_names(in, input->conflicts[i], &group, " in grammar's conflicts array");
        array_push(&out->conflicts, group);
        if (!ok) return false;
    }
    intern_names(in, input->inlines, &out->inlines, NULL);
    if (input->has_word) {
        const TsInternSymbol *word = strmap_get(&in->names, input->word);
        if (!word) return undefined_symbol(in, input->word, " as grammar's word token");
        out->word = *word;
        out->has_word = true;
    }
    return true;
}

bool tsgen_intern_symbols(const TsInternInput *input, TsInternRuleOps ops, TsInternOutput *out, Str *error) {
    if (input->variables.len && tsgen_name_is_hidden(input->variable_names[0])) {
        str_clear(error);
        str_append(error, SV_LIT("A grammar's start rule must be visible."));
        return false;
    }
    Interner in = {.ops = ops, .error = error};
    strmap_init(&in.names, sizeof(TsInternSymbol));
    // The first declaration wins, with grammar variables before externals.
    for (size_t i = 0; i < input->variables.len; ++i)
        register_name(&in.names, input->variable_names[i], TS_INTERN_NONTERMINAL, i);
    for (size_t i = 0; i < input->externals.len; ++i)
        if (input->external_names[i].ptr)
            register_name(&in.names, input->external_names[i], TS_INTERN_EXTERNAL, i);
    TsInternOutput result = {0};
    const bool ok = intern(&in, input, &result);
    strmap_free(&in.names);
    if (!ok) {
        tsgen_intern_output_free(&result);
        return false;
    }
    tsgen_intern_output_free(out);
    *out = result;
    return true;
}
