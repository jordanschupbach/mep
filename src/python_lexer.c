#include "python_lexer.h"

#include <ctype.h>
#include <string.h>

#define ARRAY_COUNT(items) (sizeof(items) / sizeof((items)[0]))

typedef struct { int w8, w1; } IndentLevel;
typedef struct { char ch; PythonPosition pos; } OpenBracket;

typedef struct {
    const StrView *lines;
    size_t count;
    int li, ci;
    bool recover;
    PythonTokens out;
    PythonLexErrors errors;
    PythonComments *comments;
    int *depth;
    ARRAY(OpenBracket) brackets;
    ARRAY(IndentLevel) indents;
} Lexer;

static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static bool is_hex_digit(unsigned char c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool python_is_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

bool python_is_ident_char(unsigned char c) { return python_is_ident_start(c) || is_digit(c); }

static bool in_words(StrView name, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, words[i])) return true;
    }
    return false;
}

bool python_is_keyword(StrView name) {
    // Soft keywords remain identifiers outside their grammatical positions.
    static const char *const words[] = {
        "False", "None", "True", "and", "as", "assert", "async", "await", "break",
        "class", "continue", "def", "del", "elif", "else", "except", "finally", "for",
        "from", "global", "if", "import", "in", "is", "lambda", "nonlocal", "not",
        "or", "pass", "raise", "return", "try", "while", "with", "yield",
    };
    return in_words(name, words, ARRAY_COUNT(words));
}

static bool is_string_prefix(StrView raw) {
    static const char *const prefixes[] = {"r", "b", "u", "f", "t", "rb", "br", "fr", "rf", "tr", "rt"};
    char lower[2];
    if (!raw.len || raw.len > sizeof(lower)) return false;
    for (size_t i = 0; i < raw.len; ++i) lower[i] = (char)tolower((unsigned char)raw.ptr[i]);
    return in_words(sv_make(lower, raw.len), prefixes, ARRAY_COUNT(prefixes));
}

// Try longer operators first so **= stays a single token.
static const char *const kOperators[] = {
    "**=", "//=", ">>=", "<<=", "...", "!=", ">=", "<=", "==", "->", ":=", "+=", "-=", "*=",
    "/=", "%=", "&=", "|=", "^=", "@=", "**", "//", "<<", ">>", "<>",
};
static const char kSingleOps[] = "+-*/%@&|^~<>()[]{},:.;=";

static bool at_eof(const Lexer *lexer) { return (size_t)lexer->li >= lexer->count; }

static char cur(const Lexer *lexer) {
    if (at_eof(lexer)) return '\0';
    StrView line = lexer->lines[lexer->li];
    return (size_t)lexer->ci < line.len ? line.ptr[lexer->ci] : '\n';
}

static char peek(const Lexer *lexer, int n) {
    if (at_eof(lexer)) return '\0';
    StrView line = lexer->lines[lexer->li];
    size_t at = (size_t)lexer->ci + (size_t)n;
    return at < line.len ? line.ptr[at] : '\0';
}

static void advance(Lexer *lexer) {
    if (at_eof(lexer)) return;
    if ((size_t)lexer->ci >= lexer->lines[lexer->li].len) {
        ++lexer->li;
        lexer->ci = 0;
    } else {
        ++lexer->ci;
    }
}

static PythonPosition here(const Lexer *lexer) { return (PythonPosition){lexer->li, lexer->ci}; }

static void record_error(Lexer *lexer, PythonPosition start, PythonPosition end, const char *code, Str text) {
    array_push(&lexer->errors, ((PythonLexError){start, end, code, text}));
}

static void error(Lexer *lexer, PythonPosition start, PythonPosition end, const char *code, const char *message) {
    record_error(lexer, start, end, code, str_from_cstr(message));
}

static void emit_full(Lexer *lexer, PythonTokenKind kind, StrView text, PythonPosition start, PythonPosition end,
                      StrView prefix, bool unterminated) {
    PythonToken token = {
        .kind = kind, .text = str_from(text), .str_prefix = str_from(prefix),
        .start = start, .end = end, .unterminated = unterminated,
    };
    array_push(&lexer->out, token);
}

static void emit(Lexer *lexer, PythonTokenKind kind, StrView text, PythonPosition start, PythonPosition end) {
    emit_full(lexer, kind, text, start, end, (StrView){0}, false);
}

