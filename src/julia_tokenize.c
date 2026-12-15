// Julia tokenizer from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).

#include "julia_tokenize.h"

#include <uchar.h>

#include "base/thread.h"
#include "julia_literals.h"
#include "julia_parse_kinds.h"
#include "julia_unicode.h"

typedef JuliaKind Kind;
typedef JuliaRawToken RawToken;
typedef JuliaStringState StringState;
typedef uint32_t JChar;
typedef bool (*CharPredicate)(JChar);

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
};

static JChar peekchar(const JuliaLexer *lexer) { return lexer->chars[1]; }
static JChar dpeekchar2(const JuliaLexer *lexer) { return lexer->chars[2]; }
static JChar peekchar3(const JuliaLexer *lexer) { return lexer->chars[3]; }
static int64_t position(const JuliaLexer *lexer) { return lexer->charspos[0]; }
static int64_t startpos(const JuliaLexer *lexer) { return lexer->token_startpos; }
static void start_token(JuliaLexer *lexer) { lexer->token_startpos = lexer->charspos[0]; }
static bool is_digit(JChar c) { return c >= julia_char('0') && c <= julia_char('9'); }
static bool digit_or_identifier(JChar c) { return is_digit(c) || julia_char_identifier_start(c); }

static bool is_exp_start(JChar p, JChar pp) {
    return (p == julia_char('e') || p == julia_char('E') || p == julia_char('f')) &&
           (is_digit(pp) || pp == julia_char('+') || pp == julia_char('-') || pp == julia_char(0x2212));
}

typedef struct OperatorEntry {
    uint32_t codepoint;
    Kind kind;
} OperatorEntry;

// Each kind contributes at most one starter, plus three aliases.
static OperatorEntry operators[JL_END_OPS - JL_BEGIN_OPS + 4];
static size_t operator_count;
static Once operator_once = ONCE_INIT;

static bool kind_in(Kind kind, Kind first, Kind last) { return kind >= first && kind <= last; }
static bool is_operator(Kind kind) { return kind_in(kind, JL_BEGIN_OPS, JL_END_OPS); }
static bool is_prec_assignment(Kind kind) { return kind_in(kind, JL_BEGIN_ASSIGNMENTS, JL_END_ASSIGNMENTS); }
static bool is_literal(Kind kind) { return kind_in(kind, JL_BEGIN_LITERAL, JL_END_LITERAL); }
static bool is_contextual_keyword(Kind kind) {
    return kind_in(kind, JL_BEGIN_CONTEXTUAL_KEYWORDS, JL_END_CONTEXTUAL_KEYWORDS);
}
static bool is_word_operator(Kind kind) { return kind == JL_in || kind == JL_isa || kind == JL_where; }

static void add_operator(uint32_t cp, Kind kind) {
    for (size_t i = 0; i < operator_count; ++i) {
        if (operators[i].codepoint != cp) continue;
        if (kind != JL_error) operators[i].kind = kind;
        return;
    }
    operators[operator_count++] = (OperatorEntry){cp, kind};
}

static int compare_operators(const void *a, const void *b) {
    uint32_t x = ((const OperatorEntry *)a)->codepoint, y = ((const OperatorEntry *)b)->codepoint;
    return (x > y) - (x < y);
}

static void init_operators(void) {
    for (Kind kind = JL_BEGIN_OPS; kind <= JL_END_OPS; ++kind) {
        switch (kind) {
        case JL_ErrorInvalidOperator: case JL_ErrorDoubleStar: case JL_ELLIPSIS: case JL_DOT:
        case JL_where: case JL_isa: case JL_in: case JL_DOT_PRIME:
            continue;
        default:
            break;
        }
        StrView name = sv_from_cstr(julia_kind_name(kind));
        size_t length;
        JChar c = julia_read_char_str(name, 0, &length);
        add_operator(julia_char_codepoint(c), length == name.len && c >= 0x80000000u ? kind : JL_error);
    }
    add_operator(0x2212, JL_MINUS);
    add_operator(0x00b7, JL_MIDDLE_DOT);
    add_operator(0x0387, JL_MIDDLE_DOT);
    qsort(operators, operator_count, sizeof(*operators), compare_operators);
}

static const OperatorEntry *lookup_operator(JChar c) {
    if (!julia_char_valid(c)) return NULL;
    once_run(&operator_once, init_operators);
    OperatorEntry key = {.codepoint = julia_char_codepoint(c)};
    return bsearch(&key, operators, operator_count, sizeof(*operators), compare_operators);
}

static Kind unicode_operator(JChar c) {
    const OperatorEntry *entry = lookup_operator(c);
    return entry ? entry->kind : JL_error;
}

static bool is_operator_start_char(JChar c) { return lookup_operator(c) != NULL; }

static bool is_dottable_operator_start_char(JChar c) {
    return c != julia_char('?') && c != julia_char('$') && c != julia_char(':') &&
           c != julia_char('\'') && is_operator_start_char(c);
}

