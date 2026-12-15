#include "render_symbol_maps.h"

#include "base/map.h"
#include "base/sort.h"

static int order_alias(const void *a, const void *b, void *context) {
    (void)context;
    const TsRenderAliasEntry *left = a, *right = b;
    if (left->nonterminal < right->nonterminal) return -1;
    if (left->nonterminal > right->nonterminal) return 1;
    return sv_cmp(left->alias, right->alias);
}

static void symbol_line(Str *out, StrView indentation, StrView symbol) {
    str_append(out, indentation);
    str_append(out, symbol);
    str_append(out, SV_LIT(",\n"));
}

void ts_render_alias_map(TsRenderAliasEntry *entries, size_t count, Str *out) {
    sort_stable(entries, count, sizeof(*entries), order_alias, NULL);
    str_append(out, SV_LIT("static const uint16_t ts_non_terminal_alias_map[] = {\n"));
    for (size_t start = 0; start < count;) {
        const TsRenderAliasEntry first = entries[start];
        size_t end = start + 1, unique = 1;
        for (; end < count && entries[end].nonterminal == first.nonterminal; ++end)
            if (!sv_eq(entries[end - 1].alias, entries[end].alias)) ++unique;
        str_append(out, SV_LIT("  "));
        str_append(out, first.symbol);
        str_appendf(out, ", %zu,\n", unique + 1);
        symbol_line(out, SV_LIT("    "), first.canonical);
        for (size_t i = start; i < end; ++i)
            if (i == start || !sv_eq(entries[i - 1].alias, entries[i].alias))
                symbol_line(out, SV_LIT("    "), entries[i].alias);
        start = end;
    }
    str_append(out, SV_LIT("  0,\n};\n\n"));
}

void ts_render_primary_states(const size_t *cores, size_t count, Str *out) {
    IntMap first;
    intmap_init(&first, sizeof(size_t));
    str_append(out, SV_LIT("static const TSStateId ts_primary_state_ids[STATE_COUNT] = {\n"));
    for (size_t i = 0; i < count; ++i) {
        bool added;
        size_t *primary = intmap_put(&first, cores[i], &added);
        if (added) *primary = i;
        str_appendf(out, "  [%zu] = %zu,\n", i, *primary);
    }
    str_append(out, SV_LIT("};\n\n"));
    intmap_free(&first);
}

static int order_text(const void *a, const void *b, void *context) {
    (void)context;
    return sv_cmp(*(const StrView *)a, *(const StrView *)b);
}

static void unique_subtypes(TsRenderSupertype *row) {
    sort_stable(row->subtypes, row->count, sizeof(*row->subtypes), order_text, NULL);
    size_t unique = 0;
    for (size_t i = 0; i < row->count; ++i)
        if (!unique || !sv_eq(row->subtypes[unique - 1], row->subtypes[i]))
            row->subtypes[unique++] = row->subtypes[i];
    row->count = unique;
}

void ts_render_supertypes(TsRenderSupertype *rows, size_t count, Str *out) {
    str_append(out, SV_LIT("static const TSSymbol ts_supertype_symbols[SUPERTYPE_COUNT] = {\n"));
    for (size_t i = 0; i < count; ++i) symbol_line(out, SV_LIT("  "), rows[i].symbol);
    str_append(out, SV_LIT("};\n\nstatic const TSMapSlice ts_supertype_map_slices[] = {\n"));
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        unique_subtypes(&rows[i]);
        str_append(out, SV_LIT("  ["));
        str_append(out, rows[i].symbol);
        str_appendf(out, "] = {.index = %zu, .length = %zu},\n", offset, rows[i].count);
        offset += rows[i].count;
    }
    str_append(out, SV_LIT("};\n\nstatic const TSSymbol ts_supertype_map_entries[] = {\n"));
    offset = 0;
    for (size_t i = 0; i < count; ++i) {
        str_appendf(out, "  [%zu] =\n", offset);
        for (size_t j = 0; j < rows[i].count; ++j) symbol_line(out, SV_LIT("    "), rows[i].subtypes[j]);
        offset += rows[i].count;
    }
    str_append(out, SV_LIT("};\n\n"));
}
