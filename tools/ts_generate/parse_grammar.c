#include "parse_grammar.h"
#include "base/map.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct Decode {
    Arena *arena;
    Str *error;
} Decode;

static const TsJson *field(Decode *ctx, const TsJson *json, const char *name) {
    const TsJson *value = ts_json_get(json, sv_from_cstr(name));
    if (!value) str_appendf(ctx->error, "grammar.json: rule is missing `%s`", name);
    return value;
}

static bool string_field(Decode *ctx, const TsJson *json, const char *name, StrView *out) {
    const TsJson *value = field(ctx, json, name);
    if (!value) return false;
    if (value->kind != TS_JSON_STRING) {
        str_appendf(ctx->error, "grammar.json: `%s` must be a string", name);
        return false;
    }
    *out = str_view(&value->string);
    return true;
}

static size_t array_length(const TsJson *json) {
    return json && json->kind == TS_JSON_ARRAY ? json->array.len : 0;
}

static bool decode_rule(Decode *ctx, const TsJson *json, bool in_token, TsRule *out);

static bool decode_rules(Decode *ctx, const TsJson *json, bool in_token, TsRules *out) {
    out->len = array_length(json);
    out->items = arena_calloc(ctx->arena, out->len, sizeof(*out->items));
    for (size_t i = 0; i < out->len; ++i) {
        if (!decode_rule(ctx, &json->array.items[i], in_token, &out->items[i])) return false;
    }
    return true;
}

static bool decode_child(Decode *ctx, const TsJson *json, bool in_token, TsRule *out) {
    const TsJson *child = field(ctx, json, "content");
    if (!child) return false;
    out->children.len = 1;
    out->children.items = arena_calloc(ctx->arena, 1, sizeof(TsRule));
    return decode_rule(ctx, child, in_token, out->children.items);
}

static const struct {
    const char *name;
    TsRuleKind kind;
} rule_kinds[] = {
    {"BLANK", TS_RULE_BLANK}, {"STRING", TS_RULE_STRING}, {"PATTERN", TS_RULE_PATTERN},
    {"SYMBOL", TS_RULE_SYMBOL}, {"CHOICE", TS_RULE_CHOICE}, {"SEQ", TS_RULE_SEQ},
    {"REPEAT", TS_RULE_REPEAT}, {"REPEAT1", TS_RULE_REPEAT1}, {"ALIAS", TS_RULE_ALIAS},
    {"FIELD", TS_RULE_FIELD}, {"PREC", TS_RULE_PREC}, {"PREC_LEFT", TS_RULE_PREC_LEFT},
    {"PREC_RIGHT", TS_RULE_PREC_RIGHT}, {"PREC_DYNAMIC", TS_RULE_PREC_DYNAMIC},
    {"RESERVED", TS_RULE_RESERVED}, {"TOKEN", TS_RULE_TOKEN}, {"IMMEDIATE_TOKEN", TS_RULE_IMMEDIATE_TOKEN},
};

static bool find_kind(Decode *ctx, StrView name, TsRuleKind *kind) {
    for (size_t i = 0; i < sizeof(rule_kinds) / sizeof(rule_kinds[0]); ++i) {
        if (sv_eq(name, sv_from_cstr(rule_kinds[i].name))) {
            *kind = rule_kinds[i].kind;
            return true;
        }
    }
    str_appendf(ctx->error, "grammar.json: unknown rule type `%s`", name.ptr);
    return false;
}

static void pattern_flags(Decode *ctx, const TsJson *json, TsRule *out) {
    const TsJson *flags = ts_json_get(json, SV_LIT("flags"));
    if (!flags || flags->kind != TS_JSON_STRING) return;
    char *filtered = arena_alloc(ctx->arena, flags->string.len);
    size_t len = 0;
    for (size_t i = 0; i < flags->string.len; ++i) {
        const char flag = flags->string.ptr[i];
        if (flag == 'i') filtered[len++] = flag;
        else if (flag != 'u' && flag != 'v') fprintf(stderr, "Warning: unsupported flag %c\n", flag);
    }
    out->flags = sv_make(filtered, len);
}

