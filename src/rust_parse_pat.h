#ifndef RUST_PARSE_PAT_H
#define RUST_PARSE_PAT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RUST_PAT_NO_OR, RUST_PAT_ATE_OR, RUST_PAT_TRAILING_OR } RustParseOrSeparator;

typedef struct {
    RustParseOrSeparator (*separator)(void* context, bool leading);
    void* (*parse_alternative)(void* context, bool first);
    bool (*has_separator)(void* context);
    void* (*recover_colon)(void* context, void* pattern);
    void (*append)(void* context, void* pattern);
    void* (*finish)(void* context);
} RustParseOrOps;

void* rust_parse_or_pattern(const RustParseOrOps* ops, void* context, bool* trailing);

#ifdef __cplusplus
}
#endif

#endif
