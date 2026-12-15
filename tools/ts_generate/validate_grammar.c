#include "validate_grammar.h"

#include "base/array.h"
#include "base/map.h"

typedef ARRAY(size_t) EntryIds;
typedef ARRAY(StrView) Names;

static int compare_precedence(TsPrecEntry left, TsPrecEntry right) {
    if (left.symbol != right.symbol) return left.symbol ? 1 : -1;
    return sv_cmp(left.name, right.name);
}

static void append_precedence(Str *error, TsPrecEntry entry) {
    str_append(error, entry.symbol ? SV_LIT("$.") : SV_LIT("'"));
    str_append(error, entry.name);
    if (!entry.symbol) str_append(error, SV_LIT("'"));
}

static bool check_ordering(const TsOrdering *ordering, const EntryIds *ids, StrMap *pairs, Str *error) {
    for (size_t i = 0; i < ordering->len; ++i) {
        for (size_t j = i + 1; j < ordering->len; ++j) {
            const TsPrecEntry left = ordering->items[i], right = ordering->items[j];
            const int comparison = compare_precedence(left, right);
            if (!comparison) continue;
            const bool reversed = comparison > 0;
            const size_t pair[] = {ids->items[reversed ? j : i], ids->items[reversed ? i : j]};
            bool added;
            bool *previous = strmap_put(pairs, sv_make((const char *)pair, sizeof(pair)), &added);
            if (added) {
                *previous = reversed;
            } else if (*previous != reversed) {
                str_clear(error);
                str_append(error, SV_LIT("Conflicting orderings for precedences "));
                append_precedence(error, reversed ? right : left);
                str_append(error, SV_LIT(" and "));
                append_precedence(error, reversed ? left : right);
                return false;
            }
        }
    }
    return true;
}

static bool check_precedence_names(TsRuleRead read, TsRuleView rule, const StrMap *names, StrView rule_name, Str *error) {
    switch (rule.kind) {
        case TS_VIEW_METADATA:
            if (rule.has_precedence_name && !strmap_has(names, rule.precedence_name)) {
                str_clear(error);
                str_append(error, SV_LIT("Undeclared precedence '"));
                str_append(error, rule.precedence_name);
                str_append(error, SV_LIT("' in rule '"));
                str_append(error, rule_name);
                str_append(error, SV_LIT("'"));
                return false;
            }
            return check_precedence_names(read, read(rule.children, 0), names, rule_name, error);
        case TS_VIEW_REPEAT:
            return check_precedence_names(read, read(rule.children, 0), names, rule_name, error);
        case TS_VIEW_CHOICE:
        case TS_VIEW_SEQUENCE:
            for (size_t i = 0; i < rule.child_count; ++i)
                if (!check_precedence_names(read, read(rule.children, i), names, rule_name, error)) return false;
            return true;
        default:
            return true;
    }
}

static bool validate_precedences(const TsValidationVariable *variables, size_t variable_count,
                                 const TsOrdering *orderings, size_t order_count, TsRuleRead read, Str *error) {
    StrMap names, symbols, pairs;
    strmap_init(&names, sizeof(size_t));
    strmap_init(&symbols, sizeof(size_t));
    strmap_init(&pairs, sizeof(bool));
    EntryIds ids = ARRAY_INIT;
    size_t next_id = 0;
    bool valid = true;
    for (size_t i = 0; i < order_count && valid; ++i) {
        const TsOrdering *ordering = &orderings[i];
        array_resize(&ids, ordering->len);
        for (size_t j = 0; j < ordering->len; ++j) {
            const TsPrecEntry entry = ordering->items[j];
            bool added;
            size_t *id = strmap_put(entry.symbol ? &symbols : &names, entry.name, &added);
            if (added) *id = next_id++;
            ids.items[j] = *id;
        }
        valid = check_ordering(ordering, &ids, &pairs, error);
    }
    array_free(&ids);
    strmap_free(&pairs);
    strmap_free(&symbols);
    for (size_t i = 0; i < variable_count && valid; ++i)
        valid = check_precedence_names(read, variables[i].rule, &names, variables[i].name, error);
    strmap_free(&names);
    return valid;
}