static bool decode_rule(Decode *ctx, const TsJson *json, bool in_token, TsRule *out) {
    StrView type;
    if (!string_field(ctx, json, "type", &type) || !find_kind(ctx, type, &out->kind)) return false;
    switch (out->kind) {
        case TS_RULE_BLANK: return true;
        case TS_RULE_STRING: return string_field(ctx, json, "value", &out->value);
        case TS_RULE_PATTERN:
            pattern_flags(ctx, json, out);
            return string_field(ctx, json, "value", &out->value);
        case TS_RULE_SYMBOL:
            if (!string_field(ctx, json, "name", &out->value)) return false;
            if (!in_token) return true;
            str_appendf(ctx->error, "Grammar Error: Unexpected rule `%s` in `token()` call", out->value.ptr);
            return false;
        case TS_RULE_CHOICE:
        case TS_RULE_SEQ: {
            const TsJson *members = field(ctx, json, "members");
            return members && decode_rules(ctx, members, in_token, &out->children);
        }
        case TS_RULE_TOKEN:
            return decode_child(ctx, json, true, out);
        case TS_RULE_REPEAT:
        case TS_RULE_REPEAT1:
        case TS_RULE_IMMEDIATE_TOKEN:
            return decode_child(ctx, json, in_token, out);
        case TS_RULE_FIELD:
        case TS_RULE_RESERVED:
            return decode_child(ctx, json, in_token, out) &&
                   string_field(ctx, json, out->kind == TS_RULE_FIELD ? "name" : "context_name", &out->value);
        case TS_RULE_ALIAS: {
            if (!decode_child(ctx, json, in_token, out) || !string_field(ctx, json, "value", &out->value)) return false;
            const TsJson *named = field(ctx, json, "named");
            if (!named) return false;
            out->named = named->boolean;
            return true;
        }
        case TS_RULE_PREC:
        case TS_RULE_PREC_LEFT:
        case TS_RULE_PREC_RIGHT:
        case TS_RULE_PREC_DYNAMIC: {
            if (!decode_child(ctx, json, in_token, out)) return false;
            const TsJson *precedence = field(ctx, json, "value");
            if (!precedence) return false;
            if (precedence->kind == TS_JSON_NUMBER || out->kind == TS_RULE_PREC_DYNAMIC) {
                out->precedence = (int32_t)strtoll(str_cstr(&precedence->number), NULL, 10);
                return true;
            }
            if (precedence->kind == TS_JSON_STRING) {
                out->named = true;
                out->value = str_view(&precedence->string);
                return true;
            }
            str_append_cstr(ctx->error, "grammar.json: a precedence must be a number or a string");
            return false;
        }
    }
    return false;
}

static bool referenced(const TsRule *rule, StrView name, bool external) {
    if (rule->kind == TS_RULE_SYMBOL) return !external && sv_eq(rule->value, name);
    // Repeat, choice and sequence reset the external context. All unary
    // wrappers which later become metadata preserve it.
    const bool child_external = external && rule->kind != TS_RULE_REPEAT && rule->kind != TS_RULE_REPEAT1 &&
                                rule->kind != TS_RULE_CHOICE && rule->kind != TS_RULE_SEQ;
    for (size_t i = 0; i < rule->children.len; ++i) {
        if (referenced(&rule->children.items[i], name, child_external)) return true;
    }
    return false;
}

static bool any_reference(TsRules rules, StrView name, bool external) {
    for (size_t i = 0; i < rules.len; ++i) {
        if (referenced(&rules.items[i], name, external)) return true;
    }
    return false;
}

static bool variable_used(const TsGrammar *grammar, StrView name, StrMap *visiting) {
    if (sv_eq(name, grammar->variables.items[0].name) ||
        any_reference(grammar->extras, name, false) ||
        any_reference(grammar->externals, name, true)) return true;
    strmap_put(visiting, name, NULL);
    bool used = false;
    for (size_t i = 0; i < grammar->variables.len && !used; ++i) {
        const TsVariable *other = &grammar->variables.items[i];
        if (!sv_eq(name, other->name) && !strmap_has(visiting, other->name) &&
            referenced(&other->rule, name, false)) used = variable_used(grammar, other->name, visiting);
    }
    strmap_remove(visiting, name, NULL);
    return used;
}