static void report_unclosed(Lexer *lexer) {
    for (size_t i = 0; i < lexer->brackets.len; ++i) {
        OpenBracket bracket = lexer->brackets.items[i];
        PythonPosition end = {bracket.pos.line, bracket.pos.col + 1};
        record_error(lexer, bracket.pos, end, "unclosed-bracket", str_printf("'%c' was never closed", bracket.ch));
    }
}

enum { STRING_RAW = 1, STRING_FORMATTED = 2 };

static unsigned nested_string_flags(StrView text) {
    unsigned flags = 0;
    for (size_t i = text.len; i && python_is_ident_char((unsigned char)text.ptr[i - 1]); --i) {
        int c = tolower((unsigned char)text.ptr[i - 1]);
        if (c == 'r') flags |= STRING_RAW;
        if (c == 'f' || c == 't') flags |= STRING_FORMATTED;
    }
    return flags;
}

static bool scan_string_body(Lexer *lexer, Str *text, bool raw, bool formatted);

static void handle_line_start(Lexer *lexer) {
    // Measure the indentation twice, the way CPython does: once counting
    // a tab as advancing to the next multiple of 8, once counting it as
    // one column. Two lines whose indentation compares differently under
    // the two rules are ambiguous, which is exactly the TabError case --
    // it is not about *containing* both tabs and spaces (plenty of legal
    // code does), it is about two indentation levels whose order depends
    // on how wide a tab is.
    int w8 = 0, w1 = 0;
    while (true) {
        const char c = cur(lexer);
        if (c == ' ') {
            w8++;
            w1++;
        } else if (c == '\t') {
            w8 = (w8 / 8 + 1) * 8;
            w1++;
        } else if (c == '\f') {
            w8 = 0;
            w1 = 0;
        } else {
            break;
        }
        advance(lexer);
    }
    const char c = cur(lexer);
    // A blank line, or one holding nothing but a comment, has no
    // indentation as far as the grammar is concerned: it produces no
    // NEWLINE and never opens or closes a block.
    if (c == '\n' || c == '\0') return;
    if (c == '#') return;

    const IndentLevel top = lexer->indents.items[lexer->indents.len - 1];
    if (w8 > top.w8) {
        if (w1 <= top.w1) {
            error(lexer, (PythonPosition){lexer->li, 0}, here(lexer), "tab-error", "Inconsistent use of tabs and spaces in indentation");
        }
        array_push(&lexer->indents, ((IndentLevel){w8, w1}));
        emit(lexer, PY_TOKEN_INDENT, (StrView){0}, (PythonPosition){lexer->li, 0}, here(lexer));
        return;
    }
    while (lexer->indents.len > 1 && w8 < lexer->indents.items[lexer->indents.len - 1].w8) {
        --lexer->indents.len;
        emit(lexer, PY_TOKEN_DEDENT, (StrView){0}, (PythonPosition){lexer->li, 0}, (PythonPosition){lexer->li, 0});
    }
    if (w8 != lexer->indents.items[lexer->indents.len - 1].w8) {
        error(lexer, (PythonPosition){lexer->li, 0}, here(lexer), "bad-dedent", "Unindent does not match any outer indentation level");
        // Take the line's own width as the current level anyway, so one
        // misaligned line does not cascade into an error on every line
        // under it.
        lexer->indents.items[lexer->indents.len - 1] = (IndentLevel){w8, w1};
    } else if (w8 == lexer->indents.items[lexer->indents.len - 1].w8 && w1 != lexer->indents.items[lexer->indents.len - 1].w1) {
        error(lexer, (PythonPosition){lexer->li, 0}, here(lexer), "tab-error", "Inconsistent use of tabs and spaces in indentation");
        lexer->indents.items[lexer->indents.len - 1].w1 = w1;
    }
}

