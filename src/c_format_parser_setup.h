#ifndef MEP_C_FORMAT_PARSER_SETUP_H
#define MEP_C_FORMAT_PARSER_SETUP_H

#include "c_format_style.h"
#include "c_format_token_pool.h"
#include "c_format_unwrapped.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*CFmtUnwrappedRun)(void *context, const CFmtUnwrappedLines *lines, size_t predicted);

void cfmt_parse_pool(const CFmtTokenPool *pool, const CFmtStyle *style, void *context, CFmtUnwrappedRun run);

#ifdef __cplusplus
}
#endif

#endif
