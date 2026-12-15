#ifndef RUST_PARSE_ITEM_H
#define RUST_PARSE_ITEM_H

#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef RustLexTokenKind (*RustParseItemTokenAt)(const void* parser, uint32_t index);

bool rust_parse_tree_lookahead(RustParseItemTokenAt token_at, const void* parser,
                              const uint32_t* partners, uint32_t pos, uint32_t limit,
                              size_t distance, uint32_t* index, bool* delimited);

typedef struct {
    bool (*skip_semicolon)(void* context);
    bool (*parse_item)(void* context);
} RustParseModuleOps;

void rust_parse_module_items(const RustParseModuleOps* ops, void* context);

typedef struct {
    bool (*eat_close_brace)(void* context);
    bool (*recover_doc_comment)(void* context);
    bool (*parse_item)(void* context);
} RustParseItemListOps;

void rust_parse_associated_items(const RustParseItemListOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
