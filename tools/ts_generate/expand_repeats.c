#include "expand_repeats.h"

#include "base/array.h"
#include "base/map.h"

typedef struct Repeat {
    void *key;
    size_t next;
} Repeat;

typedef struct Expander {
    TsRepeatOps ops;
    void *context;
    size_t first_auxiliary;
    StrView variable_name;
    size_t repeat_count;
    IntMap by_hash;
    ARRAY(Repeat) repeats;
} Expander;

static size_t intern_repeat(Expander *expander, const void *body) {
    const size_t hash = expander->ops.hash(body, 0);
    size_t *head = intmap_put(&expander->by_hash, hash, NULL);
    for (size_t entry = *head; entry; entry = expander->repeats.items[entry - 1].next) {
        if (expander->ops.equal(expander->repeats.items[entry - 1].key, body, 0))
            return expander->first_auxiliary + entry - 1;
    }

    const size_t symbol = expander->first_auxiliary + expander->repeats.len;
    const Repeat repeat = {expander->ops.clone(body, 0), *head};
    array_push(&expander->repeats, repeat);
    *head = expander->repeats.len;

    Str name = STR_INIT;
    str_append(&name, expander->variable_name);
    str_appendf(&name, "_repeat%zu", ++expander->repeat_count);
    expander->ops.append_auxiliary(expander->context, str_view(&name), symbol, body);
    str_free(&name);
    return symbol;
}

static void expand_rule(Expander *expander, void *rules, size_t index) {
    const TsMutableRuleView node = expander->ops.read(rules, index);
    switch (node.rule.kind) {
        case TS_VIEW_REPEAT:
            expand_rule(expander, node.children, 0);
            expander->ops.replace_symbol(rules, index, intern_repeat(expander, node.children));
            break;
        case TS_VIEW_METADATA:
        case TS_VIEW_CHOICE:
        case TS_VIEW_SEQUENCE:
            for (size_t i = 0; i < node.rule.child_count; ++i) expand_rule(expander, node.children, i);
            break;
        default:
            break;
    }
}

void tsgen_expand_repeats(TsRepeatVariable *variables, size_t count, TsRepeatOps ops, void *context) {
    Expander expander = {.ops = ops, .context = context, .first_auxiliary = count};
    intmap_init(&expander.by_hash, sizeof(size_t));
    for (size_t i = 0; i < count; ++i) {
        TsRepeatVariable *variable = &variables[i];
        expander.variable_name = variable->name;
        expander.repeat_count = 0;
        const TsMutableRuleView root = ops.read(variable->rule, 0);
        variable->promoted = variable->hidden && root.rule.kind == TS_VIEW_REPEAT;
        if (variable->promoted) {
            expand_rule(&expander, root.children, 0);
            ops.wrap_repeat(context, variable->rule, i);
        } else {
            expand_rule(&expander, variable->rule, 0);
        }
    }
    for (size_t i = 0; i < expander.repeats.len; ++i) ops.free_key(expander.repeats.items[i].key);
    array_free(&expander.repeats);
    intmap_free(&expander.by_hash);
}