static bool looks_like_new_statement(Lexer *lexer, int line) {
    if (!lexer->brackets.len) return false;
    // Skip blank and comment-only lines to whatever comes next.
    int at = line;
    while (at < (int)lexer->count) {
        StrView text = lexer->lines[(size_t)at];
        size_t i = 0;
        while (i < text.len && (text.ptr[i] == ' ' || text.ptr[i] == '\t')) i++;
        if (i < text.len && text.ptr[i] != '#') break;
        at++;
    }
    if (at >= (int)lexer->count) return false;
    StrView text = lexer->lines[(size_t)at];
    size_t i = 0;
    int indent = 0;
    while (i < text.len && (text.ptr[i] == ' ' || text.ptr[i] == '\t')) {
        indent = text.ptr[i] == '\t' ? (indent / 8 + 1) * 8 : indent + 1;
        i++;
    }
    // The opener's own line: a continuation is normally indented past it.
    StrView opener_line = lexer->lines[(size_t)lexer->brackets.items[0].pos.line];
    int opener_indent = 0;
    for (size_t k = 0; k < opener_line.len && (opener_line.ptr[k] == ' ' || opener_line.ptr[k] == '\t'); k++) {
        opener_indent = opener_line.ptr[k] == '\t' ? (opener_indent / 8 + 1) * 8 : opener_indent + 1;
    }
    if (indent > opener_indent) return false;
    if (i < text.len && text.ptr[i] == '@') return true;
    size_t end = i;
    while (end < text.len && python_is_ident_char((unsigned char)text.ptr[end])) end++;
    StrView word = sv_sub(text, i, end - i);
    // Only the keywords that can *begin* a statement and can never begin
    // (or continue) an expression -- `not`, `lambda`, `None`, `await`
    // and friends are deliberately absent.
    static const char *const kStatementStarts[] = {
        "assert", "async", "break",  "class",  "continue", "def",    "del",    "elif",   "else",
        "except", "finally", "for", "from",   "global",   "if",     "import", "nonlocal",
        "pass",   "raise", "return", "try",    "while",    "with",
    };
    return in_words(word, kStatementStarts, ARRAY_COUNT(kStatementStarts));
}

static void scan_string(Lexer *lexer, StrView prefix, PythonPosition start) {
    char lower[2];
    for (size_t i = 0; i < prefix.len; ++i) lower[i] = (char)tolower((unsigned char)prefix.ptr[i]);
    StrView normalized = sv_make(lower, prefix.len);
    Str text = str_from(prefix);
    const bool triple = peek(lexer, 1) == cur(lexer) && peek(lexer, 2) == cur(lexer);
    const bool closed = scan_string_body(lexer, &text, sv_find_char(normalized, 'r', 0) != SV_NPOS,
                                         sv_find_char(normalized, 'f', 0) != SV_NPOS ||
                                         sv_find_char(normalized, 't', 0) != SV_NPOS);
    if (!closed) {
        error(lexer, start, here(lexer), "unterminated-string",
              triple ? "Unterminated triple-quoted string literal" : "Unterminated string literal");
    }
    emit_full(lexer, PY_TOKEN_STRING, str_view(&text), start, here(lexer), normalized, !closed);
    str_free(&text);
}

static bool scan_string_body(Lexer *lexer, Str *text, bool raw, bool formatted) {
    const char quote = cur(lexer);
    const bool triple = peek(lexer, 1) == quote && peek(lexer, 2) == quote;
    const int quote_len = triple ? 3 : 1;
    for (int k = 0; k < quote_len; k++) {
        str_push(text, quote);
        advance(lexer);
    }
    // Brace depth inside an f-string (PEP 701): within a replacement
    // field a quote of the *same* kind opens a nested literal rather than
    // closing this one, which is why this scanner cannot simply look for
    // the next matching quote. `{{`/`}}` at depth 0 are escaped braces
    // and change nothing.
    int braces = 0;
    while (!at_eof(lexer)) {
        const char c = cur(lexer);
        if (c == '\0') break;
        if (c == '\n' && !triple) break;  // a single-quoted string may not cross a line
        if (c == '\\') {
            // A backslash escapes the next byte, newline included (that
            // is how a single-quoted string legally continues). In a raw
            // string it stays literal, but it still hides the quote
            // behind it from the terminator scan.
            str_push(text, c);
            advance(lexer);
            if (cur(lexer) == '\n' && !raw) {
                str_push(text, '\n');
                advance(lexer);
                continue;
            }
            if (at_eof(lexer) || cur(lexer) == '\0') break;
            str_push(text, cur(lexer));
            advance(lexer);
            continue;
        }
        if (formatted && (c == '{' || c == '}')) {
            if (braces == 0 && peek(lexer, 1) == c) {  // `{{` / `}}`
                str_push(text, c);
                str_push(text, c);
                advance(lexer);
                advance(lexer);
                continue;
            }
            braces += c == '{' ? 1 : (braces > 0 ? -1 : 0);
            str_push(text, c);
            advance(lexer);
            continue;
        }
        if (formatted && braces > 0 && (c == '"' || c == '\'')) {
            // A nested literal inside a replacement field. Recurse so
            // that it, too, may be an f-string with its own nesting.
            unsigned flags = nested_string_flags(str_view(text));
            scan_string_body(lexer, text, (flags & STRING_RAW) != 0, (flags & STRING_FORMATTED) != 0);
            continue;
        }
        if (c == quote && braces == 0) {
            if (!triple) {
                str_push(text, c);
                advance(lexer);
                return true;
            }
            if (peek(lexer, 1) == quote && peek(lexer, 2) == quote) {
                for (int k = 0; k < 3; k++) {
                    str_push(text, quote);
                    advance(lexer);
                }
                return true;
            }
        }
        str_push(text, c);
        advance(lexer);
    }
    return false;
}

