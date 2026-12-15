#include "nfa_build.h"

#include "regex_input.h"
#include "regex_parse.h"

typedef enum Expansion { EMPTY, EXPANDED, ASSERTION } Expansion;

static uint32_t last_state(const TsNfa *nfa) { return (uint32_t)nfa->len - 1; }

static void push_split(TsNfa *nfa, uint32_t left) {
    ts_nfa_push_split(nfa, left, last_state(nfa));
}

static int compare_ids(const void *left, const void *right) {
    const uint32_t a = *(const uint32_t *)left, b = *(const uint32_t *)right;
    return (a > b) - (a < b);
}

void ts_nfa_push_alternatives(TsNfa *nfa, uint32_t *ids, size_t count) {
    if (count > 1) qsort(ids, count, sizeof(*ids), compare_ids);
    const uint32_t last = last_state(nfa);
    for (size_t i = 0; i < count; ++i)
        if (ids[i] != last && (!i || ids[i - 1] != ids[i])) push_split(nfa, ids[i]);
}

bool ts_nfa_expand_literal(TsNfaBuild build, StrView literal, uint32_t next) {
    TsRegexInput input = {0};
    ts_regex_input_decode(&input, literal.ptr, literal.len);
    for (size_t i = input.codepoints.len; i > 0; --i) {
        const uint32_t c = input.codepoints.items[i - 1];
        TsCharSet characters = ARRAY_INIT;
        ts_chars_add_range(&characters, 0, c, c + 1);
        ts_nfa_push_advance(build.nfa, &characters, next, build.separator, build.precedence);
        next = last_state(build.nfa);
    }
    ts_regex_input_free(&input);
    return literal.len != 0;
}

static void expand_class(TsNfaBuild build, const TsRegexClass *cls, uint32_t next) {
    TsCharSet chars = ARRAY_INIT;
    for (size_t i = 0; i < cls->len; ++i)
        ts_chars_add_range(&chars, 0, cls->items[i].first, cls->items[i].second + 1);
    // Tree-sitter omits long s when folding produces precisely this class.
    if (chars.len == 3) {
        TsCharSet ranges = ARRAY_INIT;
        ts_chars_scalar_ranges(&chars, &ranges);
        bool all = true;
        for (size_t i = 0; i < ranges.len; ++i) {
            const TsCharRange range = ranges.items[i];
            all &= range.start == range.end && (range.start == 'S' || range.start == 's' || range.start == 0x17F);
        }
        ts_chars_free(&ranges);
        if (all) {
            TsCharSet long_s = ARRAY_INIT, discarded = ARRAY_INIT;
            ts_chars_add_range(&long_s, 0, 0x17F, 0x180);
            ts_chars_remove_intersection(&chars, &long_s, &discarded);
            ts_chars_free(&discarded);
            ts_chars_free(&long_s);
        }
    }
    ts_nfa_push_advance(build.nfa, &chars, next, build.separator, build.precedence);
}

static Expansion expand(TsNfaBuild build, const TsRegexHir *hir, uint32_t next);

static Expansion one_or_more(TsNfaBuild build, const TsRegexHir *hir, uint32_t next) {
    ts_nfa_push_accept(build.nfa, 0, 0);
    const uint32_t placeholder = last_state(build.nfa);
    const Expansion result = expand(build, hir, placeholder);
    if (result == EXPANDED) ts_nfa_set_split(build.nfa, placeholder, last_state(build.nfa), next);
    else if (result == EMPTY) ts_nfa_pop(build.nfa);
    return result;
}

static Expansion zero_or_one(TsNfaBuild build, const TsRegexHir *hir, uint32_t next) {
    const Expansion result = expand(build, hir, next);
    if (result == EXPANDED) push_split(build.nfa, next);
    return result;
}

static Expansion zero_or_more(TsNfaBuild build, const TsRegexHir *hir, uint32_t next) {
    const Expansion result = one_or_more(build, hir, next);
    if (result == EXPANDED) push_split(build.nfa, next);
    return result;
}

static Expansion expand_count(TsNfaBuild build, const TsRegexHir *hir, uint32_t count, uint32_t next) {
    Expansion result = EMPTY;
    for (uint32_t i = 0; i < count; ++i) {
        const Expansion child = expand(build, hir, next);
        if (child == ASSERTION) return child;
        if (child == EXPANDED) {
            result = child;
            next = last_state(build.nfa);
        }
    }
    return result;
}

static Expansion expand_repetition(TsNfaBuild build, const TsRegexHir *hir, uint32_t next) {
    const TsRegexHir *sub = &hir->subs.items[0];
    const uint32_t min = hir->min;
    if (!hir->has_max) {
        if (min == 0) return zero_or_more(build, sub, next);
        if (min == 1) return one_or_more(build, sub, next);
        const Expansion tail = zero_or_more(build, sub, next);
        return tail == EXPANDED ? expand_count(build, sub, min, next) : tail;
    }
    if (min == 0 && hir->max == 1) return zero_or_one(build, sub, next);
    Expansion result = expand_count(build, sub, min, next);
    if (result == ASSERTION) return result;
    for (uint32_t i = min; i < hir->max; ++i) {
        if (result == EXPANDED) next = last_state(build.nfa);
        const Expansion opt = zero_or_one(build, sub, next);
        if (opt == ASSERTION) return opt;
        if (opt == EXPANDED) result = opt;
    }
    return result;
}

