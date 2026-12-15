// Recovery ported from rustc_parse (MIT OR Apache-2.0).
#include "rust_parse_recovery.h"

bool rust_parse_is_conflict_marker(RustParseRecoveryLookahead lookahead, const void* parser,
                                   RustLexTokenKind long_kind, RustLexTokenKind short_kind) {
    if (long_kind == short_kind) {
        for (size_t i = 0; i < 7; ++i)
            if (lookahead(parser, i) != long_kind) return false;
        return true;
    }
    for (size_t i = 0; i < 3; ++i)
        if (lookahead(parser, i) != long_kind) return false;
    RustLexTokenKind k = lookahead(parser, 3);
    return k == short_kind || k == long_kind;
}

void rust_parse_recover_statement(RustParseRecoveryKind kind, RustParseRecoveryBump bump, void* parser,
                                  uint8_t semicolon_mode, bool break_on_block) {
    int64_t brace_depth = 0;
    int64_t bracket_depth = 0;
    bool in_block = false;
    while (true) {
        switch (kind(parser)) {
        case RUST_TOK_OpenBrace:
            ++brace_depth;
            bump(parser);
            if (break_on_block && brace_depth == 1 && bracket_depth == 0) in_block = true;
            break;
        case RUST_TOK_OpenBracket:
            ++bracket_depth;
            bump(parser);
            break;
        case RUST_TOK_CloseBrace:
            if (brace_depth == 0) return;
            --brace_depth;
            bump(parser);
            if (in_block && bracket_depth == 0 && brace_depth == 0) return;
            break;
        case RUST_TOK_CloseBracket:
            --bracket_depth;
            if (bracket_depth < 0) bracket_depth = 0;
            bump(parser);
            break;
        case RUST_TOK_Eof: return;
        case RUST_TOK_Semi:
            bump(parser);
            if (semicolon_mode == RUST_RECOVERY_BREAK && brace_depth == 0 && bracket_depth == 0) return;
            break;
        case RUST_TOK_Comma:
            if (semicolon_mode == RUST_RECOVERY_COMMA && brace_depth == 0 && bracket_depth == 0) return;
            bump(parser);
            break;
        default: bump(parser); break;
        }
    }
}

void rust_parse_block_statements(const RustParseBlockOps* ops, void* context) {
    while (!ops->eat_close_brace(context) && !ops->at_eof(context)) {
        ops->snapshot_conflict(context);
        ops->parse_statement(context);
    }
}