static void scan_number(Lexer *lexer) {
    const PythonPosition start = here(lexer);
    Str text = STR_INIT;
    bool valid = true;
    if (cur(lexer) == '0' && (peek(lexer, 1) == 'x' || peek(lexer, 1) == 'X' || peek(lexer, 1) == 'o' || peek(lexer, 1) == 'O' || peek(lexer, 1) == 'b' ||
                         peek(lexer, 1) == 'B')) {
        const char base = (char)tolower((unsigned char)peek(lexer, 1));
        str_push(&text, cur(lexer));
        advance(lexer);
        str_push(&text, cur(lexer));
        advance(lexer);
        int digits = 0;
        while (true) {
            const unsigned char c = (unsigned char)cur(lexer);
            const bool ok = c == '_' || (base == 'x' && is_hex_digit(c)) || (base == 'o' && c >= '0' && c <= '7') ||
                            (base == 'b' && (c == '0' || c == '1'));
            if (!ok) break;
            if (c != '_') digits++;
            str_push(&text, (char)c);
            advance(lexer);
        }
        if (digits == 0) valid = false;
        // A trailing letter/digit means the literal ran into an
        // identifier: `0x1g`, `0b12`. `l`/`L` gets its own message below.
        if (python_is_ident_char((unsigned char)cur(lexer)) || is_digit((unsigned char)cur(lexer))) {
            valid = false;
        }
    } else {
        bool seen_dot = false, seen_exp = false;
        while (true) {
            const unsigned char c = (unsigned char)cur(lexer);
            if (is_digit(c) || c == '_') {
                str_push(&text, (char)c);
                advance(lexer);
                continue;
            }
            if (c == '.' && !seen_dot && !seen_exp) {
                seen_dot = true;
                str_push(&text, (char)c);
                advance(lexer);
                continue;
            }
            if ((c == 'e' || c == 'E') && !seen_exp && text.len &&
                (is_digit((unsigned char)peek(lexer, 1)) || ((peek(lexer, 1) == '+' || peek(lexer, 1) == '-') &&
                                                                  is_digit((unsigned char)peek(lexer, 2))))) {
                seen_exp = true;
                str_push(&text, (char)c);
                advance(lexer);
                str_push(&text, cur(lexer));
                advance(lexer);
                continue;
            }
            break;
        }
        if (cur(lexer) == 'j' || cur(lexer) == 'J') {
            str_push(&text, cur(lexer));
            advance(lexer);
        } else if (cur(lexer) == 'l' || cur(lexer) == 'L') {
            // Python 2's long suffix: worth naming, since the file it
            // comes from is usually Python 2 throughout.
            str_push(&text, cur(lexer));
            advance(lexer);
            error(lexer, start, here(lexer), "python2-long", "Python 2 long literal suffix; Python 3 integers are unbounded");
            emit(lexer, PY_TOKEN_NUMBER, str_view(&text), start, here(lexer));
            str_free(&text);
            return;
        }
        if (python_is_ident_char((unsigned char)cur(lexer))) valid = false;
    }
    if (!valid) {
        // Swallow the rest of the run so the parser sees one bad token
        // rather than a number followed by a stray name.
        while (python_is_ident_char((unsigned char)cur(lexer))) {
            str_push(&text, cur(lexer));
            advance(lexer);
        }
        record_error(lexer, start, here(lexer), "invalid-number",
                     str_printf("Invalid numeric literal '%s'", str_cstr(&text)));
    }
    emit(lexer, PY_TOKEN_NUMBER, str_view(&text), start, here(lexer));
    str_free(&text);
}