static bool isopsuffix(JChar c) {
    if (!julia_char_valid(c)) return false;
    uint32_t cp = julia_char_codepoint(c);
    if (cp < 0xa1u || cp > 0x10ffffu) return false;
    int category = julia_char_category(c);
    if (category == CAT_MN || category == CAT_MC || category == CAT_ME) return true;
    static const char32_t suffixes[] =
        U"²³¹ʰʲʳʷʸˡˢˣᴬᴮᴰᴱᴳᴴᴵᴶᴷᴸᴹᴺᴼᴾᴿᵀᵁᵂᵃᵇᵈᵉᵍᵏᵐᵒᵖᵗᵘᵛᵝᵞᵟᵠᵡᵢᵣᵤᵥᵦᵧᵨᵩᵪᶜᶠᶥᶦᶫᶰᶸᶻᶿ′″‴‵‶‷⁗⁰ⁱ⁴⁵⁶⁷⁸⁹⁺⁻⁼⁽⁾ⁿ₀₁₂₃₄₅₆₇₈₉₊₋₌₍₎ₐₑₒₓₕₖₗₘₙₚₛₜⱼⱽꜛꜜꜝ";
    for (size_t i = 0; suffixes[i]; ++i)
        if (suffixes[i] == cp) return true;
    return false;
}

static bool optakessuffix(Kind kind) {
    if (!is_operator(kind) || is_prec_assignment(kind) || kind_in(kind, JL_NOT, JL_FOURTH_ROOT)) return false;
    switch (kind) {
    case JL_ELLIPSIS: case JL_QUESTION: case JL_LT_COLON: case JL_GT_COLON:
    case JL_AMPER_AMPER: case JL_BAR_BAR: case JL_in: case JL_isa: case JL_COLON_EQ_ALIAS: case JL_DOUBLE_COLON_EQ_ALIAS:
    case JL_COLON: case JL_DOT_DOT: case JL_DOLLAR: case JL_DOUBLE_COLON: case JL_where: case JL_DOT:
    case JL_BANG: case JL_DOT_PRIME: case JL_MINUS_GT:
        return false;
    default:
        return true;
    }
}

static JChar io_readchar(JuliaLexer *lexer);
static JChar readchar(JuliaLexer *lexer);
static bool accept(JuliaLexer *lexer, JChar f);
static bool accept_str(JuliaLexer *lexer, const char32_t *set);
static bool accept_f(JuliaLexer *lexer, CharPredicate f);
static bool accept_batch(JuliaLexer *lexer, CharPredicate f);
static RawToken emit_with_suffix(JuliaLexer *lexer, Kind kind, bool maybe_op);
static RawToken next_token_for_char(JuliaLexer *lexer, JChar c);
static RawToken lex_string_chunk(JuliaLexer *lexer);
static RawToken lex_whitespace(JuliaLexer *lexer, JChar c);
static RawToken lex_comment(JuliaLexer *lexer);
static RawToken lex_greater(JuliaLexer *lexer);
static RawToken lex_less(JuliaLexer *lexer);
static RawToken lex_equal(JuliaLexer *lexer);
static RawToken lex_colon(JuliaLexer *lexer);
static RawToken lex_exclaim(JuliaLexer *lexer);
static RawToken lex_percent(JuliaLexer *lexer);
static RawToken lex_bar(JuliaLexer *lexer);
static RawToken lex_plus(JuliaLexer *lexer);
static RawToken lex_minus(JuliaLexer *lexer);
static RawToken lex_star(JuliaLexer *lexer);
static RawToken lex_circumflex(JuliaLexer *lexer);
static RawToken lex_division(JuliaLexer *lexer);
static RawToken lex_dollar(JuliaLexer *lexer);
static RawToken lex_xor(JuliaLexer *lexer);
static bool accept_number(JuliaLexer *lexer, CharPredicate f);
static RawToken lex_digit(JuliaLexer *lexer, Kind kind);
static RawToken lex_prime(JuliaLexer *lexer);
static RawToken lex_amper(JuliaLexer *lexer);
static RawToken lex_quote(JuliaLexer *lexer);
static bool string_terminates(JuliaLexer *lexer, JChar delim, bool triplestr);
static RawToken lex_forwardslash(JuliaLexer *lexer);
static RawToken lex_backslash(JuliaLexer *lexer);
static RawToken lex_dot(JuliaLexer *lexer);
static RawToken lex_backtick(JuliaLexer *lexer);
static RawToken lex_identifier(JuliaLexer *lexer, JChar c);

static bool ishex(JChar c) {
    return is_digit(c) || (julia_char('a') <= c && c <= julia_char('f')) || (julia_char('A') <= c && c <= julia_char('F'));
}
static bool isbinary(JChar c) { return c == julia_char('0') || c == julia_char('1'); }
static bool isoctal(JChar c) { return julia_char('0') <= c && c <= julia_char('7'); }
static bool iswhitespace(JChar c) { return (julia_char_valid(c) && julia_char_space(c)) || c == julia_char(0xfeff); }

//------------------------------------------------------------------------------
// Lexer

void julia_lexer_init(JuliaLexer *lexer, StrView text, size_t start) {
    *lexer = (JuliaLexer){.text = text, .io_pos = start, .last_token = JL_error};
    lexer->chars[0] = julia_char(' ');
    lexer->charspos[0] = (int64_t)start;
    for (int k = 1; k < 4; ++k) {
        lexer->chars[k] = io_readchar(lexer);
        lexer->charspos[k] = (int64_t)lexer->io_pos;
    }
    lexer->token_startpos = (int64_t)lexer->io_pos;
}

void julia_lexer_free(JuliaLexer *lexer) { array_free(&lexer->string_states); }

