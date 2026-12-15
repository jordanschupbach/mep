#include "rust_lex_validate.h"

#include "rust_lex_text.h"
#include "rust_lex_escape.h"

#include <stdio.h>

#include <string.h>

bool rust_lex_validate_number(const char* src, uint32_t start, uint32_t end, uint32_t token_end,
                              const RustLexRawToken* token, RustLexValidationSink sink, void* context) {
    bool valid = true;
    if (token->lit == RAWLIT_Int) {
        if (token->empty_int) {
            sink(context, "no valid digits found for number", start, end);
            return false;
        }
        uint8_t base = token->base;
        if (base == BASE_Binary || base == BASE_Octal) {
            const char* message = base == BASE_Binary ? "invalid digit for a base 2 literal"
                                                      : "invalid digit for a base 8 literal";
            for (uint32_t i = start + 2; i < end;) {
                size_t len;
                uint32_t c = rust_lex_decode_utf8(src, end, i, &len);
                uint32_t next = i + (uint32_t)len;
                if (c != '_' && (c < '0' || c >= (uint32_t)('0' + base))) {
                    sink(context, message, i, next);
                    valid = false;
                }
                i = next;
            }
        }
        return valid;
    }
    if (token->empty_exponent) {
        sink(context, "expected at least one digit in exponent", start, token_end);
        valid = false;
    }
    const char* message = NULL;
    switch (token->base) {
    case BASE_Binary: message = "binary float literal is not supported"; break;
    case BASE_Octal: message = "octal float literal is not supported"; break;
    case BASE_Hexadecimal: message = "hexadecimal float literal is not supported"; break;
    }
    if (message) {
        sink(context, message, start, end);
        valid = false;
    }
    return valid;
}

static bool fence_at(const char* src, uint32_t pos, uint32_t end) {
    return end - pos >= 3 && memcmp(src + pos, "---", 3) == 0;
}

bool rust_lex_validate_frontmatter(const char* src, uint32_t start, uint32_t end,
                                   const RustLexRawToken* token, RustLexValidationSink sink,
                                   void* context, uint32_t* opening) {
    uint32_t open = start;
    while (open < end && !fence_at(src, open, end)) ++open;
    if (open == end) return false;
    *opening = open;
    uint32_t open_end = open;
    while (open_end < end && src[open_end] == '-') ++open_end;
    if (token->fm_invalid_ws) {
        uint32_t line = open;
        while (line > start && src[line - 1] != '\n') --line;
        sink(context, "invalid preceding whitespace for frontmatter opening", line, open_end);
    }
    const char* newline = memchr(src + open, '\n', end - open);
    uint32_t line_end = newline ? (uint32_t)(newline - src) : end;
    if (token->fm_invalid_infostring)
        sink(context, "invalid infostring for frontmatter", open_end, line_end);

    uint32_t last_line = end;
    while (last_line > open && src[last_line - 1] != '\n') --last_line;
    if (last_line == open) last_line = line_end;
    uint32_t close = last_line;
    while (close < end && (src[close] == ' ' || src[close] == '\t')) ++close;
    if (!fence_at(src, close, end)) {
        sink(context, "unclosed frontmatter", open, end);
        return true;
    }
    if (close != last_line)
        sink(context, "invalid preceding whitespace for frontmatter close", last_line, end);
    uint32_t close_end = close;
    while (close_end < end && src[close_end] == '-') ++close_end;
    if (close_end - close != open_end - open)
        sink(context, "frontmatter close does not match the opening", open, end);
    for (uint32_t i = close_end; i < end; ++i) {
        if (src[i] != ' ' && src[i] != '\t' && src[i] != '\r') {
            sink(context, "extra characters after frontmatter close are not allowed", last_line, end);
            break;
        }
    }
    return true;
}

typedef struct {
    const char* text;
    uint32_t size;
    uint32_t content_start;
    uint32_t start;
    uint32_t end;
    RustLexMode mode;
    RustLexValidationSink sink;
    void* context;
    bool error;
} EscapeContext;

static void literal_escape_error(void* opaque, size_t lo, size_t hi, RustLexEscErr error) {
    EscapeContext* ctx = opaque;
    RustLexEscapeDiagnostic diagnostic;
    rust_lex_escape_diagnostic(ctx->text, ctx->size, ctx->mode, lo, hi, error, &diagnostic);
    ctx->error = diagnostic.message != NULL;
    if (!ctx->error) return;
    uint32_t start = ctx->content_start + (uint32_t)diagnostic.lo;
    uint32_t end = ctx->content_start + (uint32_t)diagnostic.hi;
    if (error == RUST_ESCAPE_ERR_MoreThanOneChar) {
        start = ctx->start;
        end = ctx->end;
    }
    ctx->sink(ctx->context, diagnostic.message, start, end);
}