static void scan_name_or_string(Lexer *lexer) {
    const PythonPosition start = here(lexer);
    Str text = STR_INIT;
    while (python_is_ident_char((unsigned char)cur(lexer))) {
        str_push(&text, cur(lexer));
        advance(lexer);
    }
    // `f"..."`, `rb'...'`: an identifier immediately followed by a quote
    // is a string prefix, not a name.
    if ((cur(lexer) == '"' || cur(lexer) == '\'') && is_string_prefix(str_view(&text))) {
        scan_string(lexer, str_view(&text), start);
        str_free(&text);
        return;
    }
    StrView name = str_view(&text);
    emit(lexer, python_is_keyword(name) ? PY_TOKEN_KEYWORD : PY_TOKEN_NAME, name, start, here(lexer));
    str_free(&text);
}

static void scan_token(Lexer *lexer) {
    const char c = cur(lexer);
    if (c == '"' || c == '\'') {
        scan_string(lexer, (StrView){0}, here(lexer));
        return;
    }
    if (is_digit((unsigned char)c) ||
        (c == '.' && is_digit((unsigned char)peek(lexer, 1)))) {
        scan_number(lexer);
        return;
    }
    if (python_is_ident_start((unsigned char)c)) {
        scan_name_or_string(lexer);
        return;
    }
    const PythonPosition start = here(lexer);
    StrView line = lexer->lines[(size_t)lexer->li];
    for (size_t i = 0; i < ARRAY_COUNT(kOperators); ++i) {
        StrView op = sv_from_cstr(kOperators[i]);
        const size_t n = op.len;
        if (sv_starts_with(sv_tail(line, (size_t)lexer->ci), op)) {
            for (size_t k = 0; k < n; k++) advance(lexer);
            if (sv_eq_cstr(op, "<>")) {
                error(lexer, start, here(lexer), "python2-ne", "Python 2 inequality operator; use '!='");
                emit(lexer, PY_TOKEN_OP, SV_LIT("!="), start, here(lexer));
                return;
            }
            emit(lexer, PY_TOKEN_OP, op, start, here(lexer));
            return;
        }
    }
    if (c && strchr(kSingleOps, c)) {
        if (c == '(' || c == '[' || c == '{') array_push(&lexer->brackets, ((OpenBracket){c, start}));
        if (c == ')' || c == ']' || c == '}') {
            const char want = c == ')' ? '(' : (c == ']' ? '[' : '{');
            if (!lexer->brackets.len) {
                record_error(lexer, start, (PythonPosition){lexer->li, lexer->ci + 1}, "unmatched-bracket",
                             str_printf("Unmatched '%c'", c));
            } else if (lexer->brackets.items[lexer->brackets.len - 1].ch != want) {
                record_error(lexer, start, (PythonPosition){lexer->li, lexer->ci + 1}, "mismatched-bracket",
                             str_printf("Closing '%c' does not match opening '%c'",
                                        c, lexer->brackets.items[lexer->brackets.len - 1].ch));
                --lexer->brackets.len;
            } else {
                --lexer->brackets.len;
            }
        }
        advance(lexer);
        emit(lexer, PY_TOKEN_OP, sv_make(&c, 1), start, here(lexer));
        return;
    }
    // Anything left is not a Python token at all: `$`, `?`, a stray
    // backtick (Python 2's repr quotes), a lone backslash mid-line.
    advance(lexer);
    record_error(lexer, start, here(lexer), "invalid-character", str_printf("Invalid character '%c' in source", c));
    emit(lexer, PY_TOKEN_OP, sv_make(&c, 1), start, here(lexer));
}