static JChar io_readchar(JuliaLexer *lexer) {
    if (lexer->io_pos >= lexer->text.len) return UINT32_MAX;
    size_t len = 0;
    JChar c = julia_read_char_io(lexer->text, lexer->io_pos, &len);
    lexer->io_pos += len;
    return c;
}

static JChar readchar(JuliaLexer *lexer) {
    JChar c = io_readchar(lexer);
    lexer->chars[0] = lexer->chars[1];
    lexer->chars[1] = lexer->chars[2];
    lexer->chars[2] = lexer->chars[3];
    lexer->chars[3] = c;
    lexer->charspos[0] = lexer->charspos[1];
    lexer->charspos[1] = lexer->charspos[2];
    lexer->charspos[2] = lexer->charspos[3];
    lexer->charspos[3] = (int64_t)lexer->io_pos;
    return lexer->chars[0];
}

static bool accept(JuliaLexer *lexer, JChar f) {
    bool ok = peekchar(lexer) == f;
    if (ok) readchar(lexer);
    return ok;
}

static bool accept_str(JuliaLexer *lexer, const char32_t *set) {
    JChar c = peekchar(lexer);
    for (; *set; ++set) {
        if (julia_char(*set) == c) {
            readchar(lexer);
            return true;
        }
    }
    return false;
}

static bool accept_f(JuliaLexer *lexer, CharPredicate f) {
    if (!f(peekchar(lexer))) return false;
    readchar(lexer);
    return true;
}

static bool accept_batch(JuliaLexer *lexer, CharPredicate f) {
    bool ok = false;
    while (accept_f(lexer, f)) ok = true;
    return ok;
}

static RawToken emit_with_suffix(JuliaLexer *lexer, Kind kind, bool maybe_op) {
    bool suffix = false;
    if (optakessuffix(kind) && maybe_op) {
        while (isopsuffix(peekchar(lexer))) {
            readchar(lexer);
            suffix = true;
        }
    }
    RawToken tok = {kind, startpos(lexer), position(lexer) - 1, lexer->dotop, suffix};
    lexer->dotop = false;
    lexer->last_token = kind;
    return tok;
}

static RawToken emit(JuliaLexer *lexer, Kind kind) {
    return emit_with_suffix(lexer, kind, true);
}

RawToken julia_lexer_next(JuliaLexer *lexer, bool start) {
    if (start) start_token(lexer);
    if (lexer->string_states.len) return lex_string_chunk(lexer);
    return next_token_for_char(lexer, readchar(lexer));
}

static RawToken next_token_for_char(JuliaLexer *lexer, JChar c) {
    if (c == UINT32_MAX) return emit(lexer, JL_EndMarker);
    if (iswhitespace(c)) return lex_whitespace(lexer, c);
    if (c == julia_char('[')) return emit(lexer, JL_LBRACKET);
    if (c == julia_char(']')) return emit(lexer, JL_RBRACKET);
    if (c == julia_char('{')) return emit(lexer, JL_LBRACE);
    if (c == julia_char(';')) return emit(lexer, JL_SEMICOLON);
    if (c == julia_char('}')) return emit(lexer, JL_RBRACE);
    if (c == julia_char('(')) return emit(lexer, JL_LPAREN);
    if (c == julia_char(')')) return emit(lexer, JL_RPAREN);
    if (c == julia_char(',')) return emit(lexer, JL_COMMA);
    if (c == julia_char('*')) return lex_star(lexer);
    if (c == julia_char('^')) return lex_circumflex(lexer);
    if (c == julia_char('@')) return emit(lexer, JL_AT);
    if (c == julia_char('?')) return emit(lexer, JL_QUESTION);
    if (c == julia_char('$')) return lex_dollar(lexer);
    if (c == julia_char(0x22bb)) return lex_xor(lexer);  // ⊻
    if (c == julia_char('~')) return emit(lexer, JL_TILDE);
    if (c == julia_char('#')) return lex_comment(lexer);
    if (c == julia_char('=')) return lex_equal(lexer);
    if (c == julia_char('!')) return lex_exclaim(lexer);
    if (c == julia_char('>')) return lex_greater(lexer);
    if (c == julia_char('<')) return lex_less(lexer);
    if (c == julia_char(':')) return lex_colon(lexer);
    if (c == julia_char('|')) return lex_bar(lexer);
    if (c == julia_char('&')) return lex_amper(lexer);
    if (c == julia_char('\'')) return lex_prime(lexer);
    if (c == julia_char(0xf7)) return lex_division(lexer);  // ÷
    if (c == julia_char('"')) return lex_quote(lexer);
    if (c == julia_char('%')) return lex_percent(lexer);
    if (c == julia_char('/')) return lex_forwardslash(lexer);
    if (c == julia_char('\\')) return lex_backslash(lexer);
    if (c == julia_char('.')) return lex_dot(lexer);
    if (c == julia_char('+')) return lex_plus(lexer);
    if (c == julia_char('-')) return lex_minus(lexer);
    if (c == julia_char(0x2212)) return emit(lexer, accept(lexer, julia_char('=')) ? JL_MINUS_EQ : JL_MINUS);  // − \minus
    if (c == julia_char('`')) return lex_backtick(lexer);
    if (julia_char_identifier_start(c)) return lex_identifier(lexer, c);
    if (is_digit(c)) return lex_digit(lexer, JL_Integer);
    Kind k = unicode_operator(c);
    if (k != JL_error) return emit(lexer, k);
    return emit(lexer, !julia_char_valid(c)              ? JL_ErrorInvalidUTF8
                : julia_char_invisible(c) ? JL_ErrorInvisibleChar
                                       : JL_ErrorUnknownCharacter);
}

