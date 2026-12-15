#include "parse_item.h"

static int order_size(size_t a, size_t b) { return (a > b) - (a < b); }
static int order_int(int32_t a, int32_t b) { return (a > b) - (a < b); }

static int order_symbol(TsRuleSymbol a, TsRuleSymbol b) {
    return a.kind != b.kind ? order_size(a.kind, b.kind) : order_size(a.index, b.index);
}

static int order_precedence(TsFlatPrecedence a, TsFlatPrecedence b) {
    if (a.kind != b.kind) return order_size(a.kind, b.kind);
    if (a.kind == TS_FLAT_PREC_INT) return order_int(a.integer, b.integer);
    if (a.kind == TS_FLAT_PREC_NAME) return sv_cmp(a.name, b.name);
    return 0;
}

static int order_optional_text(bool a_has, StrView a, bool b_has, StrView b) {
    if (a_has != b_has) return order_size(a_has, b_has);
    return a_has ? sv_cmp(a, b) : 0;
}

static int order_fields(TsFlatStep a, TsFlatStep b) {
    int order = order_optional_text(a.has_alias, a.alias, b.has_alias, b.alias);
    if (order) return order;
    if (a.has_alias && a.alias_named != b.alias_named) return order_size(a.alias_named, b.alias_named);
    return order_optional_text(a.has_field_name, a.field_name, b.has_field_name, b.field_name);
}

static int order_step(TsFlatStep a, TsFlatStep b) {
    int order = order_symbol(a.symbol, b.symbol);
    if (order) return order;
    order = order_precedence(a.precedence, b.precedence);
    if (order) return order;
    if (a.associativity != b.associativity) return order_size(a.associativity, b.associativity);
    order = order_fields(a, b);
    if (order) return order;
    return order_size(a.reserved_word_set_id, b.reserved_word_set_id);
}

static TsFlatStep previous_step(TsParseItemView item, TsReadParseStep read) {
    return item.step ? read(item.production, item.step - 1) : (TsFlatStep){0};
}

static int compare(TsParseItemView left, TsParseItemView right, TsReadParseStep read, bool strict) {
    if (left.step != right.step) return order_size(left.step, right.step);
    if (left.variable != right.variable) return order_size(left.variable, right.variable);
    if (left.dynamic_precedence != right.dynamic_precedence)
        return order_int(left.dynamic_precedence, right.dynamic_precedence);
    if (left.step_count != right.step_count) return order_size(left.step_count, right.step_count);
    if (strict && left.inherited_fields != right.inherited_fields)
        return order_size(left.inherited_fields, right.inherited_fields);
    if (left.production == right.production) return 0;

    const TsFlatStep prev_left = previous_step(left, read), prev_right = previous_step(right, read);
    int order = order_precedence(prev_left.precedence, prev_right.precedence);
    if (order) return order;
    if (prev_left.associativity != prev_right.associativity)
        return order_size(prev_left.associativity, prev_right.associativity);
    for (size_t i = 0; i < left.step_count; ++i) {
        const TsFlatStep a = read(left.production, i), b = read(right.production, i);
        if (i < left.step) {
            order = order_fields(a, b);
            if (!order && strict && left.inherited_fields) order = order_symbol(a.symbol, b.symbol);
        } else {
            order = order_step(a, b);
        }
        if (order) return order;
    }
    return 0;
}

int ts_parse_item_compare(TsParseItemView left, TsParseItemView right, TsReadParseStep read) {
    return compare(left, right, read, false);
}

bool ts_parse_item_equal(TsParseItemView left, TsParseItemView right, TsReadParseStep read) {
    return compare(left, right, read, true) == 0;
}

static size_t mix(size_t h, size_t v) { return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2)); }
static size_t hash_symbol(TsRuleSymbol symbol) { return symbol.index * 8 + symbol.kind; }

static size_t hash_fields(size_t hash, TsFlatStep step, TsParseItemStringHash hash_text) {
    if (step.has_alias) hash = mix(hash, hash_text(step.alias) * 2 + step.alias_named);
    if (step.has_field_name) hash = mix(hash, hash_text(step.field_name));
    return hash;
}

static size_t hash_precedence(size_t hash, TsFlatStep step, TsParseItemStringHash hash_text) {
    hash = mix(hash, (size_t)step.precedence.kind * 977 + (size_t)step.precedence.integer);
    hash = mix(hash, hash_text(step.precedence.name));
    return mix(hash, step.associativity);
}

size_t ts_parse_item_hash(TsParseItemView item, TsReadParseStep read, TsParseItemStringHash hash_text) {
    size_t hash = mix(item.variable, item.step);
    hash = mix(hash, (size_t)item.dynamic_precedence);
    hash = mix(hash, item.step_count);
    hash = mix(hash, item.inherited_fields);
    hash = hash_precedence(hash, previous_step(item, read), hash_text);
    for (size_t i = 0; i < item.step_count; ++i) {
        const TsFlatStep step = read(item.production, i);
        if (i < item.step) {
            hash = hash_fields(hash, step, hash_text);
            if (item.inherited_fields) hash = mix(hash, hash_symbol(step.symbol));
        } else {
            size_t sub = hash_precedence(hash_symbol(step.symbol), step, hash_text);
            sub = hash_fields(sub, step, hash_text);
            hash = mix(hash, mix(sub, step.reserved_word_set_id));
        }
    }
    return hash;
}