static Expansion expand_concat(TsNfaBuild build, const TsRegexHirs *subs, uint32_t next) {
    Expansion result = EMPTY;
    for (size_t i = subs->len; i > 0; --i) {
        const Expansion child = expand(build, &subs->items[i - 1], next);
        if (child == ASSERTION) return child;
        if (child == EXPANDED) {
            result = child;
            next = last_state(build.nfa);
        }
    }
    return result;
}

static Expansion expand_alternation(TsNfaBuild build, const TsRegexHirs *subs, uint32_t next) {
    TsNfaIds ids = ARRAY_INIT;
    for (size_t i = 0; i < subs->len; ++i) {
        const Expansion child = expand(build, &subs->items[i], next);
        if (child == ASSERTION) {
            array_free(&ids);
            return child;
        }
        array_push(&ids, child == EXPANDED ? last_state(build.nfa) : next);
    }
    ts_nfa_push_alternatives(build.nfa, ids.items, ids.len);
    array_free(&ids);
    return EXPANDED;
}

static Expansion expand(TsNfaBuild build, const TsRegexHir *hir, uint32_t next) {
    switch (hir->kind) {
        case TS_HIR_EMPTY: return EMPTY;
        case TS_HIR_LITERAL:
            ts_nfa_expand_literal(build, str_view(&hir->literal), next);
            return EXPANDED;
        case TS_HIR_CLASS:
            expand_class(build, &hir->cls, next);
            return EXPANDED;
        case TS_HIR_LOOK: return ASSERTION;
        case TS_HIR_REPETITION: return expand_repetition(build, hir, next);
        case TS_HIR_CAPTURE: return expand(build, &hir->subs.items[0], next);
        case TS_HIR_CONCAT: return expand_concat(build, &hir->subs, next);
        case TS_HIR_ALTERNATION: return expand_alternation(build, &hir->subs, next);
    }
    return EMPTY;
}

bool ts_nfa_expand_hir(TsNfaBuild build, const TsRegexHir *hir, uint32_t next, bool *expanded) {
    const size_t start = build.nfa->len;
    const Expansion result = expand(build, hir, next);
    *expanded = result == EXPANDED;
    if (result != ASSERTION) return true;
    while (build.nfa->len > start) ts_nfa_pop(build.nfa);
    return false;
}

bool ts_nfa_expand_pattern(TsNfaBuild build, StrView pattern, bool case_insensitive, uint32_t next,
                          bool *expanded, Str *error) {
    Str source = STR_INIT;
    str_append(&source, pattern);
    str_replace_all(&source, SV_LIT("\\w"), SV_LIT("[0-9A-Za-z_]"));
    str_replace_all(&source, SV_LIT("\\s"), SV_LIT("[\\t-\\r ]"));
    str_replace_all(&source, SV_LIT("\\d"), SV_LIT("[0-9]"));
    str_replace_all(&source, SV_LIT("\\W"), SV_LIT("[^0-9A-Za-z_]"));
    str_replace_all(&source, SV_LIT("\\S"), SV_LIT("[^\\t-\\r ]"));
    str_replace_all(&source, SV_LIT("\\D"), SV_LIT("[^0-9]"));
    TsRegexHir hir = {0};
    *expanded = false;
    const bool parsed = ts_regex_parse(str_view(&source), case_insensitive, &hir, error);
    str_free(&source);
    if (!parsed) return false;
    const bool ok = ts_nfa_expand_hir(build, &hir, next, expanded);
    ts_regex_hir_free(&hir);
    if (!ok) {
        str_clear(error);
        str_append(error, SV_LIT("Regex error: Assertions are not supported"));
    }
    return ok;
}

static TsRuleView child_rule(TsRuleRead read, TsRuleView rule, size_t index) {
    return read(rule.children, index);
}

static bool rule_is_empty(TsRuleRead read, TsRuleView rule) {
    switch (rule.kind) {
        case TS_VIEW_STRING:
            return !rule.value.len;
        case TS_VIEW_REPEAT:
        case TS_VIEW_METADATA:
        case TS_VIEW_RESERVED:
            return rule_is_empty(read, child_rule(read, rule, 0));
        case TS_VIEW_CHOICE:
            for (size_t i = 0; i < rule.child_count; ++i)
                if (rule_is_empty(read, child_rule(read, rule, i))) return true;
            return false;
        case TS_VIEW_SEQUENCE:
            for (size_t i = 0; i < rule.child_count; ++i)
                if (!rule_is_empty(read, child_rule(read, rule, i))) return false;
            return true;
        case TS_VIEW_BLANK:
        case TS_VIEW_PATTERN:
        case TS_VIEW_NAMED_SYMBOL:
        case TS_VIEW_SYMBOL:
            return false;
    }
    return false;
}