typedef struct Bidi { int embedding, isolate; } Bidi;
static Bidi update_bidi_state(Bidi s, JChar c) {
    if (c == julia_char('\n')) {
        s.embedding = 0;
        s.isolate = 0;
    } else if (c == julia_char(0x202A) || c == julia_char(0x202B) || c == julia_char(0x202D) || c == julia_char(0x202E)) {
        s.embedding += 1;
    } else if (c == julia_char(0x202C)) {
        s.embedding -= 1;
    } else if (c == julia_char(0x2066) || c == julia_char(0x2067) || c == julia_char(0x2068)) {
        s.isolate += 1;
    } else if (c == julia_char(0x2069)) {
        s.isolate -= 1;
    }
    return s;
}

static RawToken lex_string_chunk(JuliaLexer *lexer) {
    StringState state = lexer->string_states.items[lexer->string_states.len - 1];
    if (state.paren_depth > 0) {
        JChar c = readchar(lexer);
        if (c == julia_char('(')) {
            lexer->string_states.items[lexer->string_states.len - 1].paren_depth = state.paren_depth + 1;
            return emit(lexer, JL_LPAREN);
        } else if (c == julia_char(')')) {
            lexer->string_states.items[lexer->string_states.len - 1].paren_depth = state.paren_depth - 1;
            return emit(lexer, JL_RPAREN);
        } else {
            return next_token_for_char(lexer, c);
        }
    }
    JChar pc = peekchar(lexer);
    if (lexer->last_token == JL_DOLLAR) {
        pc = peekchar(lexer);
        if (pc == julia_char('(')) {
            readchar(lexer);
            lexer->string_states.items[lexer->string_states.len - 1].paren_depth = state.paren_depth + 1;
            return emit(lexer, JL_LPAREN);
        } else if (julia_char_identifier_start(pc)) {
            return lex_identifier(lexer, readchar(lexer));
        }
        // else: syntax error, fall through to reading string characters
    } else if (lexer->last_token == JL_Identifier &&
               !(pc == UINT32_MAX || is_operator_start_char(pc) || julia_char_never_identifier(pc))) {
        readchar(lexer);
        return emit(lexer, JL_ErrorInvalidInterpolationTerminator);
    }
    if (pc == UINT32_MAX) {
        return emit(lexer, JL_EndMarker);
    } else if (!state.raw && pc == julia_char('$')) {
        readchar(lexer);
        return emit(lexer, JL_DOLLAR);
    } else if (!state.raw && pc == julia_char('\\') && (dpeekchar2(lexer) == julia_char('\r') || dpeekchar2(lexer) == julia_char('\n'))) {
        JChar pc2 = dpeekchar2(lexer);
        readchar(lexer);
        readchar(lexer);
        if (pc2 == julia_char('\r') && peekchar(lexer) == julia_char('\n')) readchar(lexer);
        while (true) {
            pc = peekchar(lexer);
            if (!(pc == julia_char(' ') || pc == julia_char('\t'))) break;
            readchar(lexer);
        }
        return emit(lexer, JL_Whitespace);
    } else if (pc == state.delim && string_terminates(lexer, state.delim, state.triplestr)) {
        if (state.delim == julia_char('\'') && lexer->last_token == JL_PRIME && dpeekchar2(lexer) == julia_char('\'')) {
            readchar(lexer);
            return emit(lexer, JL_Char);
        }
        --lexer->string_states.len;
        readchar(lexer);
        if (state.triplestr) {
            readchar(lexer);
            readchar(lexer);
            return emit(lexer, state.delim == julia_char('"') ? JL_TRIPLE_QUOTE : JL_TRIPLE_BACKTICK);
        } else {
            return emit_with_suffix(lexer, state.delim == julia_char('"') ? JL_QUOTE : state.delim == julia_char('`') ? JL_BACKTICK : JL_PRIME, false);
        }
    }
    // Read a chunk of string characters
    const Bidi init_bidi_state = {0};
    Bidi bidi_state = init_bidi_state;
    bool valid = true;
    if (state.raw) {
        while (true) {
            pc = peekchar(lexer);
            if (string_terminates(lexer, state.delim, state.triplestr) || pc == UINT32_MAX) {
                break;
            } else if (state.triplestr && (pc == julia_char('\n') || pc == julia_char('\r'))) {
                readchar(lexer);
                if (pc == julia_char('\n')) {
                    bidi_state = init_bidi_state;
                } else if (pc == julia_char('\r') && peekchar(lexer) == julia_char('\n')) {
                    bidi_state = init_bidi_state;
                    readchar(lexer);
                }
                break;
            }
            JChar c = readchar(lexer);
            if (c == julia_char('\\')) {
                int n = 1;
                while (peekchar(lexer) == julia_char('\\')) {
                    readchar(lexer);
                    n += 1;
                }
                if (peekchar(lexer) == state.delim && (n % 2) != 0) readchar(lexer);
            }
            bidi_state = update_bidi_state(bidi_state, c);
            valid = valid && julia_char_valid(c);
        }
    } else {
        while (true) {
            pc = peekchar(lexer);
            if (pc == julia_char('$') || pc == UINT32_MAX) {
                break;
            } else if (state.triplestr && (pc == julia_char('\n') || pc == julia_char('\r'))) {
                readchar(lexer);
                if (pc == julia_char('\n')) {
                    bidi_state = init_bidi_state;
                } else if (pc == julia_char('\r') && peekchar(lexer) == julia_char('\n')) {
                    readchar(lexer);
                    bidi_state = init_bidi_state;
                }
                break;
            } else if (pc == state.delim && string_terminates(lexer, state.delim, state.triplestr)) {
                break;
            } else if (pc == julia_char('\\')) {
                JChar pc2 = dpeekchar2(lexer), pc3 = peekchar3(lexer);
                if (pc2 == julia_char('\r') || pc2 == julia_char('\n')) {
                    if (pc2 == julia_char('\n') || pc3 == julia_char('\n')) bidi_state = init_bidi_state;
                    break;
                }
            }
            JChar c = readchar(lexer);
            if (c == julia_char('\\')) {
                c = readchar(lexer);
                if (c == UINT32_MAX) break;
            }
            bidi_state = update_bidi_state(bidi_state, c);
            valid = valid && julia_char_valid(c);
        }
    }
    Kind outk = !valid                         ? JL_ErrorInvalidUTF8
                : state.delim == julia_char('\'')       ? JL_Char
                : (bidi_state.embedding != 0 || bidi_state.isolate != 0) ? JL_ErrorBidiFormatting
                : state.delim == julia_char('"')        ? JL_String
                : state.delim == julia_char('`')        ? JL_CmdString
                                               : JL_error;
    return emit(lexer, outk);
}

