#ifndef MEP_C_FORMAT_REPLACEMENTS_H
#define MEP_C_FORMAT_REPLACEMENTS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtReplacement {
    size_t offset, length;
    Str text;
} CFmtReplacement;

typedef ARRAY(CFmtReplacement) CFmtReplacements;
typedef struct CFmtReplacementView {
    size_t offset, length;
    StrView text;
} CFmtReplacementView;

bool cfmt_input_uses_crlf(StrView source);
// Takes one run in increasing source order. Earlier runs retain priority
// over equivalent edits. False reports a conflict and the batch must be discarded.
bool cfmt_replacements_merge(CFmtReplacements *merged, const CFmtReplacementView *run, size_t count);
Str cfmt_replacements_apply(const CFmtReplacements *merged, StrView source);
void cfmt_replacements_free(CFmtReplacements *merged);

#ifdef __cplusplus
}
#endif
#endif
