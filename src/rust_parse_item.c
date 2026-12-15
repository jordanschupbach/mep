// Item sequencing ported from rustc_parse/src/parser/item.rs (MIT OR Apache-2.0).
#include "rust_parse_item.h"

static bool opens_tree(RustLexTokenKind kind) {
    return kind == RUST_TOK_OpenParen || kind == RUST_TOK_OpenBrace || kind == RUST_TOK_OpenBracket;
}

static bool ends_tree_list(RustLexTokenKind kind) {
    return kind == RUST_TOK_CloseParen || kind == RUST_TOK_CloseBrace ||
           kind == RUST_TOK_CloseBracket || kind == RUST_TOK_Eof;
}

bool rust_parse_tree_lookahead(RustParseItemTokenAt token_at, const void* parser,
                              const uint32_t* partners, uint32_t pos, uint32_t limit,
                              size_t distance, uint32_t* index, bool* delimited) {
    for (size_t k = 1; k < distance; ++k) {
        if (pos >= limit) return false;
        RustLexTokenKind kind = token_at(parser, pos);
        if (ends_tree_list(kind)) return false;
        if (opens_tree(kind)) {
            uint32_t partner = partners[pos];
            if (partner >= limit) return false;
            pos = partner + 1;
        } else {
            ++pos;
        }
    }
    if (pos >= limit) return false;
    RustLexTokenKind kind = token_at(parser, pos);
    if (ends_tree_list(kind)) return false;
    *index = pos;
    *delimited = opens_tree(kind);
    return true;
}

void rust_parse_module_items(const RustParseModuleOps* ops, void* context) {
    do {
        while (ops->skip_semicolon(context)) {
        }
    } while (ops->parse_item(context));
}

void rust_parse_associated_items(const RustParseItemListOps* ops, void* context) {
    while (!ops->eat_close_brace(context)) {
        if (ops->recover_doc_comment(context)) continue;
        if (!ops->parse_item(context)) return;
    }
}