static RawToken lex_whitespace(JuliaLexer *lexer, JChar c) {
    Kind k = JL_Whitespace;
    while (true) {
        if (c == julia_char('\n')) k = JL_NewlineWs;
        JChar pc = peekchar(lexer), ppc = dpeekchar2(lexer);
        if (!iswhitespace(pc) || (k == JL_NewlineWs && (pc == julia_char('\n') || (pc == julia_char('\r') && ppc == julia_char('\n')))))
            break;
        c = readchar(lexer);
    }
    return emit(lexer, k);
}

static RawToken lex_comment(JuliaLexer *lexer) {
    if (peekchar(lexer) != julia_char('=')) {
        bool valid = true;
        while (true) {
            JChar pc = peekchar(lexer), ppc = dpeekchar2(lexer);
            if (pc == julia_char('\n') || (pc == julia_char('\r') && ppc == julia_char('\n')) || pc == UINT32_MAX)
                return emit(lexer, valid ? JL_Comment : JL_ErrorInvalidUTF8);
            valid = valid && julia_char_valid(pc);
            readchar(lexer);
        }
    } else {
        JChar c = readchar(lexer);  // consume the '='
        const Bidi init_bidi_state = {0};
        Bidi bidi_state = init_bidi_state;
        bool skip = true;
        int nesting = 1;
        bool valid = true;
        while (true) {
            if (c == UINT32_MAX) return emit(lexer, JL_ErrorEofMultiComment);
            JChar nc = readchar(lexer);
            bidi_state = update_bidi_state(bidi_state, nc);
            valid = valid && julia_char_valid(nc);
            if (skip) {
                skip = false;
            } else {
                if (c == julia_char('#') && nc == julia_char('=')) {
                    nesting += 1;
                    skip = true;
                } else if (c == julia_char('=') && nc == julia_char('#')) {
                    nesting -= 1;
                    skip = true;
                    if (nesting == 0) {
                        Kind outk = !valid                          ? JL_ErrorInvalidUTF8
                                    : (bidi_state.embedding != 0 || bidi_state.isolate != 0) ? JL_ErrorBidiFormatting
                                                                    : JL_Comment;
                        return emit(lexer, outk);
                    }
                }
            }
            c = nc;
        }
    }
}

static RawToken lex_greater(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('>'))) {
        if (accept(lexer, julia_char('>'))) {
            if (accept(lexer, julia_char('='))) return emit(lexer, JL_GT_GT_GT_EQ);
            return emit(lexer, JL_GT_GT_GT);
        } else if (accept(lexer, julia_char('='))) {
            return emit(lexer, JL_GT_GT_EQ);
        } else {
            return emit(lexer, JL_GT_GT);
        }
    } else if (accept(lexer, julia_char('='))) {
        return emit(lexer, JL_GT_EQ);
    } else if (accept(lexer, julia_char(':'))) {
        return emit(lexer, JL_GT_COLON);
    } else {
        return emit(lexer, JL_GT);
    }
}

static RawToken lex_less(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('<'))) {
        if (accept(lexer, julia_char('='))) return emit(lexer, JL_LT_LT_EQ);
        return emit(lexer, JL_LT_LT);
    } else if (accept(lexer, julia_char('='))) {
        return emit(lexer, JL_LT_EQ);
    } else if (accept(lexer, julia_char(':'))) {
        return emit(lexer, JL_LT_COLON);
    } else if (accept(lexer, julia_char('|'))) {
        return emit(lexer, JL_LT_BAR);
    } else if (peekchar(lexer) == julia_char('-') && dpeekchar2(lexer) == julia_char('-')) {
        readchar(lexer);
        readchar(lexer);
        if (accept(lexer, julia_char('-'))) {
            return emit(lexer, JL_ErrorInvalidOperator);
        } else {
            if (accept(lexer, julia_char('>'))) {
                return emit(lexer, JL_LT_MINUS_MINUS_GT);
            } else if (accept(lexer, julia_char('-'))) {
                return emit(lexer, JL_ErrorInvalidOperator);
            } else {
                return emit(lexer, JL_LT_MINUS_MINUS);
            }
        }
    } else {
        return emit(lexer, JL_LT);
    }
}