static bool has_name(TsNames names, StrView name) {
    for (size_t i = 0; i < names.len; ++i) {
        if (sv_eq(names.items[i], name)) return true;
    }
    return false;
}

static bool ordering_mentions(TsOrdering ordering, StrView name) {
    for (size_t i = 0; i < ordering.len; ++i) {
        const TsPrecEntry entry = ordering.items[i];
        if (entry.symbol && sv_eq(entry.name, name)) return true;
    }
    return false;
}

static void remove_name(TsNames *names, StrView name) {
    size_t next = 0;
    for (size_t i = 0; i < names->len; ++i) {
        if (!sv_eq(names->items[i], name)) names->items[next++] = names->items[i];
    }
    names->len = next;
}

static void remove_references(TsRules *rules, StrView name) {
    size_t next = 0;
    for (size_t i = 0; i < rules->len; ++i) {
        if (!referenced(&rules->items[i], name, true)) rules->items[next++] = rules->items[i];
    }
    rules->len = next;
}

static void prune_unused(TsGrammar *grammar, Arena *arena) {
    StrMap visiting;
    strmap_init(&visiting, 1);
    TsVariable *used = arena_calloc(arena, grammar->variables.len, sizeof(*used));
    size_t count = 0;
    for (size_t i = 0; i < grammar->variables.len; ++i) {
        const TsVariable variable = grammar->variables.items[i];
        if ((grammar->has_word && sv_eq(grammar->word_token, variable.name)) ||
            variable_used(grammar, variable.name, &visiting)) {
            used[count++] = variable;
            continue;
        }
        size_t next = 0;
        for (size_t j = 0; j < grammar->conflicts.len; ++j) {
            if (!has_name(grammar->conflicts.items[j], variable.name))
                grammar->conflicts.items[next++] = grammar->conflicts.items[j];
        }
        grammar->conflicts.len = next;
        next = 0;
        for (size_t j = 0; j < grammar->precedences.len; ++j) {
            if (!ordering_mentions(grammar->precedences.items[j], variable.name))
                grammar->precedences.items[next++] = grammar->precedences.items[j];
        }
        grammar->precedences.len = next;
        remove_name(&grammar->supertypes, variable.name);
        remove_name(&grammar->inlines, variable.name);
        remove_references(&grammar->extras, variable.name);
        remove_references(&grammar->externals, variable.name);
    }
    strmap_free(&visiting);
    grammar->variables.items = used;
    grammar->variables.len = count;
}

static TsNames decode_names(Arena *arena, const TsJson *json) {
    TsNames list;
    list.len = array_length(json);
    list.items = arena_calloc(arena, list.len, sizeof(*list.items));
    for (size_t i = 0; i < list.len; ++i) list.items[i] = str_view(&json->array.items[i].string);
    return list;
}

static bool decode_extras(Decode *ctx, const TsJson *json, TsRules *extras) {
    extras->len = array_length(json);
    extras->items = arena_calloc(ctx->arena, extras->len, sizeof(*extras->items));
    for (size_t i = 0; i < extras->len; ++i) {
        TsRule *rule = &extras->items[i];
        if (!decode_rule(ctx, &json->array.items[i], false, rule)) return false;
        if (rule->kind == TS_RULE_STRING && !rule->value.len) {
            str_append_cstr(ctx->error, "Rules in the `extras` array must not contain empty strings");
            return false;
        }
    }
    return true;
}