static int32_t implicit_precedence(TsRuleRead read, TsRuleView rule) {
    int32_t precedence = 0;
    while (rule.kind == TS_VIEW_METADATA) {
        if (rule.immediate) ++precedence;
        rule = child_rule(read, rule, 0);
    }
    return precedence + (rule.kind == TS_VIEW_STRING ? 2 : 0);
}

typedef enum RuleExpansion { RULE_EMPTY, RULE_EXPANDED, RULE_ERROR } RuleExpansion;

static RuleExpansion expand_rule(TsNfaBuild build, TsRuleRead read, TsRuleView rule, uint32_t next, Str *error);

static RuleExpansion expand_choice(TsNfaBuild build, TsRuleRead read, TsRuleView rule, uint32_t next, Str *error) {
    TsNfaIds ids = ARRAY_INIT;
    for (size_t i = 0; i < rule.child_count; ++i) {
        const RuleExpansion result = expand_rule(build, read, child_rule(read, rule, i), next, error);
        if (result == RULE_ERROR) {
            array_free(&ids);
            return result;
        }
        array_push(&ids, result == RULE_EXPANDED ? last_state(build.nfa) : next);
    }
    ts_nfa_push_alternatives(build.nfa, ids.items, ids.len);
    array_free(&ids);
    return RULE_EXPANDED;
}

static RuleExpansion expand_sequence(TsNfaBuild build, TsRuleRead read, TsRuleView rule, uint32_t next, Str *error) {
    RuleExpansion result = RULE_EMPTY;
    for (size_t i = rule.child_count; i > 0; --i) {
        const RuleExpansion member = expand_rule(build, read, child_rule(read, rule, i - 1), next, error);
        if (member == RULE_ERROR) return member;
        if (member == RULE_EXPANDED) result = member;
        next = last_state(build.nfa);
    }
    return result;
}

static RuleExpansion expand_rule(TsNfaBuild build, TsRuleRead read, TsRuleView rule, uint32_t next, Str *error) {
    switch (rule.kind) {
        case TS_VIEW_PATTERN: {
            bool expanded;
            if (!ts_nfa_expand_pattern(build, rule.value, rule.case_insensitive, next, &expanded, error))
                return RULE_ERROR;
            return expanded ? RULE_EXPANDED : RULE_EMPTY;
        }
        case TS_VIEW_STRING:
            return ts_nfa_expand_literal(build, rule.value, next) ? RULE_EXPANDED : RULE_EMPTY;
        case TS_VIEW_CHOICE:
            return expand_choice(build, read, rule, next, error);
        case TS_VIEW_SEQUENCE:
            return expand_sequence(build, read, rule, next, error);
        case TS_VIEW_REPEAT: {
            ts_nfa_push_accept(build.nfa, 0, 0);
            const uint32_t split = last_state(build.nfa);
            const RuleExpansion result = expand_rule(build, read, child_rule(read, rule, 0), split, error);
            if (result == RULE_EXPANDED) ts_nfa_set_split(build.nfa, split, last_state(build.nfa), next);
            return result;
        }
        case TS_VIEW_METADATA:
            if (rule.has_precedence) build.precedence = rule.precedence;
            return expand_rule(build, read, child_rule(read, rule, 0), next, error);
        case TS_VIEW_BLANK:
            return RULE_EMPTY;
        case TS_VIEW_RESERVED:
        case TS_VIEW_NAMED_SYMBOL:
        case TS_VIEW_SYMBOL:
            str_clear(error);
            str_append(error, SV_LIT("Grammar error: Unexpected rule"));
            return RULE_ERROR;
    }
    return RULE_ERROR;
}

bool ts_nfa_expand_token(TsNfa *nfa, TsRuleRead read, TsRuleView rule, TsRuleView separator, size_t variable,
                         StrView name, TsLexToken *token, Str *error) {
    if (rule_is_empty(read, rule)) {
        str_clear(error);
        str_append(error, SV_LIT("The rule `"));
        str_append(error, name);
        str_append(error, SV_LIT("` matches the empty string.\n"
                                 "Tree-sitter does not support syntactic rules that match the empty "
                                 "string\nunless they are used only as the grammar's start rule.\n"));
        return false;
    }
    const size_t start = nfa->len;
    const bool metadata = rule.kind == TS_VIEW_METADATA;
    ts_nfa_push_accept(nfa, variable, metadata && rule.has_precedence ? rule.precedence : 0);
    Str detail = STR_INIT;
    RuleExpansion result = expand_rule((TsNfaBuild){.nfa = nfa}, read, rule, last_state(nfa), &detail);
    if (result != RULE_ERROR && !(metadata && rule.immediate)) {
        result = expand_rule((TsNfaBuild){.nfa = nfa, .separator = true}, read, separator, last_state(nfa), &detail);
    }
    if (result == RULE_ERROR) {
        while (nfa->len > start) ts_nfa_pop(nfa);
        str_clear(error);
        str_append(error, SV_LIT("Error processing rule "));
        str_append(error, name);
        str_append(error, SV_LIT(": "));
        str_append(error, str_view(&detail));
        str_free(&detail);
        return false;
    }
    str_free(&detail);
    *token = (TsLexToken){last_state(nfa), implicit_precedence(read, rule)};
    return true;
}
