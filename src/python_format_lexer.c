#include "python_format_lexer.h"

#include <ctype.h>

#include "python_format_text.h"
#include "python_lexer.h"

enum { MAX_NEST = 1000 };

typedef struct {
    StrView src;
    size_t pos;
    int line, pending_blanks, error_line;
    ARRAY(int) indent_stack;
    PythonFormatLines lines;
    Str error;
} Lexer;

static bool at_end(const Lexer *lexer) { return lexer->pos >= lexer->src.len; }

static char at(const Lexer *lexer, size_t offset) {
    size_t index = lexer->pos + offset;
    return index < lexer->src.len ? lexer->src.ptr[index] : '\0';
}

static char cur(const Lexer *lexer) { return at(lexer, 0); }

static void fail_owned(Lexer *lexer, Str message) {
    if (!lexer->error.len) {
        lexer->error = message;
        lexer->error_line = lexer->line;
    } else {
        str_free(&message);
    }
}

static bool fail(Lexer *lexer, const char *message) {
    fail_owned(lexer, str_from_cstr(message));
    return false;
}

static bool ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80;
}

static bool ident_cont(char c) {
    return ident_start(c) || isdigit((unsigned char)c);
}

static bool opener(char c) { return c == '(' || c == '[' || c == '{'; }
static bool closer(char c) { return c == ')' || c == ']' || c == '}'; }

static char matching_opener(char c) {
    if (c == ')') return '(';
    if (c == ']') return '[';
    return '{';
}

static int scan_indent(Lexer *lexer) {
    int col = 0;
    while (!at_end(lexer)) {
        if (cur(lexer) == ' ') {
            col += 1;
        } else if (cur(lexer) == '\t') {
            col = (col / 8 + 1) * 8;
        } else if (cur(lexer) == '\f') {
            // A form feed resets the column, again matching CPython. Rare, but
            // it appears in older stdlib-style sources as a page separator.
            col = 0;
        } else {
            break;
        }
        lexer->pos++;
    }
    return col;
}

