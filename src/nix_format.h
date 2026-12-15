#ifndef MEP_NIX_FORMAT_H
#define MEP_NIX_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// The formatter behind mep.format_nix. It follows nixfmt 1.3.1's syntax and
// layout rules. By default it reparses the result and checks syntax and
// comment words before returning it.
typedef struct NixFmtOptions {
    int width;
    int indent;
    bool strict;
    bool check;
    bool dump_ir;
} NixFmtOptions;

typedef struct NixFmtResult {
    bool ok;
    Str text;
    Str error;
    int error_line;  // One-based, or zero when the error has no source line.
} NixFmtResult;

NixFmtOptions nixfmt_default_options(void);

// The result owns its strings independently of source. On failure text
// contains the input unchanged. Release both strings with nixfmt_result_free.
NixFmtResult nixfmt_format(StrView source, NixFmtOptions options);
void nixfmt_result_free(NixFmtResult *result);

#ifdef __cplusplus
}
#endif
#endif
