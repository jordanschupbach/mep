#include "c_format_token_pool.h"

void cfmt_token_pool_init(CFmtTokenPool *pool) {
    *pool = (CFmtTokenPool){0};
    arena_init(&pool->arena);
}

bool cfmt_token_pool_lex(CFmtTokenPool *pool, StrView source, unsigned tab_width) {
    CFmtLexTokens records;
    if (!cfmt_lex(source, tab_width, &records)) return false;
    if (records.len > SIZE_MAX - pool->tokens.len) abort();
    array_reserve(&pool->tokens, pool->tokens.len + records.len);
    for (size_t i = 0; i < records.len; ++i) {
        CFmtTokenFields *token = arena_alloc(&pool->arena, sizeof *token);
        *token = cfmt_token_fields(&records.items[i]);
        array_push(&pool->tokens, token);
    }
    cfmt_lex_free(&records);
    return true;
}

void *cfmt_token_pool_at(const void *opaque, size_t index) {
    const CFmtTokenPool *pool = opaque;
    return pool->tokens.items[index];
}

void cfmt_token_pool_free(CFmtTokenPool *pool) {
    for (size_t i = 0; i < pool->tokens.len; ++i) cfmt_token_fields_free(pool->tokens.items[i]);
    array_free(&pool->tokens);
    arena_free(&pool->arena);
}