static RawToken lex_equal(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) {
        if (accept(lexer, julia_char('='))) return emit(lexer, JL_EQ_EQ_EQ);
        return emit(lexer, JL_EQ_EQ);
    } else if (accept(lexer, julia_char('>'))) {
        return emit(lexer, JL_EQ_GT);
    } else {
        return emit(lexer, JL_EQ);
    }
}

static RawToken lex_colon(JuliaLexer *lexer) {
    if (accept(lexer, julia_char(':'))) return emit(lexer, JL_DOUBLE_COLON);
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_COLON_EQ);
    return emit(lexer, JL_COLON);
}

static RawToken lex_exclaim(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) {
        if (accept(lexer, julia_char('='))) return emit(lexer, JL_BANG_EQ_EQ);
        return emit(lexer, JL_BANG_EQ);
    }
    return emit(lexer, JL_BANG);
}

static RawToken lex_percent(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_PERCENT_EQ);
    return emit(lexer, JL_PERCENT);
}

static RawToken lex_bar(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_BAR_EQ);
    if (accept(lexer, julia_char('>'))) return emit(lexer, JL_BAR_GT);
    if (accept(lexer, julia_char('|'))) return emit(lexer, JL_BAR_BAR);
    return emit(lexer, JL_BAR);
}

static RawToken lex_plus(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('+'))) return emit(lexer, JL_PLUS_PLUS);
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_PLUS_EQ);
    return emit(lexer, JL_PLUS);
}

static RawToken lex_minus(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('-'))) {
        if (accept(lexer, julia_char('>'))) return emit(lexer, JL_MINUS_MINUS_GT);
        return emit(lexer, JL_ErrorInvalidOperator);  // "--" is an invalid operator
    } else if (!lexer->dotop && accept(lexer, julia_char('>'))) {
        return emit(lexer, JL_MINUS_GT);
    } else if (accept(lexer, julia_char('='))) {
        return emit(lexer, JL_MINUS_EQ);
    }
    return emit(lexer, JL_MINUS);
}

static RawToken lex_star(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('*'))) return emit(lexer, JL_ErrorDoubleStar);
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_STAR_EQ);
    return emit(lexer, JL_STAR);
}

static RawToken lex_circumflex(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_CARET_EQ);
    return emit(lexer, JL_CARET);
}

static RawToken lex_division(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_DIVIDE_EQ);
    return emit(lexer, JL_DIVIDE);
}

static RawToken lex_dollar(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_DOLLAR_EQ);
    return emit(lexer, JL_DOLLAR);
}

static RawToken lex_xor(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_XOR_EQ);
    return emit(lexer, JL_XOR);
}

static bool accept_number(JuliaLexer *lexer, CharPredicate f) {
    bool lexed_number = false;
    while (true) {
        JChar pc = peekchar(lexer), ppc = dpeekchar2(lexer);
        if (pc == julia_char('_') && !f(ppc)) {
            return lexed_number;
        } else if (f(pc) || pc == julia_char('_')) {
            readchar(lexer);
        } else {
            return lexed_number;
        }
        lexed_number = true;
    }
}

