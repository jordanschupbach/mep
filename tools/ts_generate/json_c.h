#ifndef MEP_TS_GENERATE_JSON_C_H
#define MEP_TS_GENERATE_JSON_C_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsJsonKind {
    TS_JSON_NULL, TS_JSON_BOOL, TS_JSON_NUMBER, TS_JSON_STRING, TS_JSON_ARRAY, TS_JSON_OBJECT,
} TsJsonKind;

typedef struct TsJson TsJson;
typedef struct TsJsonMember TsJsonMember;

struct TsJson {
    TsJsonKind kind;
    bool boolean;
    Str number;  // The original decimal literal, with no floating-point round trip.
    Str string;
    ARRAY(TsJson) array;
    ARRAY(TsJsonMember) object;  // In insertion order.
};

struct TsJsonMember {
    Str key;
    TsJson value;
};

#define TS_JSON_INIT {0}

void ts_json_free(TsJson *value);
const TsJson *ts_json_get(const TsJson *object, StrView key);
TsJson *ts_json_array_push(TsJson *array);
// Appends even if the key is already present.
TsJson *ts_json_object_append(TsJson *object, StrView key);
// Replaces out on success. Error, if any, includes the byte position.
bool ts_json_parse(StrView input, TsJson *out, Str *error);
// Appends the two-space-indented representation, without a final newline.
void ts_json_pretty(Str *out, const TsJson *value);

#ifdef __cplusplus
}
#endif
#endif
