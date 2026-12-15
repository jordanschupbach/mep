#ifndef MEP_C_FORMAT_TOKEN_POOL_H
#define MEP_C_FORMAT_TOKEN_POOL_H

#include "base/mem.h"
#include "c_format_token_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtTokenPool {
    Arena arena;
    ARRAY(CFmtTokenFields *) tokens;
} CFmtTokenPool;

void cfmt_token_pool_init(CFmtTokenPool *pool);
bool cfmt_token_pool_lex(CFmtTokenPool *pool, StrView source, unsigned tab_width);
void *cfmt_token_pool_at(const void *pool, size_t index);
void cfmt_token_pool_free(CFmtTokenPool *pool);

#ifdef __cplusplus
}
#endif

#endif
