#ifndef MEP_TS_GENERATE_REGEX_HIR_H
#define MEP_TS_GENERATE_REGEX_HIR_H

#include "base/str.h"
#include "regex_class.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsRegexHirKind {
    TS_HIR_EMPTY,
    TS_HIR_LITERAL,
    TS_HIR_CLASS,
    TS_HIR_LOOK,
    TS_HIR_REPETITION,
    TS_HIR_CAPTURE,
    TS_HIR_CONCAT,
    TS_HIR_ALTERNATION,
} TsRegexHirKind;

typedef struct TsRegexHir TsRegexHir;
typedef ARRAY(TsRegexHir) TsRegexHirs;

typedef struct TsRegexLength {
    bool known;
    size_t value;
} TsRegexLength;

struct TsRegexHir {
    TsRegexHirKind kind;
    Str literal;
    TsRegexClass cls;
    uint32_t min, max;
    bool has_max, greedy;
    uint32_t capture_index;
    bool has_capture_name;
    Str capture_name;
    TsRegexHirs subs;
    TsRegexLength minimum_len, maximum_len;
};

void ts_regex_hir_free(TsRegexHir *hir);
void ts_regex_hirs_free(TsRegexHirs *hirs);
void ts_regex_hirs_push(TsRegexHirs *hirs, TsRegexHir owned);
TsRegexHir ts_regex_hir_empty(void);
TsRegexHir ts_regex_hir_look(void);
TsRegexHir ts_regex_hir_literal(StrView bytes);
// These constructors take ownership of the supplied class, subtree, or array.
TsRegexHir ts_regex_hir_class(TsRegexClass cls);
TsRegexHir ts_regex_hir_repetition(uint32_t min, bool has_max, uint32_t max, bool greedy, TsRegexHir sub);
TsRegexHir ts_regex_hir_capture(uint32_t index, StrView name, TsRegexHir sub);
TsRegexHir ts_regex_hir_concat(TsRegexHirs subs);
TsRegexHir ts_regex_hir_alternation(TsRegexHirs subs);

#ifdef __cplusplus
}
#endif
#endif
