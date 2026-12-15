#include "regex_hir.h"

#include "regex_input.h"

static TsRegexHir hir_new(TsRegexHirKind kind) {
    return (TsRegexHir){.kind = kind, .greedy = true};
}

static TsRegexLength length(size_t size) {
    return (TsRegexLength){true, size};
}

void ts_regex_hir_free(TsRegexHir *hir) {
    str_free(&hir->literal);
    ts_regex_class_free(&hir->cls);
    str_free(&hir->capture_name);
    ts_regex_hirs_free(&hir->subs);
    *hir = hir_new(TS_HIR_EMPTY);
}

void ts_regex_hirs_free(TsRegexHirs *hirs) {
    for (size_t i = 0; i < hirs->len; ++i) ts_regex_hir_free(&hirs->items[i]);
    array_free(hirs);
}

void ts_regex_hirs_push(TsRegexHirs *hirs, TsRegexHir owned) { array_push(hirs, owned); }

static TsRegexHir take(TsRegexHir *hir) {
    const TsRegexHir result = *hir;
    *hir = hir_new(TS_HIR_EMPTY);
    return result;
}

static TsRegexHir singleton(TsRegexHirs *hirs) {
    TsRegexHir only = hirs->items[0];
    array_free(hirs);
    return only;
}

TsRegexHir ts_regex_hir_empty(void) {
    TsRegexHir hir = hir_new(TS_HIR_EMPTY);
    hir.minimum_len = hir.maximum_len = length(0);
    return hir;
}

TsRegexHir ts_regex_hir_look(void) {
    TsRegexHir hir = ts_regex_hir_empty();
    hir.kind = TS_HIR_LOOK;
    return hir;
}

static TsRegexHir literal_owned(Str bytes) {
    if (!bytes.len) {
        str_free(&bytes);
        return ts_regex_hir_empty();
    }
    TsRegexHir hir = hir_new(TS_HIR_LITERAL);
    hir.minimum_len = hir.maximum_len = length(bytes.len);
    hir.literal = bytes;
    return hir;
}

TsRegexHir ts_regex_hir_literal(StrView bytes) {
    Str str = STR_INIT;
    str_append_n(&str, bytes.ptr, bytes.len);
    return literal_owned(str);
}

TsRegexHir ts_regex_hir_class(TsRegexClass cls) {
    TsRegexHir hir = hir_new(TS_HIR_CLASS);
    hir.cls = cls;
    if (!cls.len) return hir;
    if (cls.len == 1 && cls.items[0].first == cls.items[0].second) {
        char bytes[4];
        const size_t len = ts_regex_utf8_encode(cls.items[0].first, bytes);
        ts_regex_class_free(&cls);
        return ts_regex_hir_literal(sv_make(bytes, len));
    }
    hir.minimum_len = length(ts_regex_utf8_width(cls.items[0].first));
    hir.maximum_len = length(ts_regex_utf8_width(array_last(&cls).second));
    return hir;
}

TsRegexHir ts_regex_hir_repetition(uint32_t min, bool has_max, uint32_t max, bool greedy, TsRegexHir sub) {
    if (sub.maximum_len.known && sub.maximum_len.value == 0) {
        if (min > 1) min = 1;
        max = has_max && max < 1 ? max : 1;
        has_max = true;
    }
    if (has_max && min == 0 && max == 0) {
        ts_regex_hir_free(&sub);
        return ts_regex_hir_empty();
    }
    if (has_max && min == 1 && max == 1) return sub;

    TsRegexHir hir = hir_new(TS_HIR_REPETITION);
    if (sub.minimum_len.known) hir.minimum_len = length(sub.minimum_len.value * min);
    if (has_max && sub.maximum_len.known) hir.maximum_len = length(sub.maximum_len.value * max);
    hir.min = min;
    hir.has_max = has_max;
    hir.max = max;
    hir.greedy = greedy;
    array_push(&hir.subs, sub);
    return hir;
}