typedef struct RuleNode {
    size_t id;
    StrView name;
    Names targets;
} RuleNode;

static void collect_targets(TsRuleRead read, TsRuleView rule, StrView name, Names *targets) {
    switch (rule.kind) {
        case TS_VIEW_NAMED_SYMBOL:
            if (!sv_eq(rule.value, name)) array_push(targets, rule.value);
            break;
        case TS_VIEW_METADATA:
            collect_targets(read, read(rule.children, 0), name, targets);
            break;
        case TS_VIEW_CHOICE:
            for (size_t i = 0; i < rule.child_count; ++i) collect_targets(read, read(rule.children, i), name, targets);
            break;
        default:
            break;
    }
}

static int compare_names(const void *left, const void *right) {
    return sv_cmp(*(const StrView *)left, *(const StrView *)right);
}

typedef struct Visit {
    const RuleNode *node;
    size_t edge;
} Visit;
typedef ARRAY(Visit) Visits;

static void report_cycle(const Visits *path, size_t first, Str *error) {
    str_clear(error);
    str_append(error, SV_LIT("Grammar contains an indirectly recursive rule: "));
    for (size_t i = first; i < path->len; ++i) {
        str_append(error, path->items[i].node->name);
        str_append(error, SV_LIT(" -> "));
    }
    str_append(error, path->items[first].node->name);
}

static bool validate_recursion(const TsValidationVariable *variables, size_t variable_count, TsRuleRead read, Str *error) {
    StrMap nodes;
    strmap_init(&nodes, sizeof(RuleNode));
    for (size_t i = 0; i < variable_count; ++i) {
        const TsValidationVariable *variable = &variables[i];
        bool added;
        RuleNode *node = strmap_put(&nodes, variable->name, &added);
        if (added) node->id = strmap_len(&nodes) - 1;
        node->name = variable->name;
        array_clear(&node->targets);
        collect_targets(read, variable->rule, variable->name, &node->targets);
        if (node->targets.len > 1)
            qsort(node->targets.items, node->targets.len, sizeof(*node->targets.items), compare_names);
    }
    const size_t count = strmap_len(&nodes);
    // An active mark is the one-based index in path. A finished node
    // cannot reach a cycle, so later roots can skip its subtree.
    size_t *marks = count ? xcalloc(count, sizeof(*marks)) : NULL;
    Visits path = ARRAY_INIT;
    bool valid = true;
    for (size_t root = 0; root < count && valid; ++root) {
        if (marks[root]) continue;
        array_push(&path, ((Visit){.node = strmap_value_at(&nodes, root)}));
        marks[root] = 1;
        while (path.len) {
            Visit *visit = &array_last(&path);
            if (visit->edge == visit->node->targets.len) {
                marks[visit->node->id] = SIZE_MAX;
                --path.len;
                continue;
            }
            const StrView target = visit->node->targets.items[visit->edge++];
            const RuleNode *child = strmap_get(&nodes, target);
            if (!child || marks[child->id] == SIZE_MAX) continue;
            if (marks[child->id]) {
                report_cycle(&path, marks[child->id] - 1, error);
                valid = false;
                break;
            }
            array_push(&path, ((Visit){.node = child}));
            marks[child->id] = path.len;
        }
    }
    array_free(&path);
    free(marks);
    for (size_t i = 0; i < count; ++i) {
        RuleNode *node = strmap_value_at(&nodes, i);
        array_free(&node->targets);
    }
    strmap_free(&nodes);
    return valid;
}

bool tsgen_validate_grammar(const TsValidationVariable *variables, size_t variable_count,
                            const TsOrdering *orderings, size_t order_count, TsRuleRead read, Str *error) {
    return validate_precedences(variables, variable_count, orderings, order_count, read, error) &&
           validate_recursion(variables, variable_count, read, error);
}
