#ifndef MEP_C_FORMAT_DIRECTIVES_H
#define MEP_C_FORMAT_DIRECTIVES_H

#include "c_format_blocks.h"
#include "c_format_branches.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtDirectiveParser {
    const CFmtBlockParser *blocks;
    CFmtBranches *branches;
} CFmtDirectiveParser;

// The synthetic EOF token lives for the duration of this call.
void cfmt_parse_directive(const CFmtDirectiveParser *parser);

#ifdef __cplusplus
}
#endif

#endif