// Scans one string literal starting at its prefix (or quote). Returns false
// with an error set if it is unterminated, which is the single most important
// thing for this tokenizer to get right: a missed closing quote would make
// every following token garbage, and the formatter would happily reflow it.
//
// f-strings and t-strings are scanned per PEP 701, which is what makes
// `f"{d["k"]}"` and `f'{f'{x}'}'` -- legal since 3.12 -- come out as one token
// instead of derailing the whole file. Inside a `{...}` replacement field a
// quote starts a *nested* literal rather than ending this one, so the scanner
// tracks the field nesting and recurses for each nested literal; after a `:`
// at the field's own level the rest is a format spec, where quotes are
// literal text again (which is what keeps `f"{x:'>10}"` from running away,
// while `f"{x[1:2]}"`'s slice colon is correctly ignored because it is inside
// brackets).
static bool scan_string(Lexer *lexer, PythonFormatToken *out, int depth) {
    if (depth > MAX_NEST) return fail(lexer, "f-string nests too deeply");
    size_t start = lexer->pos;
    int start_line = lexer->line;
    while (python_format_string_prefix_char(cur(lexer))) lexer->pos++;
    // Only interpolation matters to the scan: a backslash behaves the same in
    // raw and non-raw literals as far as *finding the end* goes (see below).
    bool interp = false;
    for (size_t i = start; i < lexer->pos; i++) {
        char c = lexer->src.ptr[i];
        if (c == 'f' || c == 'F' || c == 't' || c == 'T') interp = true;
    }
    char quote = cur(lexer);
    bool triple = at(lexer, 1) == quote && at(lexer, 2) == quote;
    lexer->pos += triple ? 3u : 1u;

    // One entry per open `{` replacement field: whether it has reached its
    // format spec, and how deep its expression is in ()/[] brackets.
    typedef struct {
        bool spec;
        int bracket;
    } Field;
    ARRAY(Field) fields = {0};

    while (true) {
        if (at_end(lexer)) {
            lexer->line = start_line;
            array_free(&fields);
            return fail(lexer, "unterminated string literal");
        }
        char c = lexer->src.ptr[lexer->pos];
        if (c == '\n') {
            // A newline is only allowed inside a single-quoted literal when it
            // is inside a replacement field (PEP 701).
            if (!triple && !fields.len) {
                lexer->line = start_line;
                array_free(&fields);
                return fail(lexer, "unterminated string literal");
            }
            lexer->line++;
            lexer->pos++;
            continue;
        }
        if (!fields.len) {
            // Ordinary literal text. A backslash consumes the next byte only
            // when that byte is one whose meaning it actually changes: a
            // quote, another backslash, or a newline. This holds in raw
            // literals too -- even there a backslash stops the next character
            // from closing the string (`r"\""` is a valid two-character
            // string), it just stays in the value; getting that wrong ends a
            // regex like r'[^\w\n"\']' at the escaped quote and derails the
            // rest of the file. It must NOT consume anything else, because a
            // backslash does not suppress an f-string's brace handling:
            // rf'\{{%' is a literal backslash followed by an *escaped brace*,
            // so eating the first '{' here would leave the second one opening
            // a replacement field that never closes.
            char nxt = at(lexer, 1);
            if (c == '\\' && (nxt == '"' || nxt == '\'' || nxt == '\\' || nxt == '\n')) {
                if (nxt == '\n') lexer->line++;
                lexer->pos += 2;
                continue;
            }
            if (interp && c == '{') {
                if (at(lexer, 1) == '{') {  // `{{` is an escaped brace
                    lexer->pos += 2;
                    continue;
                }
                array_push(&fields, ((Field){0}));
                lexer->pos++;
                continue;
            }
            if (interp && c == '}' && at(lexer, 1) == '}') {
                lexer->pos += 2;
                continue;
            }
            if (c == quote) {
                if (!triple) {
                    lexer->pos++;
                    break;
                }
                if (at(lexer, 1) == quote && at(lexer, 2) == quote) {
                    lexer->pos += 3;
                    break;
                }
            }
            lexer->pos++;
            continue;
        }
        Field *f = &fields.items[fields.len - 1];
        if (f->spec) {
            // Format-spec text: only a nested `{...}` is code here.
            if (c == '{') {
                array_push(&fields, ((Field){0}));
                lexer->pos++;
                continue;
            }
            if (c == '}') {
                --fields.len;
                lexer->pos++;
                continue;
            }
            lexer->pos++;
            continue;
        }
        // Inside a replacement field's expression.
        if (c == '"' || c == '\'' || python_format_string_prefix_char(c)) {
            size_t look = lexer->pos;
            while (look < lexer->src.len && python_format_string_prefix_char(lexer->src.ptr[look]) &&
                   look - lexer->pos < 2) {
                look++;
            }
            if (look < lexer->src.len && (lexer->src.ptr[look] == '"' || lexer->src.ptr[look] == '\'')) {
                PythonFormatToken nested = {0};
                if (!scan_string(lexer, &nested, depth + 1)) {
                    array_free(&fields);
                    return false;
                }
                continue;
            }
        }
        if (c == '(' || c == '[') {
            f->bracket++;
        } else if (c == ')' || c == ']') {
            f->bracket--;
        } else if (c == '{') {
            array_push(&fields, ((Field){0}));
            lexer->pos++;
            continue;
        } else if (c == '}') {
            --fields.len;
            lexer->pos++;
            continue;
        } else if (c == ':' && f->bracket == 0) {
            f->spec = true;
        }
        lexer->pos++;
    }
    array_free(&fields);
    out->kind = PY_FORMAT_STRING;
    out->text = sv_sub(lexer->src, start, lexer->pos - start);
    out->line = start_line;
    return true;
}

static void scan_number(Lexer *lexer, PythonFormatToken *out) {
    size_t start = lexer->pos;
    out->line = lexer->line;
    if (cur(lexer) == '0' && (at(lexer, 1) == 'x' || at(lexer, 1) == 'X' || at(lexer, 1) == 'o' ||
                         at(lexer, 1) == 'O' || at(lexer, 1) == 'b' || at(lexer, 1) == 'B')) {
        lexer->pos += 2;
        while (isalnum((unsigned char)(cur(lexer))) != 0 || cur(lexer) == '_') lexer->pos++;
    } else {
        bool seen_dot = false;
        while (!at_end(lexer)) {
            char c = cur(lexer);
            if (isdigit((unsigned char)(c)) != 0 || c == '_') {
                lexer->pos++;
            } else if (c == '.' && !seen_dot) {
                seen_dot = true;
                lexer->pos++;
            } else if ((c == 'e' || c == 'E') &&
                       (isdigit((unsigned char)(at(lexer, 1))) != 0 ||
                        ((at(lexer, 1) == '+' || at(lexer, 1) == '-') &&
                         isdigit((unsigned char)(at(lexer, 2))) != 0))) {
                // Only an exponent when digits really follow, so the `e` in
                // `1.e` (an attribute access on a float, or a syntax error)
                // is not swallowed into the number.
                lexer->pos += 2;
            } else if (c == 'j' || c == 'J') {
                lexer->pos++;
                break;
            } else {
                break;
            }
        }
    }
    out->kind = PY_FORMAT_NUMBER;
    out->text = sv_sub(lexer->src, start, lexer->pos - start);
}