static void raw_string_error(const char* src, size_t size, uint32_t start, uint32_t prefix,
                             uint32_t token_end, RustLexValidationSink fatal, void* context) {
    RustLexScan scan = {src, size, start + prefix};
    RustLexRawString raw = rust_lex_scan_raw_string(&scan);
    char message[128];
    switch (raw.err) {
    case RUST_LEX_RAW_INVALID_STARTER: {
        char escaped[16];
        rust_lex_escaped_char(raw.bad_char, escaped);
        snprintf(message, sizeof(message),
                 "found invalid character; only `#` is allowed in raw string delimitation: %s", escaped);
        fatal(context, message, start, token_end);
        break;
    }
    case RUST_LEX_RAW_TOO_MANY_DELIMITERS:
        snprintf(message, sizeof(message),
                 "too many `#` symbols: raw strings may be delimited by up to 255 `#` symbols, but found %u",
                 (unsigned)raw.found);
        fatal(context, message, start, token_end);
        break;
    default:
        fatal(context, "unterminated raw string", start, start);
        break;
    }
}

bool rust_lex_cook_literal(const char* src, size_t size, uint32_t start, uint32_t token_end,
                           const RustLexRawToken* token, RustLexValidationSink error,
                           RustLexValidationSink fatal, void* context, RustLexCookedLiteral* literal) {
    static const struct {
        RustLexLiteralKind kind;
        RustLexMode mode;
        uint8_t prefix;
        const char* unterminated;
    } quoted[] = {
        [RAWLIT_Char] = {RUST_LIT_Char, RUST_ESCAPE_Char, 1, "unterminated character literal"},
        [RAWLIT_Byte] = {RUST_LIT_Byte, RUST_ESCAPE_Byte, 2, "unterminated byte constant"},
        [RAWLIT_Str] = {RUST_LIT_Str, RUST_ESCAPE_Str, 1, "unterminated double quote string"},
        [RAWLIT_ByteStr] = {RUST_LIT_ByteStr, RUST_ESCAPE_ByteStr, 2, "unterminated double quote byte string"},
        [RAWLIT_CStr] = {RUST_LIT_CStr, RUST_ESCAPE_CStr, 2, "unterminated C string"},
        [RAWLIT_RawStr] = {RUST_LIT_StrRaw, RUST_ESCAPE_RawStr, 1, NULL},
        [RAWLIT_RawByteStr] = {RUST_LIT_ByteStrRaw, RUST_ESCAPE_RawByteStr, 2, NULL},
        [RAWLIT_RawCStr] = {RUST_LIT_CStrRaw, RUST_ESCAPE_RawCStr, 2, NULL},
    };

    uint32_t end = start + token->suffix_start;
    *literal = (RustLexCookedLiteral){.symbol_start = start, .symbol_end = end, .suffix_start = token_end};
    RustLexRawLiteral kind = token->lit;
    if (kind == RAWLIT_Int || kind == RAWLIT_Float) {
        literal->kind = rust_lex_validate_number(src, start, end, token_end, token, error, context)
            ? (kind == RAWLIT_Int ? RUST_LIT_Integer : RUST_LIT_Float) : RUST_LIT_Err;
    } else {
        uint32_t prefix = quoted[kind].prefix;
        uint32_t postfix = 1;
        if (quoted[kind].unterminated) {
            if (!token->terminated) {
                fatal(context, quoted[kind].unterminated, start + prefix - 1, end);
                return false;
            }
        } else {
            if (token->n_hashes < 0) {
                raw_string_error(src, size, start, prefix, token_end, fatal, context);
                return false;
            }
            literal->n_hashes = (uint8_t)token->n_hashes;
            prefix += 1 + literal->n_hashes;
            postfix += literal->n_hashes;
        }
        uint32_t content_start = start + prefix;
        uint32_t content_end = end - postfix;
        EscapeContext escape = {
            src + content_start, content_end - content_start, content_start, start, end,
            quoted[kind].mode, error, context, false,
        };
        rust_lex_check_escapes(escape.text, escape.size, escape.mode, literal_escape_error, &escape);
        literal->kind = escape.error ? RUST_LIT_Err : quoted[kind].kind;
        if (!escape.error) {
            literal->symbol_start = content_start;
            literal->symbol_end = content_end;
        }
    }
    if (end < token_end) {
        if (token_end - end == 1 && src[end] == '_')
            error(context, "underscore literal suffix is not allowed", end, token_end);
        else
            literal->suffix_start = end;
    }
    return true;
}