static RawToken lex_digit(JuliaLexer *lexer, Kind kind) {
    accept_number(lexer, is_digit);
    JChar pc = peekchar(lexer), ppc = dpeekchar2(lexer);
    if (pc == julia_char('.')) {
        if (ppc == julia_char('.')) {
            return emit(lexer, kind);
        } else if (kind == JL_Float) {
            readchar(lexer);
            return emit(lexer, JL_ErrorInvalidNumericConstant);
        } else if (is_dottable_operator_start_char(ppc)) {
            readchar(lexer);
            return emit(lexer, JL_ErrorAmbiguousNumericConstant);  // `1.+`
        }
        readchar(lexer);

        kind = JL_Float;
        if (accept(lexer, julia_char('_'))) return emit(lexer, JL_ErrorInvalidNumericConstant);  // `1._`
        bool had_fraction_digs = accept_number(lexer, is_digit);
        pc = peekchar(lexer);
        ppc = dpeekchar2(lexer);
        if (is_exp_start(pc, ppc)) {
            kind = pc == julia_char('f') ? JL_Float32 : JL_Float;
            readchar(lexer);
            accept_str(lexer, U"+-−");
            if (accept_batch(lexer, is_digit)) {
                pc = peekchar(lexer);
                ppc = dpeekchar2(lexer);
                if (pc == julia_char('.') && !is_dottable_operator_start_char(ppc)) {
                    readchar(lexer);
                    return emit(lexer, JL_ErrorInvalidNumericConstant);  // `1.e1.`
                }
            } else {
                return emit(lexer, JL_ErrorInvalidNumericConstant);  // `1.e`
            }
        } else if (pc == julia_char('.') && ppc != julia_char('.') && !is_dottable_operator_start_char(ppc)) {
            readchar(lexer);
            return emit(lexer, JL_ErrorInvalidNumericConstant);  // `1.1.`
        } else if (!had_fraction_digs && (julia_char_identifier_start(pc) || pc == julia_char('(') || pc == julia_char('[') ||
                                          pc == julia_char('{') || pc == julia_char('@') || pc == julia_char('`') || pc == julia_char('"'))) {
            return emit(lexer, JL_ErrorAmbiguousNumericDotMultiply);  // `1.(` `1.x`
        }
    } else if (is_exp_start(pc, ppc)) {
        kind = pc == julia_char('f') ? JL_Float32 : JL_Float;
        readchar(lexer);
        accept_str(lexer, U"+-−");
        if (accept_batch(lexer, is_digit)) {
            pc = peekchar(lexer);
            ppc = dpeekchar2(lexer);
            if (pc == julia_char('.') && !is_dottable_operator_start_char(ppc)) {
                accept(lexer, julia_char('.'));
                return emit(lexer, JL_ErrorInvalidNumericConstant);  // `1e1.`
            }
        } else {
            return emit(lexer, JL_ErrorInvalidNumericConstant);  // `1e+`
        }
    } else if (position(lexer) - startpos(lexer) == 1 && lexer->chars[0] == julia_char('0')) {
        bool is_bin_oct_hex_int = false;
        bool had_digits = false;
        if (pc == julia_char('x')) {
            kind = JL_HexInt;
            bool isfloat = false;
            readchar(lexer);
            had_digits = accept_number(lexer, ishex);
            pc = peekchar(lexer);
            ppc = dpeekchar2(lexer);
            if (pc == julia_char('.') && ppc != julia_char('.')) {
                readchar(lexer);
                had_digits = accept_number(lexer, ishex) || had_digits;
                isfloat = true;
            }
            if (accept_str(lexer, U"pP")) {
                kind = JL_Float;
                accept_str(lexer, U"+-−");
                if (!accept_number(lexer, is_digit) || !had_digits)
                    return emit(lexer, JL_ErrorInvalidNumericConstant);  // `0x1p` `0x.p0`
            } else if (isfloat) {
                return emit(lexer, JL_ErrorHexFloatMustContainP);  // `0x.` `0x1.0`
            }
            is_bin_oct_hex_int = !isfloat;
        } else if (pc == julia_char('b')) {
            readchar(lexer);
            had_digits = accept_number(lexer, isbinary);
            kind = JL_BinInt;
            is_bin_oct_hex_int = true;
        } else if (pc == julia_char('o')) {
            readchar(lexer);
            had_digits = accept_number(lexer, isoctal);
            kind = JL_OctInt;
            is_bin_oct_hex_int = true;
        }
        if (is_bin_oct_hex_int) {
            pc = peekchar(lexer);
            if (!had_digits || is_digit(pc) || julia_char_identifier_start(pc)) {
                accept_batch(lexer, digit_or_identifier);
                return emit(lexer, JL_ErrorInvalidNumericConstant);
            }
        }
    }
    return emit(lexer, kind);
}

static RawToken lex_prime(JuliaLexer *lexer) {
    Kind lt = lexer->last_token;
    if (lt == JL_Identifier || is_contextual_keyword(lt) || is_word_operator(lt) || lt == JL_DOT ||
        lt == JL_RPAREN || lt == JL_RBRACKET || lt == JL_RBRACE || lt == JL_PRIME || lt == JL_end || is_literal(lt)) {
        return emit(lexer, JL_PRIME);
    } else {
        array_push(&lexer->string_states, ((StringState){false, true, julia_char('\''), 0}));
        return emit_with_suffix(lexer, JL_PRIME, false);
    }
}

static RawToken lex_amper(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('&'))) return emit(lexer, JL_AMPER_AMPER);
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_AMPER_EQ);
    return emit(lexer, JL_AMPER);
}

static RawToken lex_quote(JuliaLexer *lexer) {
    bool raw = lexer->last_token == JL_Identifier || is_contextual_keyword(lexer->last_token) || is_word_operator(lexer->last_token);
    JChar pc = peekchar(lexer), dpc = dpeekchar2(lexer);
    bool triplestr = pc == julia_char('"') && dpc == julia_char('"');
    array_push(&lexer->string_states, ((StringState){triplestr, raw, julia_char('"'), 0}));
    if (triplestr) {
        readchar(lexer);
        readchar(lexer);
        return emit(lexer, JL_TRIPLE_QUOTE);
    }
    return emit(lexer, JL_QUOTE);
}

static bool string_terminates(JuliaLexer *lexer, JChar delim, bool triplestr) {
    if (triplestr) return lexer->chars[1] == delim && lexer->chars[2] == delim && lexer->chars[3] == delim;
    return lexer->chars[1] == delim;
}

static RawToken lex_forwardslash(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('/'))) {
        if (accept(lexer, julia_char('='))) return emit(lexer, JL_SLASH_SLASH_EQ);
        return emit(lexer, JL_SLASH_SLASH);
    } else if (accept(lexer, julia_char('='))) {
        return emit(lexer, JL_SLASH_EQ);
    }
    return emit(lexer, JL_SLASH);
}

static RawToken lex_backslash(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('='))) return emit(lexer, JL_BACKSLASH_EQ);
    return emit(lexer, JL_BACKSLASH);
}

