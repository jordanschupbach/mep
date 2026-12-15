#ifndef MEP_TS_GENERATE_PRODUCTION_INFO_H
#define MEP_TS_GENERATE_PRODUCTION_INFO_H

#include "base/map.h"
#include "parse_item.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsProductionAlias {
    StrView name;
    bool present, named;
} TsProductionAlias;

typedef struct TsFieldLocation {
    size_t index;
    bool inherited;
} TsFieldLocation;

typedef ARRAY(TsFieldLocation) TsFieldLocations;

typedef struct TsProductionInfo {
    ARRAY(TsProductionAlias) aliases;
    StrMap fields; // TsFieldLocations values.
} TsProductionInfo;

typedef struct TsProductionInfos {
    ARRAY(TsProductionInfo) entries;
    size_t max_length;
} TsProductionInfos;

typedef struct TsInheritedFields {
    const StrView *names;
    size_t count;
} TsInheritedFields;

void ts_production_infos_init(TsProductionInfos *infos);
void ts_production_infos_free(TsProductionInfos *infos);
// Alias names borrow the production. Inherited fields are indexed by nonterminal,
// with empty entries for visible variables.
size_t ts_production_info_id(TsProductionInfos *infos, TsParseItemView item, TsReadParseStep read,
                             const TsInheritedFields *inherited);

#ifdef __cplusplus
}
#endif

#endif