RustLexTokenKind rust_lex_cook_guarded(const char* src, size_t size, uint32_t start,
                                      uint32_t* end, RustLexEdition edition,
                                      RustLexValidationSink error, RustLexValidationSink fatal,
                                      void* context) {
    if (edition < RUST_EDITION_E2024) {
        *end = start + 1;
        return RUST_TOK_Pound;
    }
    RustLexScan scan = {src, size, start};
    RustLexGuardedString guarded = rust_lex_scan_guarded_string(&scan);
    if (!guarded.has_quote) {
        error(context, "reserved multi-hash token is forbidden", start, *end);
        return RUST_TOK_Literal;
    }
    *end = start + guarded.token_len;
    if (!guarded.terminated) {
        fatal(context, "unterminated double quote string", start + guarded.n_hashes, *end);
        return RUST_TOK_Eof;
    }
    error(context, "invalid string literal", start, *end);
    return RUST_TOK_Literal;
}

uint32_t rust_lex_literal_prefix_as_ident(RustLexRawLiteral literal, RustLexEdition edition) {
    if (edition >= RUST_EDITION_E2021) return 0;
    if (literal == RAWLIT_CStr) return 1;
    if (literal == RAWLIT_RawCStr) return 2;
    return 0;
}

static RustLexTokenKind substitution_kind(const char* spelling) {
    if (!spelling) return RUST_TOK_Eof;
    switch (spelling[0]) {
    case '_': return RUST_TOK_Ident;
    case '-': return RUST_TOK_Minus;
    case ',': return RUST_TOK_Comma;
    case ';': return RUST_TOK_Semi;
    case ':': return RUST_TOK_Colon;
    case '!': return RUST_TOK_Bang;
    case '?': return RUST_TOK_Question;
    case '.': return RUST_TOK_Dot;
    case '(': return RUST_TOK_OpenParen;
    case ')': return RUST_TOK_CloseParen;
    case '[': return RUST_TOK_OpenBracket;
    case ']': return RUST_TOK_CloseBracket;
    case '{': return RUST_TOK_OpenBrace;
    case '}': return RUST_TOK_CloseBrace;
    case '*': return RUST_TOK_Star;
    case '/': return RUST_TOK_Slash;
    case '&': return RUST_TOK_And;
    case '+': return RUST_TOK_Plus;
    case '<': return RUST_TOK_Lt;
    case '=': return spelling[1] == '=' ? RUST_TOK_EqEq : RUST_TOK_Eq;
    case '>': return RUST_TOK_Gt;
    default: return RUST_TOK_Eof;
    }
}

RustLexInvalidToken rust_lex_cook_invalid(const char* src, size_t size, uint32_t start, uint32_t end,
                                          RustLexRawKind kind, RustLexInvalidState* state,
                                          RustLexValidationSink error, void* context) {
    if (kind == RAWKIND_InvalidIdent) {
        size_t width;
        uint32_t c = rust_lex_decode_utf8(src, end, start, &width);
        if (width != end - start || !rust_lex_ascii_substitution(c))
            return (RustLexInvalidToken){RUST_TOK_Ident, false, true};
    }
    if (state->swallow > 0) {
        --state->swallow;
        return (RustLexInvalidToken){RUST_TOK_Eof, false, false};
    }
    size_t width;
    uint32_t c = rust_lex_decode_utf8(src, size, start, &width);
    if (c == 0xA0) {
        if (state->nbsp_is_whitespace)
            return (RustLexInvalidToken){RUST_TOK_Eof, true, false};
        state->nbsp_is_whitespace = true;
    }
    size_t repeats = 0;
    for (size_t pos = start + width; pos < size;) {
        size_t next_width;
        if (rust_lex_decode_utf8(src, size, pos, &next_width) != c) break;
        ++repeats;
        pos += next_width;
    }
    if (repeats != 0) state->swallow = repeats;
    char escaped[16];
    char message[48];
    rust_lex_escaped_char(c, escaped);
    snprintf(message, sizeof(message), "unknown start of token: %s", escaped);
    error(context, message, start, end + (uint32_t)(repeats * width));

    RustLexTokenKind substitute = substitution_kind(rust_lex_ascii_substitution(c));
    return (RustLexInvalidToken){substitute, substitute == RUST_TOK_Eof, false};
}
