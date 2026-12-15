#include "render_production.h"

#include "base/mem.h"
#include "base/sort.h"

typedef struct FieldMap {
    const TsRenderField *fields;
    size_t count, offset;
} FieldMap;

typedef ARRAY(FieldMap) FieldMaps;

static bool same_fields(FieldMap map, const TsRenderProduction *production) {
    if (map.count != production->field_count) return false;
    for (size_t i = 0; i < map.count; ++i) {
        const TsRenderField a = map.fields[i], b = production->fields[i];
        if (a.field != b.field || a.child != b.child || a.inherited != b.inherited) return false;
    }
    return true;
}

static void field_id(Str *out, StrView name) {
    str_append(out, SV_LIT("field_"));
    str_append(out, name);
}

static void render_field_names(const StrView *names, size_t count, Str *out) {
    str_append(out, SV_LIT("enum ts_field_identifiers {\n"));
    for (size_t i = 0; i < count; ++i) {
        str_append(out, SV_LIT("  "));
        field_id(out, names[i]);
        str_appendf(out, " = %zu,\n", i + 1);
    }
    str_append(out, SV_LIT("};\n\nstatic const char * const ts_field_names[] = {\n  [0] = NULL,\n"));
    for (size_t i = 0; i < count; ++i) {
        str_append(out, SV_LIT("  ["));
        field_id(out, names[i]);
        str_append(out, SV_LIT("] = \""));
        str_append(out, names[i]);
        str_append(out, SV_LIT("\",\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}

static void render_fields(const StrView *names, const TsRenderProduction *productions, size_t count, Str *out) {
    FieldMaps maps = ARRAY_INIT;
    size_t offset = 0;
    str_append(out, SV_LIT("static const TSMapSlice ts_field_map_slices[PRODUCTION_ID_COUNT] = {\n"));
    for (size_t i = 0; i < count; ++i) {
        const TsRenderProduction *production = &productions[i];
        if (!production->field_count) continue;
        size_t j = 0;
        while (j < maps.len && !same_fields(maps.items[j], production)) ++j;
        if (j == maps.len) {
            array_push(&maps, ((FieldMap){production->fields, production->field_count, offset}));
            offset += production->field_count;
        }
        str_appendf(out, "  [%zu] = {.index = %zu, .length = %zu},\n",
                    i, maps.items[j].offset, production->field_count);
    }
    str_append(out, SV_LIT("};\n\nstatic const TSFieldMapEntry ts_field_map_entries[] = {\n"));
    for (size_t i = 0; i < maps.len; ++i) {
        const FieldMap map = maps.items[i];
        str_appendf(out, "  [%zu] =\n", map.offset);
        for (size_t j = 0; j < map.count; ++j) {
            const TsRenderField field = map.fields[j];
            str_append(out, SV_LIT("    {"));
            field_id(out, names[field.field]);
            str_appendf(out, ", %zu", field.child);
            if (field.inherited) str_append(out, SV_LIT(", .inherited = true"));
            str_append(out, SV_LIT("},\n"));
        }
    }
    str_append(out, SV_LIT("};\n\n"));
    array_free(&maps);
}

static void render_aliases(const TsRenderProduction *productions, size_t count, Str *out) {
    str_append(out, SV_LIT("static const TSSymbol ts_alias_sequences[PRODUCTION_ID_COUNT][MAX_ALIAS_SEQUENCE_LENGTH] = {\n"));
    for (size_t i = 0; i < count; ++i) {
        if (!productions[i].alias_count) {
            if (!i) str_append(out, SV_LIT("  [0] = {0},\n"));
            continue;
        }
        str_appendf(out, "  [%zu] = {\n", i);
        for (size_t j = 0; j < productions[i].alias_count; ++j) {
            const StrView alias = productions[i].aliases[j];
            if (!alias.ptr) continue;
            str_appendf(out, "    [%zu] = ", j);
            str_append(out, alias);
            str_append(out, SV_LIT(",\n"));
        }
        str_append(out, SV_LIT("  },\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}

void ts_render_productions(const StrView *field_names, size_t field_count,
                           const TsRenderProduction *productions, size_t count, Str *out) {
    if (field_count) {
        render_field_names(field_names, field_count, out);
        render_fields(field_names, productions, count, out);
    }
    if (count) render_aliases(productions, count, out);
}

void ts_render_production_names(const TsProductionInfos *infos, TsRenderProductionNames *names) {
    array_clear(&names->fields);
    array_clear(&names->aliases);
    for (size_t i = 0; i < infos->entries.len; ++i) {
        const TsProductionInfo *info = &infos->entries.items[i];
        for (size_t j = 0; j < strmap_len(&info->fields); ++j)
            array_push(&names->fields, strmap_key_at(&info->fields, j));
        for (size_t j = 0; j < info->aliases.len; ++j) {
            const TsProductionAlias alias = info->aliases.items[j];
            if (alias.present) array_push(&names->aliases, ((TsRenderAliasKey){alias.name, alias.named}));
        }
    }
    names->fields.len = ts_render_collect_field_names(names->fields.items, names->fields.len);
}

void ts_render_production_names_free(TsRenderProductionNames *names) {
    array_free(&names->fields);
    array_free(&names->aliases);
}

static int compare_field_name(const void *left, const void *right, void *context) {
    (void)context;
    return sv_cmp(*(const StrView *)left, *(const StrView *)right);
}

void ts_render_production_infos(const TsProductionInfos *infos, const TsRenderProductionNames *names,
                                StrView (*alias_id)(const void *, TsRenderAliasKey), const void *context, Str *out) {
    Arena scratch;
    arena_init(&scratch);
    TsRenderProduction *productions = arena_calloc(&scratch, infos->entries.len, sizeof(*productions));
    for (size_t i = 0; i < infos->entries.len; ++i) {
        const TsProductionInfo *info = &infos->entries.items[i];
        const size_t count = strmap_len(&info->fields);
        size_t field_count = 0;
        for (size_t j = 0; j < count; ++j) {
            const TsFieldLocations *locations = strmap_value_at(&info->fields, j);
            field_count += locations->len;
        }
        TsRenderField *fields = arena_alloc(&scratch, xmul(field_count, sizeof(*fields)));
        size_t *order = strmap_sorted_order(&info->fields);
        size_t next_field = 0;
        for (size_t j = 0; j < count; ++j) {
            const StrView name = strmap_key_at(&info->fields, order[j]);
            const size_t id = sort_lower_bound(names->fields.items, names->fields.len, sizeof(StrView),
                                                &name, compare_field_name, NULL);
            const TsFieldLocations *locations = strmap_value_at(&info->fields, order[j]);
            for (size_t k = 0; k < locations->len; ++k) {
                const TsFieldLocation location = locations->items[k];
                fields[next_field++] = (TsRenderField){id, location.index, location.inherited};
            }
        }
        free(order);

        StrView *aliases = arena_calloc(&scratch, info->aliases.len, sizeof(*aliases));
        for (size_t j = 0; j < info->aliases.len; ++j) {
            const TsProductionAlias alias = info->aliases.items[j];
            if (alias.present) aliases[j] = alias_id(context, (TsRenderAliasKey){alias.name, alias.named});
        }
        productions[i] = (TsRenderProduction){fields, field_count, aliases, info->aliases.len};
    }
    ts_render_productions(names->fields.items, names->fields.len, productions, infos->entries.len, out);
    arena_free(&scratch);
}
