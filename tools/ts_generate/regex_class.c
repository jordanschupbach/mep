#include "regex_class.h"

enum { MAX_SCALAR = 0x10FFFF };

static uint32_t minimum(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t maximum(uint32_t a, uint32_t b) { return a > b ? a : b; }
static uint32_t successor(uint32_t c) { return c == 0xD7FF ? 0xE000 : c + 1; }
static uint32_t predecessor(uint32_t c) { return c == 0xE000 ? 0xD7FF : c - 1; }

static TsRegexRange ordered_range(uint32_t a, uint32_t b) {
    return (TsRegexRange){minimum(a, b), maximum(a, b)};
}

static int compare_ranges(const void *left, const void *right) {
    const TsRegexRange *a = left, *b = right;
    if (a->first != b->first) return a->first < b->first ? -1 : 1;
    return (a->second > b->second) - (a->second < b->second);
}

void ts_regex_class_free(TsRegexClass *cls) { array_free(cls); }

static void append_ranges(TsRegexClass *cls, const TsRegexClass *other) {
    if (!other->len) return;
    const size_t start = cls->len;
    array_resize(cls, start + other->len);
    memcpy(cls->items + start, other->items, other->len * sizeof(*other->items));
}

void ts_regex_class_copy(TsRegexClass *out, const TsRegexClass *cls) {
    if (out == cls) return;
    array_clear(out);
    append_ranges(out, cls);
}

void ts_regex_class_append(TsRegexClass *cls, uint32_t lower, uint32_t upper) {
    array_push(cls, ((TsRegexRange){lower, upper}));
}

bool ts_regex_class_equal(const TsRegexClass *left, const TsRegexClass *right) {
    if (left->len != right->len) return false;
    for (size_t i = 0; i < left->len; ++i)
        if (compare_ranges(&left->items[i], &right->items[i]) != 0) return false;
    return true;
}

void ts_regex_class_canonicalize(TsRegexClass *cls) {
    size_t i = 1;
    while (i < cls->len && cls->items[i].first > cls->items[i - 1].second + 1) ++i;
    if (i >= cls->len) return;

    qsort(cls->items, cls->len, sizeof(*cls->items), compare_ranges);
    size_t write = 1;
    for (i = 1; i < cls->len; ++i) {
        const TsRegexRange next = cls->items[i];
        TsRegexRange *last = &cls->items[write - 1];
        if (next.first <= last->second + 1)
            last->second = maximum(last->second, next.second);
        else
            cls->items[write++] = next;
    }
    cls->len = write;
}

void ts_regex_class_union(TsRegexClass *cls, const TsRegexClass *other) {
    if (!other->len || ts_regex_class_equal(cls, other)) return;
    append_ranges(cls, other);
    ts_regex_class_canonicalize(cls);
}

static void replace(TsRegexClass *cls, TsRegexClass out) {
    array_free(cls);
    *cls = out;
}

void ts_regex_class_intersect(TsRegexClass *cls, const TsRegexClass *other) {
    TsRegexClass out = ARRAY_INIT;
    size_t a = 0, b = 0;
    while (a < cls->len && b < other->len) {
        const TsRegexRange left = cls->items[a], right = other->items[b];
        const uint32_t lower = maximum(left.first, right.first);
        const uint32_t upper = minimum(left.second, right.second);
        if (lower <= upper) ts_regex_class_append(&out, lower, upper);
        if (left.second < right.second) ++a;
        else ++b;
    }
    replace(cls, out);
}

void ts_regex_class_difference(TsRegexClass *cls, const TsRegexClass *other) {
    if (!other->len) return;
    TsRegexClass out = ARRAY_INIT;
    size_t b = 0;
    for (size_t a = 0; a < cls->len; ++a) {
        TsRegexRange remaining = cls->items[a];
        while (b < other->len && other->items[b].second < remaining.first) ++b;
        bool consumed = false;
        while (b < other->len && other->items[b].first <= remaining.second &&
               other->items[b].second >= remaining.first) {
            const TsRegexRange cut = other->items[b];
            if (cut.first <= remaining.first && cut.second >= remaining.second) {
                consumed = true;
                break;
            }
            if (cut.first > remaining.first) {
                const TsRegexRange lower = ordered_range(remaining.first, predecessor(cut.first));
                if (cut.second >= remaining.second) {
                    if (cut.second == remaining.second) ++b;
                    remaining = lower;
                    break;
                }
                array_push(&out, lower);
            }
            remaining = ordered_range(successor(cut.second), remaining.second);
            ++b;
        }
        if (!consumed) array_push(&out, remaining);
    }
    replace(cls, out);
}

void ts_regex_class_symmetric_difference(TsRegexClass *cls, const TsRegexClass *other) {
    TsRegexClass intersection = ARRAY_INIT;
    ts_regex_class_copy(&intersection, cls);
    ts_regex_class_intersect(&intersection, other);
    ts_regex_class_union(cls, other);
    ts_regex_class_difference(cls, &intersection);
    array_free(&intersection);
}

void ts_regex_class_negate(TsRegexClass *cls) {
    if (!cls->len) {
        ts_regex_class_append(cls, 0, MAX_SCALAR);
        return;
    }
    TsRegexClass out = ARRAY_INIT;
    if (cls->items[0].first > 0)
        array_push(&out, ordered_range(0, predecessor(cls->items[0].first)));
    for (size_t i = 1; i < cls->len; ++i)
        array_push(&out, ordered_range(successor(cls->items[i - 1].second), predecessor(cls->items[i].first)));
    if (array_last(cls).second < MAX_SCALAR)
        array_push(&out, ordered_range(successor(array_last(cls).second), MAX_SCALAR));
    replace(cls, out);
}

static size_t first_fold(const TsRegexFold *folds, size_t count, uint32_t codepoint) {
    size_t lower = 0, upper = count;
    while (lower < upper) {
        const size_t mid = lower + (upper - lower) / 2;
        if (folds[mid].c < codepoint) lower = mid + 1;
        else upper = mid;
    }
    return lower;
}

bool ts_regex_has_case_fold(const TsRegexFold *folds, size_t count, uint32_t codepoint) {
    const size_t index = first_fold(folds, count, codepoint);
    return index < count && folds[index].c == codepoint;
}

void ts_regex_class_case_fold(TsRegexClass *cls, const TsRegexFold *folds, size_t count, const uint32_t *targets) {
    const size_t range_count = cls->len;
    for (size_t i = 0; i < range_count; ++i) {
        const TsRegexRange range = cls->items[i];
        for (size_t j = first_fold(folds, count, range.first); j < count && folds[j].c <= range.second; ++j) {
            const TsRegexFold fold = folds[j];
            for (uint32_t k = 0; k < fold.count; ++k) {
                const uint32_t target = targets[fold.offset + k];
                ts_regex_class_append(cls, target, target);
            }
        }
    }
    ts_regex_class_canonicalize(cls);
}

struct TsRegexAsciiClass {
    const char *name;
    size_t count;
    TsRegexRange ranges[4];
};

static const TsRegexAsciiClass ascii_classes[] = {
    {"alnum", 3, {{'0', '9'}, {'A', 'Z'}, {'a', 'z'}}},
    {"alpha", 2, {{'A', 'Z'}, {'a', 'z'}}},
    {"ascii", 1, {{0, 0x7F}}},
    {"blank", 2, {{'\t', '\t'}, {' ', ' '}}},
    {"cntrl", 2, {{0, 0x1F}, {0x7F, 0x7F}}},
    {"digit", 1, {{'0', '9'}}},
    {"graph", 1, {{'!', '~'}}},
    {"lower", 1, {{'a', 'z'}}},
    {"print", 1, {{' ', '~'}}},
    {"punct", 4, {{'!', '/'}, {':', '@'}, {'[', '`'}, {'{', '~'}}},
    {"space", 2, {{'\t', '\r'}, {' ', ' '}}},
    {"upper", 1, {{'A', 'Z'}}},
    {"word", 4, {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}}},
    {"xdigit", 3, {{'0', '9'}, {'A', 'F'}, {'a', 'f'}}},
};

const TsRegexAsciiClass *ts_regex_ascii_class(const uint32_t *name, size_t len) {
    for (size_t i = 0; i < sizeof(ascii_classes) / sizeof(*ascii_classes); ++i) {
        const TsRegexAsciiClass *entry = &ascii_classes[i];
        if (strlen(entry->name) != len) continue;
        size_t j = 0;
        while (j < len && name[j] == (unsigned char)entry->name[j]) ++j;
        if (j == len) return entry;
    }
    return NULL;
}

void ts_regex_class_load_ascii(TsRegexClass *out, const TsRegexAsciiClass *ascii) {
    array_resize(out, ascii->count);
    memcpy(out->items, ascii->ranges, ascii->count * sizeof(*out->items));
}
