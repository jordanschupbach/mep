#include "production_info.h"

static void info_free(TsProductionInfo *info) {
    for (size_t i = 0; i < strmap_len(&info->fields); ++i) {
        TsFieldLocations *locations = strmap_value_at(&info->fields, i);
        array_free(locations);
    }
    strmap_free(&info->fields);
    array_free(&info->aliases);
}

void ts_production_infos_init(TsProductionInfos *infos) {
    *infos = (TsProductionInfos){.max_length = 1};
    TsProductionInfo empty = {0};
    strmap_init(&empty.fields, sizeof(TsFieldLocations));
    array_push(&infos->entries, empty);
}

void ts_production_infos_free(TsProductionInfos *infos) {
    for (size_t i = 0; i < infos->entries.len; ++i) info_free(&infos->entries.items[i]);
    array_free(&infos->entries);
}

static void add_field(TsProductionInfo *info, StrView name, size_t index, bool inherited) {
    TsFieldLocations *locations = strmap_put(&info->fields, name, NULL);
    array_push(locations, ((TsFieldLocation){index, inherited}));
}

static bool same_locations(const TsFieldLocations *a, const TsFieldLocations *b) {
    if (!b || a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (a->items[i].index != b->items[i].index || a->items[i].inherited != b->items[i].inherited) return false;
    return true;
}

static bool same_info(const TsProductionInfo *a, const TsProductionInfo *b) {
    if (a->aliases.len != b->aliases.len || strmap_len(&a->fields) != strmap_len(&b->fields)) return false;
    for (size_t i = 0; i < a->aliases.len; ++i) {
        const TsProductionAlias x = a->aliases.items[i], y = b->aliases.items[i];
        if (x.present != y.present || (x.present && (x.named != y.named || !sv_eq(x.name, y.name)))) return false;
    }
    for (size_t i = 0; i < strmap_len(&a->fields); ++i) {
        const TsFieldLocations *x = strmap_value_at(&a->fields, i);
        const TsFieldLocations *y = strmap_get(&b->fields, strmap_key_at(&a->fields, i));
        if (!same_locations(x, y)) return false;
    }
    return true;
}

size_t ts_production_info_id(TsProductionInfos *infos, TsParseItemView item, TsReadParseStep read,
                             const TsInheritedFields *inherited) {
    TsProductionInfo candidate = {0};
    strmap_init(&candidate.fields, sizeof(TsFieldLocations));
    for (size_t i = 0; i < item.step_count; ++i) {
        const TsFlatStep step = read(item.production, i);
        if (step.has_alias) {
            array_resize(&candidate.aliases, i + 1);
            candidate.aliases.items[i] = (TsProductionAlias){step.alias, true, step.alias_named};
        }
        if (step.has_field_name) add_field(&candidate, step.field_name, i, false);
        if (step.symbol.kind == TS_RULE_NONTERMINAL) {
            const TsInheritedFields fields = inherited[step.symbol.index];
            for (size_t j = 0; j < fields.count; ++j) add_field(&candidate, fields.names[j], i, true);
        }
    }
    if (infos->max_length < item.step_count) infos->max_length = item.step_count;
    for (size_t i = 0; i < infos->entries.len; ++i) {
        if (same_info(&candidate, &infos->entries.items[i])) {
            info_free(&candidate);
            return i;
        }
    }
    const size_t id = infos->entries.len;
    array_push(&infos->entries, candidate);
    return id;
}