static void run(Lexer *lexer) {
    bool line_start = true;
    while (!at_eof(lexer)) {
        if (lexer->depth && lexer->ci == 0 && lexer->li < (int)lexer->count) {
            lexer->depth[(size_t)lexer->li] = (int)lexer->brackets.len;
        }
        if (line_start) {
            handle_line_start(lexer);
            line_start = false;
            if (at_eof(lexer)) break;
        }
        const char c = cur(lexer);
        if (c == ' ' || c == '\t' || c == '\f') {
            advance(lexer);
            continue;
        }
        if (c == '#') {
            const int start_col = lexer->ci;
            StrView line = lexer->lines[(size_t)lexer->li];
            if (lexer->comments) {
                PythonComment cm;
                cm.line = lexer->li;
                cm.col = start_col;
                cm.text = str_from(sv_tail(line, (size_t)start_col));
                cm.own_line = true;
                for (int k = 0; k < start_col; k++) {
                    const char p = line.ptr[(size_t)k];
                    if (p != ' ' && p != '\t') {
                        cm.own_line = false;
                        break;
                    }
                }
                array_push(lexer->comments, cm);
            }
            lexer->ci = (int)line.len;
            continue;
        }
        if (c == '\n') {
            const PythonPosition at = here(lexer);
            advance(lexer);
            if (lexer->recover && lexer->brackets.len && looks_like_new_statement(lexer, lexer->li)) {
                // The next line starts a statement at an indentation the
                // open bracket cannot plausibly contain: treat the
                // bracket as abandoned, report it where it was opened,
                // and end the logical line here.
                report_unclosed(lexer);
                lexer->brackets.len = 0;
            }
            if (!lexer->brackets.len) {
                // A logical line ends here unless it is empty -- a blank
                // line inside a suite must not close it.
                if (lexer->out.len && lexer->out.items[lexer->out.len - 1].kind != PY_TOKEN_NEWLINE && lexer->out.items[lexer->out.len - 1].kind != PY_TOKEN_INDENT &&
                    lexer->out.items[lexer->out.len - 1].kind != PY_TOKEN_DEDENT) {
                    emit(lexer, PY_TOKEN_NEWLINE, (StrView){0}, at, at);
                }
                line_start = true;
            } else if (lexer->depth && lexer->li < (int)lexer->count) {
                lexer->depth[(size_t)lexer->li] = (int)lexer->brackets.len;
            }
            continue;
        }
        if (c == '\\' && peek(lexer, 1) == '\0') {
            // Explicit line joining: the backslash and the newline both
            // disappear, and the next line is *not* a line start.
            advance(lexer);
            advance(lexer);
            continue;
        }
        scan_token(lexer);
    }
    const PythonPosition eof = {(int)lexer->count - 1, (int)lexer->lines[lexer->count - 1].len};
    report_unclosed(lexer);
    if (lexer->out.len && lexer->out.items[lexer->out.len - 1].kind != PY_TOKEN_NEWLINE) emit(lexer, PY_TOKEN_NEWLINE, (StrView){0}, eof, eof);
    while (lexer->indents.len > 1) {
        --lexer->indents.len;
        emit(lexer, PY_TOKEN_DEDENT, (StrView){0}, eof, eof);
    }
    emit(lexer, PY_TOKEN_END, (StrView){0}, eof, eof);
}

PythonLexResult python_tokenize(const StrView *lines, size_t count, bool recover_brackets,
                                bool collect_comments, bool collect_depth) {
    StrView empty = SV_LIT("");
    if (!count) {
        lines = &empty;
        count = 1;
    }
    PythonLexResult result = {0};
    if (collect_depth) array_resize(&result.depth, count);
    Lexer lexer = {
        .lines = lines, .count = count, .recover = recover_brackets,
        .comments = collect_comments ? &result.comments : NULL, .depth = result.depth.items,
    };
    array_push(&lexer.indents, ((IndentLevel){0}));
    run(&lexer);
    result.tokens = lexer.out;
    result.errors = lexer.errors;
    array_free(&lexer.brackets);
    array_free(&lexer.indents);
    return result;
}

void python_lex_result_free(PythonLexResult *result) {
    for (size_t i = 0; i < result->tokens.len; ++i) {
        str_free(&result->tokens.items[i].text);
        str_free(&result->tokens.items[i].str_prefix);
    }
    for (size_t i = 0; i < result->errors.len; ++i) str_free(&result->errors.items[i].message);
    for (size_t i = 0; i < result->comments.len; ++i) str_free(&result->comments.items[i].text);
    array_free(&result->tokens);
    array_free(&result->errors);
    array_free(&result->comments);
    array_free(&result->depth);
}
