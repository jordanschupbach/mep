#ifndef MEP_TS_GENERATE_RENDER_PRODUCTION_H
#define MEP_TS_GENERATE_RENDER_PRODUCTION_H

#include "production_info.h"
#include "render_symbols.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderField {
    size_t field, child;
    bool inherited;
} TsRenderField;

typedef struct TsRenderProduction {
    const TsRenderField *fields;
    size_t field_count;
    const StrView *aliases;
    size_t alias_count;
} TsRenderProduction;

void ts_render_productions(const StrView *field_names, size_t field_count,
                           const TsRenderProduction *productions, size_t count, Str *out);

typedef struct TsRenderProductionNames {
    ARRAY(StrView) fields;
    ARRAY(TsRenderAliasKey) aliases;
} TsRenderProductionNames;

// Reuses initialized arrays. Names borrow the production info and its alias text.
void ts_render_production_names(const TsProductionInfos *infos, TsRenderProductionNames *names);
void ts_render_production_names_free(TsRenderProductionNames *names);
void ts_render_production_infos(const TsProductionInfos *infos, const TsRenderProductionNames *names,
                                StrView (*alias_id)(const void *, TsRenderAliasKey), const void *context, Str *out);

#ifdef __cplusplus
}
#endif

#endif