TsRegexHir ts_regex_hir_capture(uint32_t index, StrView name, TsRegexHir sub) {
    TsRegexHir hir = hir_new(TS_HIR_CAPTURE);
    hir.minimum_len = sub.minimum_len;
    hir.maximum_len = sub.maximum_len;
    hir.capture_index = index;
    hir.has_capture_name = name.ptr != NULL;
    if (name.ptr) str_append_n(&hir.capture_name, name.ptr, name.len);
    array_push(&hir.subs, sub);
    return hir;
}

static bool equal(const TsRegexHir *left, const TsRegexHir *right) {
    if (left->kind != right->kind) return false;
    switch (left->kind) {
        case TS_HIR_EMPTY:
        case TS_HIR_LOOK:
            return true;
        case TS_HIR_LITERAL:
            return sv_eq(str_view(&left->literal), str_view(&right->literal));
        case TS_HIR_CLASS:
            return ts_regex_class_equal(&left->cls, &right->cls);
        case TS_HIR_REPETITION:
            if (left->min != right->min || left->has_max != right->has_max ||
                (left->has_max && left->max != right->max) || left->greedy != right->greedy) return false;
            break;
        case TS_HIR_CAPTURE:
            if (left->capture_index != right->capture_index || left->has_capture_name != right->has_capture_name ||
                !sv_eq(str_view(&left->capture_name), str_view(&right->capture_name))) return false;
            break;
        case TS_HIR_CONCAT:
        case TS_HIR_ALTERNATION:
            break;
    }
    if (left->subs.len != right->subs.len) return false;
    for (size_t i = 0; i < left->subs.len; ++i)
        if (!equal(&left->subs.items[i], &right->subs.items[i])) return false;
    return true;
}

static TsRegexHirs flatten(TsRegexHirs subs, TsRegexHirKind kind) {
    TsRegexHirs out = ARRAY_INIT;
    for (size_t i = 0; i < subs.len; ++i) {
        TsRegexHir *sub = &subs.items[i];
        if (sub->kind == kind) {
            for (size_t j = 0; j < sub->subs.len; ++j) array_push(&out, take(&sub->subs.items[j]));
            ts_regex_hir_free(sub);
        } else {
            array_push(&out, take(sub));
        }
    }
    array_free(&subs);
    return out;
}

static TsRegexLength sum(TsRegexLength a, TsRegexLength b) {
    return a.known && b.known ? length(a.value + b.value) : (TsRegexLength){0};
}

TsRegexHir ts_regex_hir_concat(TsRegexHirs subs) {
    TsRegexHirs flat = flatten(subs, TS_HIR_CONCAT);
    TsRegexHirs out = ARRAY_INIT;
    Str prior = STR_INIT;
    for (size_t i = 0; i < flat.len; ++i) {
        TsRegexHir *sub = &flat.items[i];
        if (sub->kind == TS_HIR_EMPTY) {
            ts_regex_hir_free(sub);
            continue;
        }
        if (sub->kind == TS_HIR_LITERAL) {
            if (!prior.len) {
                prior = sub->literal;
                sub->literal = (Str)STR_INIT;
            } else {
                str_append_n(&prior, sub->literal.ptr, sub->literal.len);
            }
            ts_regex_hir_free(sub);
            continue;
        }
        if (prior.len) {
            array_push(&out, literal_owned(prior));
            prior = (Str)STR_INIT;
        }
        array_push(&out, take(sub));
    }
    if (prior.len) array_push(&out, literal_owned(prior));
    array_free(&flat);
    if (!out.len) {
        array_free(&out);
        return ts_regex_hir_empty();
    }
    if (out.len == 1) return singleton(&out);
    TsRegexHir hir = hir_new(TS_HIR_CONCAT);
    hir.subs = out;
    hir.minimum_len = hir.maximum_len = length(0);
    for (size_t i = 0; i < out.len; ++i) {
        hir.minimum_len = sum(hir.minimum_len, out.items[i].minimum_len);
        hir.maximum_len = sum(hir.maximum_len, out.items[i].maximum_len);
    }
    return hir;
}