// The operator table, longest-match-first: every multi-character operator has
// to be tried before its own prefix or `**=` would tokenize as `**` then `=`.
const char *const kOperators[] = {
    "**=", "//=", ">>=", "<<=", "...",
    "!=", ">=", "<=", "==", "->", ":=", "+=", "-=", "*=", "/=", "%=",
    "&=", "|=", "^=", "@=", "**", "//", "<<", ">>",
    "+", "-", "*", "/", "%", "@", "&", "|", "^", "~", "<", ">",
    "(", ")", "[", "]", "{", "}", ",", ":", ".", ";", "=",
};

// Scans one logical line: tokens up to the newline that ends it, where
// "ends it" means a newline at bracket depth 0 that is not preceded by a
// backslash. Newlines inside brackets (implicit joining) and escaped newlines
// are consumed as whitespace, which is exactly what makes this a *logical*
// line and why a reflowed call can be re-split however the width demands.
static bool scan_statement(Lexer *lexer, PythonFormatLine *line) {
    ARRAY(char) brackets = {0};
    while (true) {
        // Inter-token whitespace. Newlines are only whitespace while a
        // bracket is open; at depth 0 they terminate the line below.
        while (!at_end(lexer)) {
            char c = cur(lexer);
            if (c == ' ' || c == '\t' || c == '\f' || c == '\r') {
                lexer->pos++;
            } else if (c == '\\' && at(lexer, 1) == '\n') {
                lexer->pos += 2;
                lexer->line++;
            } else if (c == '\\' && at(lexer, 1) == '\r' && at(lexer, 2) == '\n') {
                lexer->pos += 3;
                lexer->line++;
            } else if (c == '\n' && brackets.len) {
                lexer->pos++;
                lexer->line++;
            } else {
                break;
            }
        }
        if (at_end(lexer)) break;
        char c = cur(lexer);
        if (c == '\n') {
            if (!brackets.len) {
                lexer->pos++;
                lexer->line++;
                break;
            }
            continue;  // handled by the whitespace loop above
        }
        if (c == '#') {
            PythonFormatToken t = {0};
            t.kind = PY_FORMAT_COMMENT;
            t.line = lexer->line;
            size_t start = lexer->pos;
            while (!at_end(lexer) && cur(lexer) != '\n') lexer->pos++;
            t.text = sv_sub(lexer->src, start, lexer->pos - start);
            // Strip a \r that a CRLF file leaves glued to the comment body.
            while (t.text.len && t.text.ptr[t.text.len - 1] == '\r') --t.text.len;
            array_push(&line->tokens, t);
            if (!brackets.len) {
                // A trailing comment at depth 0 ends the logical line with it.
                if (!at_end(lexer)) {
                    lexer->pos++;
                    lexer->line++;
                }
                break;
            }
            continue;
        }
        PythonFormatToken t = {0};
        if (python_format_string_prefix_char(c)) {
            // Only a string if a quote actually follows the prefix letters --
            // otherwise it is an identifier that happens to start with `r`.
            size_t look = lexer->pos;
            while (look < lexer->src.len && python_format_string_prefix_char(lexer->src.ptr[look]) &&
                   look - lexer->pos < 2) {
                look++;
            }
            if (look < lexer->src.len && (lexer->src.ptr[look] == '"' || lexer->src.ptr[look] == '\'')) {
                if (!scan_string(lexer, &t, 0)) goto failed;
                array_push(&line->tokens, t);
                continue;
            }
        }
        if (c == '"' || c == '\'') {
            if (!scan_string(lexer, &t, 0)) goto failed;
            array_push(&line->tokens, t);
            continue;
        }
        if (ident_start(c)) {
            size_t start = lexer->pos;
            while (!at_end(lexer) && ident_cont(cur(lexer))) lexer->pos++;
            t.text = sv_sub(lexer->src, start, lexer->pos - start);
            t.kind = python_is_keyword(t.text) ? PY_FORMAT_KEYWORD : PY_FORMAT_NAME;
            t.line = lexer->line;
            array_push(&line->tokens, t);
            continue;
        }
        if (isdigit((unsigned char)(c)) != 0 ||
            (c == '.' && isdigit((unsigned char)(at(lexer, 1))) != 0 &&
             at(lexer, 1) != '\0' && !(at(lexer, 1) == '.' ))) {
            // `.5` is a float; `...` is the ellipsis operator and is matched
            // by the table below, which is tried in longest-first order.
            scan_number(lexer, &t);
            array_push(&line->tokens, t);
            continue;
        }
        bool matched = false;
        for (size_t i = 0; i < sizeof(kOperators) / sizeof(kOperators[0]); ++i) {
            StrView op = sv_from_cstr(kOperators[i]);
            size_t n = op.len;
            if (sv_starts_with(sv_tail(lexer->src, lexer->pos), op)) {
                t.kind = PY_FORMAT_OP;
                t.text = op;
                t.line = lexer->line;
                if (n == 1 && opener(t.text.ptr[0])) {
                    array_push(&brackets, t.text.ptr[0]);
                    if (brackets.len > (size_t)(MAX_NEST)) {
                        fail(lexer, "expression nests too deeply");
                        goto failed;
                    }
                } else if (n == 1 && closer(t.text.ptr[0])) {
                    if (!brackets.len ||
                        brackets.items[brackets.len - 1] != matching_opener(t.text.ptr[0])) {
                        fail_owned(lexer, str_printf("unmatched '%c'", t.text.ptr[0]));
                        goto failed;
                    }
                    --brackets.len;
                }
                lexer->pos += n;
                array_push(&line->tokens, t);
                matched = true;
                break;
            }
        }
        if (!matched) {
            fail_owned(lexer, str_printf("unexpected character '%c'", c));
            goto failed;
        }
    }
    if (brackets.len) {
        fail_owned(lexer, str_printf("unclosed '%c'", brackets.items[brackets.len - 1]));
        goto failed;
    }
    array_free(&brackets);
    return true;

failed:
    array_free(&brackets);
    return false;
}