static RawToken lex_dot(JuliaLexer *lexer) {
    if (accept(lexer, julia_char('.'))) {
        if (accept(lexer, julia_char('.'))) return emit(lexer, JL_ELLIPSIS);
        if (is_dottable_operator_start_char(peekchar(lexer))) {
            readchar(lexer);
            return emit(lexer, JL_ErrorInvalidOperator);
        }
        return emit(lexer, JL_DOT_DOT);
    } else if (is_digit(peekchar(lexer))) {
        return lex_digit(lexer, JL_Float);
    } else {
        JChar pc = peekchar(lexer), dpc = dpeekchar2(lexer);
        if (pc == julia_char('+')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_plus(lexer);
        } else if (pc == julia_char('-')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_minus(lexer);
        } else if (pc == julia_char(0x2212)) {
            lexer->dotop = true;
            readchar(lexer);
            return emit(lexer, accept(lexer, julia_char('=')) ? JL_MINUS_EQ : JL_MINUS);
        } else if (pc == julia_char('*')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_star(lexer);
        } else if (pc == julia_char('/')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_forwardslash(lexer);
        } else if (pc == julia_char('\\')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_backslash(lexer);
        } else if (pc == julia_char('^')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_circumflex(lexer);
        } else if (pc == julia_char('<')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_less(lexer);
        } else if (pc == julia_char('>')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_greater(lexer);
        } else if (pc == julia_char('&')) {
            lexer->dotop = true;
            readchar(lexer);
            if (accept(lexer, julia_char('='))) return emit(lexer, JL_AMPER_EQ);
            if (accept(lexer, julia_char('&'))) return emit(lexer, JL_AMPER_AMPER);
            return emit(lexer, JL_AMPER);
        } else if (pc == julia_char('%')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_percent(lexer);
        } else if (pc == julia_char('=') && dpc != julia_char('>')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_equal(lexer);
        } else if (pc == julia_char('|')) {
            lexer->dotop = true;
            readchar(lexer);
            if (accept(lexer, julia_char('|'))) return emit(lexer, JL_BAR_BAR);
            return lex_bar(lexer);
        } else if (pc == julia_char('!') && dpc == julia_char('=')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_exclaim(lexer);
        } else if (pc == julia_char(0x22bb)) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_xor(lexer);
        } else if (pc == julia_char(0xf7)) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_division(lexer);
        } else if (pc == julia_char('=') && dpc == julia_char('>')) {
            lexer->dotop = true;
            readchar(lexer);
            return lex_equal(lexer);
        } else if (is_dottable_operator_start_char(pc)) {
            lexer->dotop = true;
            return next_token_for_char(lexer, readchar(lexer));
        }
        return emit(lexer, JL_DOT);
    }
}

static RawToken lex_backtick(JuliaLexer *lexer) {
    JChar pc = peekchar(lexer), dpc = dpeekchar2(lexer);
    bool triplestr = pc == julia_char('`') && dpc == julia_char('`');
    array_push(&lexer->string_states, ((StringState){triplestr, true, julia_char('`'), 0}));
    if (triplestr) {
        readchar(lexer);
        readchar(lexer);
        return emit(lexer, JL_TRIPLE_BACKTICK);
    }
    return emit(lexer, JL_BACKTICK);
}

typedef struct KeywordEntry {
    const char *word;
    Kind kind;
} KeywordEntry;
static const KeywordEntry kKeywords[] = {
    {"baremodule", JL_baremodule}, {"begin", JL_begin},     {"break", JL_break},
    {"catch", JL_catch},           {"const", JL_const},     {"continue", JL_continue},
    {"do", JL_do},                 {"else", JL_else},       {"elseif", JL_elseif},
    {"end", JL_end},               {"export", JL_export},   {"finally", JL_finally},
    {"for", JL_for},               {"function", JL_function}, {"global", JL_global},
    {"if", JL_if},                 {"import", JL_import},   {"let", JL_let},
    {"local", JL_local},           {"macro", JL_macro},     {"module", JL_module},
    {"public", JL_public},         {"quote", JL_quote},     {"return", JL_return},
    {"struct", JL_struct},         {"try", JL_try},         {"using", JL_using},
    {"while", JL_while},           {"in", JL_in},           {"isa", JL_isa},
    {"where", JL_where},           {"true", JL_true},       {"false", JL_false},
    {"abstract", JL_abstract},     {"as", JL_as},           {"doc", JL_doc},
    {"mutable", JL_mutable},       {"outer", JL_outer},     {"primitive", JL_primitive},
    {"type", JL_type},             {"var", JL_var},
};
enum { MAX_KW_LENGTH = 10 };

static RawToken lex_identifier(JuliaLexer *lexer, JChar c) {
    // JuliaSyntax hashes the characters (5 bits each, a-z only) to find
    // keywords; that is exactly a string match against the keyword list.
    (void)c;
    int n = 1;
    while (true) {
        JChar pc = peekchar(lexer), ppc = dpeekchar2(lexer);
        if ((pc == julia_char('!') && ppc == julia_char('=')) || !julia_char_identifier(pc)) break;
        readchar(lexer);
        n += 1;
    }
    if (n > MAX_KW_LENGTH) return emit(lexer, JL_Identifier);
    StrView word = sv_sub(lexer->text, (size_t)startpos(lexer), (size_t)(position(lexer) - startpos(lexer)));
    for (size_t i = 0; i < sizeof(kKeywords) / sizeof(kKeywords[0]); ++i)
        if (sv_eq_cstr(word, kKeywords[i].word)) return emit(lexer, kKeywords[i].kind);
    return emit(lexer, JL_Identifier);
}