static TsRegexHir alternation_node(TsRegexHirs subs) {
    TsRegexHir hir = hir_new(TS_HIR_ALTERNATION);
    hir.subs = subs;
    hir.minimum_len = subs.items[0].minimum_len;
    hir.maximum_len = subs.items[0].maximum_len;
    for (size_t i = 1; i < subs.len; ++i) {
        const TsRegexHir *sub = &subs.items[i];
        if (!sub->minimum_len.known) hir.minimum_len = (TsRegexLength){0};
        else if (hir.minimum_len.known && sub->minimum_len.value < hir.minimum_len.value)
            hir.minimum_len = sub->minimum_len;
        if (!sub->maximum_len.known) hir.maximum_len = (TsRegexLength){0};
        else if (hir.maximum_len.known && sub->maximum_len.value > hir.maximum_len.value)
            hir.maximum_len = sub->maximum_len;
    }
    return hir;
}

static size_t common_prefix(const TsRegexHirs *subs) {
    const TsRegexHir *first = &subs->items[0];
    if (first->kind != TS_HIR_CONCAT) return 0;
    size_t prefix = first->subs.len;
    for (size_t i = 1; i < subs->len && prefix; ++i) {
        const TsRegexHir *sub = &subs->items[i];
        if (sub->kind != TS_HIR_CONCAT) return 0;
        size_t common = 0;
        while (common < prefix && common < sub->subs.len &&
               equal(&first->subs.items[common], &sub->subs.items[common])) ++common;
        prefix = common;
    }
    return prefix;
}

static TsRegexHir lift_prefix(TsRegexHirs subs, size_t prefix) {
    TsRegexHirs prefix_nodes = ARRAY_INIT, suffix_alts = ARRAY_INIT;
    for (size_t i = 0; i < prefix; ++i)
        array_push(&prefix_nodes, take(&subs.items[0].subs.items[i]));
    for (size_t i = 0; i < subs.len; ++i) {
        TsRegexHirs suffix = ARRAY_INIT;
        TsRegexHirs *children = &subs.items[i].subs;
        for (size_t j = prefix; j < children->len; ++j) array_push(&suffix, take(&children->items[j]));
        array_push(&suffix_alts, ts_regex_hir_concat(suffix));
    }
    ts_regex_hirs_free(&subs);
    array_push(&prefix_nodes, ts_regex_hir_alternation(suffix_alts));
    return ts_regex_hir_concat(prefix_nodes);
}

static bool merge_classes(TsRegexClass *cls, const TsRegexHirs *subs, TsRegexHirKind kind) {
    for (size_t i = 0; i < subs->len; ++i) {
        const TsRegexHir *sub = &subs->items[i];
        if (sub->kind != kind) return false;
        if (kind == TS_HIR_CLASS) {
            ts_regex_class_union(cls, &sub->cls);
        } else {
            uint32_t c;
            if (!ts_regex_utf8_single(sub->literal.ptr, sub->literal.len, &c)) return false;
            ts_regex_class_append(cls, c, c);
        }
    }
    ts_regex_class_canonicalize(cls);
    return true;
}

TsRegexHir ts_regex_hir_alternation(TsRegexHirs subs) {
    TsRegexHirs out = flatten(subs, TS_HIR_ALTERNATION);
    if (!out.len) {
        array_free(&out);
        return ts_regex_hir_class((TsRegexClass)ARRAY_INIT);
    }
    if (out.len == 1) return singleton(&out);
    TsRegexClass cls = ARRAY_INIT;
    bool merged = merge_classes(&cls, &out, out.items[0].kind == TS_HIR_CLASS ? TS_HIR_CLASS : TS_HIR_LITERAL);
    if (merged) {
        ts_regex_hirs_free(&out);
        return ts_regex_hir_class(cls);
    }
    ts_regex_class_free(&cls);
    const size_t prefix = common_prefix(&out);
    return prefix ? lift_prefix(out, prefix) : alternation_node(out);
}