static bool run(Lexer *lexer) {
    while (!at_end(lexer)) {
        int col = scan_indent(lexer);
        if (at_end(lexer)) break;
        if (cur(lexer) == '\n' || (cur(lexer) == '\r' && at(lexer, 1) == '\n')) {
            lexer->pos += cur(lexer) == '\r' ? 2u : 1u;
            lexer->line++;
            lexer->pending_blanks++;
            continue;
        }
        if (cur(lexer) == '\r') {  // lone CR, treat as a line end
            lexer->pos++;
            lexer->line++;
            lexer->pending_blanks++;
            continue;
        }
        if (cur(lexer) == '#') {
            // A comment-only line does not participate in the indent stack
            // (CPython's tokenizer skips it entirely), so its level is decided
            // later, from its column and its neighbours -- see AssignComment-
            // Indents. Here only the raw column is recorded.
            PythonFormatLine cl = {0};
            cl.blank_before = lexer->pending_blanks;
            cl.first_line = lexer->line;
            cl.comment_col = col;
            PythonFormatToken t = {0};
            t.kind = PY_FORMAT_COMMENT;
            t.line = lexer->line;
            size_t start = lexer->pos;
            while (!at_end(lexer) && cur(lexer) != '\n') lexer->pos++;
            t.text = sv_sub(lexer->src, start, lexer->pos - start);
            while (t.text.len && t.text.ptr[t.text.len - 1] == '\r') --t.text.len;
            array_push(&cl.tokens, t);
            array_push(&lexer->lines, cl);
            lexer->pending_blanks = 0;
            if (!at_end(lexer)) {
                lexer->pos++;
                lexer->line++;
            }
            continue;
        }
        // A real statement: reconcile the indent stack first.
        if (col > lexer->indent_stack.items[lexer->indent_stack.len - 1]) {
            array_push(&lexer->indent_stack, col);
        } else if (col < lexer->indent_stack.items[lexer->indent_stack.len - 1]) {
            while (lexer->indent_stack.len > 1 && col < lexer->indent_stack.items[lexer->indent_stack.len - 1]) {
                --lexer->indent_stack.len;
            }
            if (col != lexer->indent_stack.items[lexer->indent_stack.len - 1]) {
                return fail(lexer, "unindent does not match any outer indentation level");
            }
        }
        PythonFormatLine sl = {0};
        sl.blank_before = lexer->pending_blanks;
        sl.first_line = lexer->line;
        sl.indent = (int)(lexer->indent_stack.len) - 1;
        sl.comment_col = col;
        lexer->pending_blanks = 0;
        if (!scan_statement(lexer, &sl)) {
            array_free(&sl.tokens);
            return false;
        }
        if (sl.tokens.len) array_push(&lexer->lines, sl);
    }
    return true;
}


PythonFormatLexResult python_format_lex(StrView source) {
    Lexer lexer = {.src = source, .line = 1};
    array_push(&lexer.indent_stack, 0);
    run(&lexer);
    array_free(&lexer.indent_stack);
    return (PythonFormatLexResult){lexer.lines, lexer.error, lexer.error_line};
}

void python_format_lex_free(PythonFormatLexResult *result) {
    for (size_t i = 0; i < result->lines.len; ++i) array_free(&result->lines.items[i].tokens);
    array_free(&result->lines);
    str_free(&result->error);
    result->error_line = 0;
}
