// Token cooking ported from rustc_parse (MIT OR Apache-2.0).
#include "rust_lex_cook.h"

static void name_token(const char* src, RustLexCookedToken* token, RustLexTokenKind kind,
                       uint32_t symbol, uint32_t keyword) {
    token->kind = kind;
    token->symbol_start = symbol;
    token->symbol_end = token->hi;
    token->keyword = rust_lex_kw_lookup(src + keyword, token->hi - keyword);
}

bool rust_lex_cook_next(RustLexCooker* cooker, const RustLexCookSinks* sinks, void* context,
                        RustLexCookedToken* result) {
    RustLexScan* scan = &cooker->scan;
    const char* src = scan->data;
    bool whitespace = false;
    for (;;) {
        uint32_t start = (uint32_t)scan->pos;
        RustLexRawToken raw = rust_lex_scan_advance(scan, &cooker->frontmatter_allowed);
        uint32_t end = start + raw.len;
        RustLexCookedToken token = {.lo = start, .hi = end, .literal = RUST_LIT_Err, .suffix_start = end};

        switch (raw.kind) {
        case RAWKIND_LineComment:
        case RAWKIND_BlockComment: {
            bool block = raw.kind == RAWKIND_BlockComment;
            uint32_t hi = end;
            if (!block && hi > start && src[hi - 1] == '\r') --hi;
            sinks->comment(context, start, hi, raw.doc, block);
            if (!raw.terminated) {
                sinks->fatal(context, raw.doc != RAW_DOC_NONE ? "unterminated block doc-comment"
                                                              : "unterminated block comment", start, end);
                return false;
            }
            if (raw.doc == RAW_DOC_NONE) {
                whitespace = true;
                continue;
            }
            token.kind = RUST_TOK_DocComment;
            token.doc = raw.doc;
            token.block = block;
            token.hi = hi;
            token.symbol_start = start + 3;
            token.symbol_end = block ? hi - 2 : hi;
            for (uint32_t i = token.symbol_start; i < token.symbol_end; ++i) {
                if (src[i] == '\r' && !(block && i + 1 < token.symbol_end && src[i + 1] == '\n'))
                    sinks->error(context, block ? "bare CR not allowed in block doc-comment"
                                                : "bare CR not allowed in doc-comment", i, i + 1);
            }
            break;
        }
        case RAWKIND_Frontmatter: {
            uint32_t opening;
            if (rust_lex_validate_frontmatter(src, start, end, &raw, sinks->error, context, &opening))
                sinks->frontmatter(context, opening, end);
            whitespace = true;
            continue;
        }
        case RAWKIND_Whitespace:
            whitespace = true;
            continue;
        case RAWKIND_Ident:
        case RAWKIND_UnknownPrefix:
        case RAWKIND_UnknownPrefixLifetime:
            if (raw.kind != RAWKIND_Ident && cooker->edition >= RUST_EDITION_E2021)
                sinks->name_error(context, "prefix `", start, end, "` is unknown", start, end, false);
            if (raw.kind == RAWKIND_UnknownPrefixLifetime)
                name_token(src, &token, RUST_TOK_Lifetime, start, start + 1);
            else
                name_token(src, &token, RUST_TOK_Ident, start, start);
            break;
        case RAWKIND_RawIdent:
            name_token(src, &token, RUST_TOK_Ident, start + 2, start + 2);
            token.raw = true;
            if (rust_lex_kw_is_special(token.keyword) || rust_lex_kw_is_path_segment_keyword(token.keyword))
                sinks->name_error(context, "`", start + 2, end, "` cannot be a raw identifier", start, end, false);
            break;
        case RAWKIND_InvalidIdent:
        case RAWKIND_Unknown: {
            RustLexInvalidToken invalid = rust_lex_cook_invalid(src, scan->size, start, end, raw.kind,
                                                               &cooker->invalid, sinks->error, context);
            if (invalid.emoji_identifier) {
                token.kind = RUST_TOK_Ident;
                token.symbol_start = start;
                token.symbol_end = end;
                sinks->name_error(context, "identifiers cannot contain emoji: `", start, end, "`", start, end, true);
                break;
            }
            if (invalid.kind == RUST_TOK_Eof) {
                whitespace |= invalid.whitespace;
                continue;
            }
            token.kind = invalid.kind;
            if (invalid.kind == RUST_TOK_Ident) {
                token.keyword = RUST_KW_Underscore;
                token.underscore_symbol = true;
            }
            break;
        }
        case RAWKIND_GuardedStrPrefix:
            token.kind = rust_lex_cook_guarded(src, scan->size, start, &end, cooker->edition,
                                               sinks->error, sinks->fatal, context);
            scan->pos = end;
            cooker->frontmatter_allowed = false;
            if (token.kind == RUST_TOK_Eof) return false;
            token.hi = end;
            token.suffix_start = end;
            if (token.kind == RUST_TOK_Literal) {
                token.symbol_start = start;
                token.symbol_end = end;
            }
            break;
        case RAWKIND_Literal: {
            uint32_t prefix = rust_lex_literal_prefix_as_ident(raw.lit, cooker->edition);
            if (prefix != 0) {
                token.hi = start + prefix;
                token.suffix_start = token.hi;
                scan->pos = token.hi;
                cooker->frontmatter_allowed = false;
                name_token(src, &token, RUST_TOK_Ident, start, start);
                break;
            }
            RustLexCookedLiteral literal;
            if (!rust_lex_cook_literal(src, scan->size, start, end, &raw,
                                       sinks->error, sinks->fatal, context, &literal)) return false;
            token.kind = RUST_TOK_Literal;
            token.literal = literal.kind;
            token.hashes = literal.n_hashes;
            token.symbol_start = literal.symbol_start;
            token.symbol_end = literal.symbol_end;
            token.suffix_start = literal.suffix_start;
            break;
        }
        case RAWKIND_Lifetime:
            name_token(src, &token, RUST_TOK_Lifetime, start, start + 1);
            if (raw.starts_with_number)
                sinks->late(context, "lifetimes cannot start with a number", start, end);
            break;
        case RAWKIND_RawLifetime:
            if (cooker->edition >= RUST_EDITION_E2021) {
                if (rust_lex_scan_first(scan) == '\'')
                    sinks->error(context, "character literal may only contain one codepoint", start, end + 1);
                name_token(src, &token, RUST_TOK_Lifetime, start + 3, start + 3);
                if (rust_lex_kw_is_special(token.keyword) || rust_lex_kw_is_path_segment_keyword(token.keyword))
                    sinks->name_error(context, "`", start + 3, end, "` cannot be a raw lifetime", start, end, false);
                token.raw = true;
                token.intern_lifetime = true;
            } else {
                token.hi = start + 2;
                token.suffix_start = token.hi;
                scan->pos = token.hi;
                cooker->frontmatter_allowed = false;
                name_token(src, &token, RUST_TOK_Lifetime, start, start + 1);
            }
            break;
        default:
            token.kind = rust_lex_scan_token_kind(raw.kind);
            break;
        }
        token.whitespace = whitespace;
        *result = token;
        return true;
    }
}