static bool decode_precedences(Decode *ctx, const TsJson *json, TsGrammar *grammar) {
    grammar->precedences.len = array_length(json);
    grammar->precedences.items = arena_calloc(ctx->arena, grammar->precedences.len, sizeof(TsOrdering));
    for (size_t i = 0; i < grammar->precedences.len; ++i) {
        TsOrdering *ordering = &grammar->precedences.items[i];
        const TsJson *list = &json->array.items[i];
        ordering->len = array_length(list);
        ordering->items = arena_calloc(ctx->arena, ordering->len, sizeof(TsPrecEntry));
        for (size_t j = 0; j < ordering->len; ++j) {
            const TsJson *entry = &list->array.items[j];
            StrView type;
            if (!string_field(ctx, entry, "type", &type)) return false;
            TsPrecEntry *value = &ordering->items[j];
            value->symbol = sv_eq(type, SV_LIT("SYMBOL"));
            if (!value->symbol && !sv_eq(type, SV_LIT("STRING"))) {
                str_append_cstr(ctx->error, "Invalid rule in precedences array. Only strings and symbols are allowed");
                return false;
            }
            if (!string_field(ctx, entry, value->symbol ? "name" : "value", &value->name)) return false;
        }
    }
    return true;
}

bool tsgen_parse_grammar(const TsJson *json, Arena *arena, TsGrammar *grammar, Str *error) {
    *grammar = (TsGrammar){0};
    str_clear(error);
    Decode ctx = {arena, error};
    if (json->kind != TS_JSON_OBJECT) {
        str_append_cstr(error, "grammar.json must hold an object");
        return false;
    }
    if (!string_field(&ctx, json, "name", &grammar->name)) return false;
    const TsJson *rules = ts_json_get(json, SV_LIT("rules"));
    if (!rules || rules->kind != TS_JSON_OBJECT) {
        str_append_cstr(error, "grammar.json: missing `rules`");
        return false;
    }
    if (!decode_extras(&ctx, ts_json_get(json, SV_LIT("extras")), &grammar->extras) ||
        !decode_rules(&ctx, ts_json_get(json, SV_LIT("externals")), false, &grammar->externals) ||
        !decode_precedences(&ctx, ts_json_get(json, SV_LIT("precedences")), grammar)) return false;

    const TsJson *conflicts = ts_json_get(json, SV_LIT("conflicts"));
    grammar->conflicts.len = array_length(conflicts);
    grammar->conflicts.items = arena_calloc(arena, grammar->conflicts.len, sizeof(TsNames));
    for (size_t i = 0; i < grammar->conflicts.len; ++i)
        grammar->conflicts.items[i] = decode_names(arena, &conflicts->array.items[i]);
    grammar->supertypes = decode_names(arena, ts_json_get(json, SV_LIT("supertypes")));
    grammar->inlines = decode_names(arena, ts_json_get(json, SV_LIT("inline")));
    const TsJson *word = ts_json_get(json, SV_LIT("word"));
    if (word && word->kind == TS_JSON_STRING) {
        grammar->has_word = true;
        grammar->word_token = str_view(&word->string);
    }

    grammar->variables.len = rules->object.len;
    if (!grammar->variables.len) {
        str_append_cstr(error, "grammar.json: `rules` is empty");
        return false;
    }
    grammar->variables.items = arena_calloc(arena, grammar->variables.len, sizeof(TsVariable));
    for (size_t i = 0; i < grammar->variables.len; ++i) {
        const TsJsonMember *member = &rules->object.items[i];
        TsVariable *variable = &grammar->variables.items[i];
        variable->name = str_view(&member->key);
        if (!decode_rule(&ctx, &member->value, false, &variable->rule)) return false;
    }
    prune_unused(grammar, arena);

    const TsJson *reserved = ts_json_get(json, SV_LIT("reserved"));
    if (reserved && reserved->kind == TS_JSON_OBJECT) {
        grammar->reserved.len = reserved->object.len;
        grammar->reserved.items = arena_calloc(arena, grammar->reserved.len, sizeof(TsReserved));
        for (size_t i = 0; i < grammar->reserved.len; ++i) {
            const TsJsonMember *member = &reserved->object.items[i];
            if (member->value.kind != TS_JSON_ARRAY) {
                str_append_cstr(error, "Reserved word sets must be arrays");
                return false;
            }
            TsReserved *set = &grammar->reserved.items[i];
            set->name = str_view(&member->key);
            if (!decode_rules(&ctx, &member->value, false, &set->rules)) return false;
        }
    }
    return true;
}
