#ifndef RUST_PARSE_RECOVERY_H
#define RUST_PARSE_RECOVERY_H

#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef RustLexTokenKind (*RustParseRecoveryLookahead)(const void* parser, size_t distance);
typedef RustLexTokenKind (*RustParseRecoveryKind)(void* parser);
typedef void (*RustParseRecoveryBump)(void* parser);

enum { RUST_RECOVERY_BREAK, RUST_RECOVERY_IGNORE, RUST_RECOVERY_COMMA };

bool rust_parse_is_conflict_marker(RustParseRecoveryLookahead lookahead, const void* parser,
                                   RustLexTokenKind long_kind, RustLexTokenKind short_kind);
void rust_parse_recover_statement(RustParseRecoveryKind kind, RustParseRecoveryBump bump, void* parser,
                                  uint8_t semicolon_mode, bool break_on_block);

typedef struct {
    bool (*eat_close_brace)(void* context);
    bool (*at_eof)(void* context);
    void (*snapshot_conflict)(void* context);
    void (*parse_statement)(void* context);
} RustParseBlockOps;

void rust_parse_block_statements(const RustParseBlockOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
