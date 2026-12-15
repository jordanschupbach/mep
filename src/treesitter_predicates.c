#include "treesitter_predicates.h"

#include "base/mem.h"
#include "regex.h"
#include "treesitter_row_cache.h"

static bool match_regex(StrView text, StrView pattern) {
    static StrMap compiled;
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    if (!compiled.core.value_size) strmap_init(&compiled, sizeof(MepRegex *));
    bool added;
    MepRegex **slot = strmap_put(&compiled, pattern, &added);
    if (added) {
        *slot = xcalloc(1, sizeof(**slot));
        regex_init_bytes(*slot, pattern);
    }
    const MepRegex *regex = *slot;
    mutex_unlock(mutex);

    RegexMatch match;
    bool found = regex_search(regex, text, 0, &match);
    regex_match_free(&match);
    return found;
}

typedef enum PredicateKind {
    PREDICATE_UNKNOWN, PREDICATE_EQUAL, PREDICATE_REGEX, PREDICATE_ANY_OF
} PredicateKind;

static StrView literal(const TSQuery *query, uint32_t id) {
    uint32_t len;
    const char *text = ts_query_string_value_for_id(query, id, &len);
    return sv_make(text, len);
}

static PredicateKind predicate_kind(StrView name, bool *negated) {
    *negated = sv_starts_with(name, SV_LIT("not-"));
    if (*negated) name = sv_sub(name, 4, name.len);
    if (sv_eq(name, SV_LIT("eq?"))) return PREDICATE_EQUAL;
    if (sv_eq(name, SV_LIT("match?")) || sv_eq(name, SV_LIT("lua-match?"))) return PREDICATE_REGEX;
    if (sv_eq(name, SV_LIT("any-of?"))) return PREDICATE_ANY_OF;
    return PREDICATE_UNKNOWN;
}

static bool operand(const TSQuery *query, const TSQueryMatch *match, StrView source,
                    TSQueryPredicateStep step, StrView *out) {
    if (step.type == TSQueryPredicateStepTypeString) {
        *out = literal(query, step.value_id);
        return true;
    }
    for (uint16_t i = 0; i < match->capture_count; i++) {
        const TSQueryCapture *capture = &match->captures[i];
        if (capture->index != step.value_id) continue;
        size_t start = ts_node_start_byte(capture->node), end = ts_node_end_byte(capture->node);
        if (end > source.len) end = source.len;
        *out = start < end ? sv_sub(source, start, end - start) : SV_LIT("");
        return true;
    }
    return false;
}

static bool evaluate(const TSQuery *query, const TSQueryMatch *match, StrView source,
                     const TSQueryPredicateStep *steps, uint32_t count) {
    if (count < 2 || steps[0].type != TSQueryPredicateStepTypeString) return true;
    bool negated;
    PredicateKind kind = predicate_kind(literal(query, steps[0].value_id), &negated);
    if (kind == PREDICATE_UNKNOWN || (count < 3 && kind != PREDICATE_ANY_OF)) return true;

    StrView first, second = {0};
    if (!operand(query, match, source, steps[1], &first)) return true;
    bool matched = false;
    for (uint32_t i = 2; i < count; i++) {
        StrView value;
        if (!operand(query, match, source, steps[i], &value)) return true;
        if (i == 2) second = value;
        if (kind == PREDICATE_ANY_OF && sv_eq(first, value)) matched = true;
    }
    if (kind == PREDICATE_EQUAL) matched = sv_eq(first, second);
    if (kind == PREDICATE_REGEX) matched = match_regex(first, second);
    return matched != negated;
}

bool mep_ts_eval_predicates(const TSQuery *query, const TSQueryMatch *match, StrView source) {
    uint32_t count;
    const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, match->pattern_index, &count);
    uint32_t i = 0;
    while (i < count) {
        uint32_t start = i;
        while (i < count && steps[i].type != TSQueryPredicateStepTypeDone) i++;
        if (!evaluate(query, match, source, steps + start, i - start)) return false;
        if (i < count) i++;
    }
    return true;
}
