#include "regex_unicode.h"

#include "base/mem.h"
#include "unicode_tables.h"

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define FIND(a, name) find_table((a), COUNT(a), (name))

static const char property_missing[] = "Unicode property not found";
static const char value_missing[] = "Unicode property value not found";

static const Table *find_table(const Table *tables, size_t count, const char *name) {
    if (name) {
        for (size_t i = 0; i < count; ++i)
            if (!strcmp(tables[i].name, name)) return &tables[i];
    }
    return NULL;
}

static void load_table(TsRegexClass *out, const Table *table) {
    array_clear(out);
    array_reserve(out, table->count);
    for (uint32_t i = 0; i < table->count; ++i) {
        const Range range = kRanges[table->offset + i];
        ts_regex_class_append(out, range.lo, range.hi);
    }
    ts_regex_class_canonicalize(out);
}

static bool in_table(const Table *table, uint32_t c) {
    const Range *ranges = kRanges + table->offset;
    size_t lower = 0, upper = table->count;
    while (lower < upper) {
        const size_t mid = lower + (upper - lower) / 2;
        if (ranges[mid].hi < c) lower = mid + 1;
        else upper = mid;
    }
    return lower < table->count && ranges[lower].lo <= c;
}

bool ts_regex_is_alphabetic(uint32_t c) { return in_table(&kPropertyBool[kAlphabeticIndex], c); }

bool ts_regex_is_alphanumeric(uint32_t c) {
    return ts_regex_is_alphabetic(c) || in_table(&kGeneralCategory[kDecimalNumberIndex], c) ||
           in_table(&kGeneralCategory[kLetterNumberIndex], c) ||
           in_table(&kGeneralCategory[kOtherNumberIndex], c);
}

bool ts_regex_is_whitespace(uint32_t c) { return in_table(&kPerlSpace, c); }
bool ts_regex_unicode_has_fold(uint32_t c) { return ts_regex_has_case_fold(kFolds, COUNT(kFolds), c); }

void ts_regex_unicode_fold(TsRegexClass *out) {
    ts_regex_class_case_fold(out, kFolds, COUNT(kFolds), kFoldTargets);
}

void ts_regex_unicode_perl(TsRegexClass *out, TsRegexPerlClass kind) {
    switch (kind) {
        case TS_REGEX_DIGIT: load_table(out, &kPerlDecimal); break;
        case TS_REGEX_SPACE: load_table(out, &kPerlSpace); break;
        case TS_REGEX_WORD: load_table(out, &kPerlWord); break;
    }
}

static char *normalize(const char *text, size_t len) {
    const bool prefix = len >= 2 && (text[0] == 'i' || text[0] == 'I') && (text[1] == 's' || text[1] == 'S');
    char *out = xmalloc(len + 1);
    size_t n = 0;
    for (size_t i = prefix ? 2 : 0; i < len; ++i) {
        const unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '_' || c == '-' || c > 0x7F) continue;
        // Preserve an embedded NUL as a byte that cannot occur in an alias.
        out[n++] = c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : (c ? (char)c : '\1');
    }
    out[n] = '\0';
    if (prefix && !strcmp(out, "c")) memcpy(out, "isc", 4);
    return out;
}

static const char *canonical(const Name *names, size_t count, const char *query) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(names[i].normalized, query)) return names[i].canonical;
    return NULL;
}

static const Values *property_values(const char *property) {
    for (size_t i = 0; i < COUNT(kPropertyValues); ++i)
        if (!strcmp(kPropertyValues[i].property, property)) return &kPropertyValues[i];
    return NULL;
}

static const char *category_name(const char *name) {
    if (!strcmp(name, "any")) return "Any";
    if (!strcmp(name, "assigned")) return "Assigned";
    if (!strcmp(name, "ascii")) return "ASCII";
    return canonical(kValuesGeneralCategory, COUNT(kValuesGeneralCategory), name);
}

static bool load_named(TsRegexClass *out, const Table *table) {
    if (!table) return false;
    load_table(out, table);
    return true;
}

static bool category(TsRegexClass *out, const char *name) {
    if (!name) return false;
    if (!strcmp(name, "Decimal_Number")) return load_named(out, &kPerlDecimal);
    const bool ascii = !strcmp(name, "ASCII");
    if (ascii || !strcmp(name, "Any")) {
        array_clear(out);
        ts_regex_class_append(out, 0, ascii ? 0x7F : 0x10FFFF);
        return true;
    }
    const bool assigned = !strcmp(name, "Assigned");
    if (!load_named(out, FIND(kGeneralCategory, assigned ? "Unassigned" : name))) return false;
    if (assigned) ts_regex_class_negate(out);
    return true;
}

static bool binary_property(TsRegexClass *out, const char *name) {
    if (!strcmp(name, "Decimal_Number")) return load_named(out, &kPerlDecimal);
    if (!strcmp(name, "White_Space")) return load_named(out, &kPerlSpace);
    return load_named(out, FIND(kPropertyBool, name));
}

static const char *query_unqualified(TsRegexClass *out, const char *name) {
    if (strcmp(name, "cf") && strcmp(name, "sc") && strcmp(name, "lc")) {
        const char *property = canonical(kPropertyNames, COUNT(kPropertyNames), name);
        if (property) return binary_property(out, property) ? NULL : property_missing;
    }
    const char *cat = category_name(name);
    if (cat) return category(out, cat) ? NULL : value_missing;
    const char *script = canonical(kValuesScript, COUNT(kValuesScript), name);
    if (script) return load_named(out, FIND(kScript, script)) ? NULL : value_missing;
    return property_missing;
}

static bool load_age(TsRegexClass *out, const char *value) {
    const Table *last = FIND(kAge, value);
    if (!last) return false;
    TsRegexClass part = ARRAY_INIT;
    array_clear(out);
    for (const Table *table = kAge; table <= last; ++table) {
        load_table(&part, table);
        ts_regex_class_union(out, &part);
    }
    ts_regex_class_free(&part);
    return true;
}

static const char *query_qualified(TsRegexClass *out, const char *name, const char *value) {
    const char *property = canonical(kPropertyNames, COUNT(kPropertyNames), name);
    if (!property) return property_missing;
    if (!strcmp(property, "General_Category")) return category(out, category_name(value)) ? NULL : value_missing;

    const Values *values = property_values(property);
    const char *canon = values ? canonical(values->names, values->count, value) : NULL;
    if (!canon) return value_missing;
    if (!strcmp(property, "Age")) return load_age(out, canon) ? NULL : value_missing;

    const Table *table;
    if (!strcmp(property, "Script")) table = FIND(kScript, canon);
    else if (!strcmp(property, "Script_Extensions")) table = FIND(kScriptExtension, canon);
    else if (!strcmp(property, "Grapheme_Cluster_Break")) table = FIND(kGraphemeClusterBreak, canon);
    else if (!strcmp(property, "Sentence_Break")) table = FIND(kSentenceBreak, canon);
    else if (!strcmp(property, "Word_Break")) table = FIND(kWordBreak, canon);
    else return property_missing;
    return load_named(out, table) ? NULL : value_missing;
}

const char *ts_regex_unicode_query(TsRegexClass *out, const char *name, size_t name_len,
                                  const char *value, size_t value_len) {
    char *name_norm = normalize(name, name_len);
    char *value_norm = value ? normalize(value, value_len) : NULL;
    const char *error = value_norm ? query_qualified(out, name_norm, value_norm) : query_unqualified(out, name_norm);
    free(value_norm);
    free(name_norm);
    return error;
}
