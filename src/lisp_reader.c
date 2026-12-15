// Common Lisp standard readtable over source text. Forms are never evaluated.
#include "lisp_reader.h"

#include "lisp_reader_atoms.h"
#include "lisp_reader_scan.h"
#include "lisp_reader_tokens.h"

typedef struct Reader {
    LispReaderTree *out;
    StrView text;
    ARRAY(size_t) line_starts;
    size_t pos;
    int depth;
    int list_depth;
    int backquote;
    int suppress;  // Feature-conditional forms suppress token-level errors.
    int unclosed;
    bool recover;
    bool may_recover;
} Reader;

static int read_form(Reader *reader);
static int read_form_inner(Reader *reader);
static void skip_atmosphere(Reader *reader);
static void skip_block_comment(Reader *reader, size_t start, size_t body);
static void add_comment(Reader *reader, size_t start, size_t end, bool block);
static void reader_error(Reader *reader, size_t start, size_t end, const char *code, const char *message);
static int read_list(Reader *reader, size_t start, size_t body, LispReaderNodeKind kind);
static int read_prefix(Reader *reader, size_t start, LispReaderNodeKind kind, StrView spelling);
static int read_string(Reader *reader);
static int read_dispatch(Reader *reader);
static int read_token_form(Reader *reader);
static int make_symbol(Reader *reader, LispReaderToken *token, bool uninterned);
static int read_character(Reader *reader, size_t start);
static int read_feature(Reader *reader, size_t start, char sign);
static void make_keywords(Reader *reader, int node);
static bool is_lone_dot(Reader *reader, size_t at);
static size_t to_offset(Reader *reader, LispReaderRange range);

static LispReaderRange range_of(Reader *reader, size_t start, size_t end);

static void error_view(Reader *reader, size_t start, size_t end, const char *code, StrView message) {
    LispReaderRange range = range_of(reader, start, end < start ? start : end);
    lisp_reader_tree_add_error(reader->out, range, sv_from_cstr(code), message);
}

#define PARTS(...) (const StrView[]){__VA_ARGS__}, (sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))

static void error_parts(Reader *reader, bool soft, size_t start, size_t end, const char *code,
                        const StrView *parts, size_t count) {
    if (soft && reader->suppress > 0) return;
    Str message = {0};
    for (size_t i = 0; i < count; ++i) str_append(&message, parts[i]);
    error_view(reader, start, end, code, str_view(&message));
    str_free(&message);
}

static int read_dispatch_prefix(Reader *reader, size_t start, StrView argument, char dispatch) {
    Str spelling = str_from_cstr("#");
    str_append(&spelling, argument);
    str_push(&spelling, dispatch);
    int node = read_prefix(reader, start, LISP_READER_DISPATCH, str_view(&spelling));
    str_free(&spelling);
    return node;
}

static int dispatch_radix(StrView argument) {
    int radix = 0;
    for (size_t i = 0; i < argument.len; ++i) {
        radix = radix * 10 + argument.ptr[i] - '0';
        if (radix > 36) return 37;
    }
    return radix;
}

static bool bit_vector_digits(StrView raw) {
    for (size_t i = 0; i < raw.len; ++i)
        if (raw.ptr[i] != '0' && raw.ptr[i] != '1') return false;
    return true;
}

static void run(Reader *reader) {
    reader->may_recover = !lisp_reader_parens_balance(reader->text);
    // `#!/usr/bin/sbcl --script`: SBCL skips a first line that starts
    // with `#!`, and so does every script-running wrapper.
    if (sv_starts_with(reader->text, SV_LIT("#!"))) {
        size_t eol = sv_find_char(reader->text, '\n', 0);
        if (eol == SV_NPOS) eol = reader->text.len;
        add_comment(reader, 0, eol, false);
        reader->pos = eol;
    }
    for (;;) {
        skip_atmosphere(reader);
        if (reader->pos >= reader->text.len) break;
        if (reader->text.ptr[reader->pos] == ')') {
            reader_error(reader, reader->pos, reader->pos + 1, "stray-close-paren", "Unmatched `)`: there is no open form for it to close.");
            reader->pos++;
            continue;
        }
        reader->recover = false;
        const int node = read_form(reader);
        lisp_reader_tree_add_root(reader->out, node);
    }
}


// --- Positions ------------------------------------------------------

static int line_of(Reader *reader, size_t offset) {
    return (int)lisp_reader_line_at(reader->line_starts.items, reader->line_starts.len, offset);
}

static LispReaderRange range_of(Reader *reader, size_t start, size_t end) {
    LispReaderRange r = {0};
    r.line = line_of(reader, start);
    r.col = (int)(start - reader->line_starts.items[r.line]);
    r.end_line = line_of(reader, end);
    r.end_col = (int)(end - reader->line_starts.items[r.end_line]);
    return r;
}

static int col_of(Reader *reader, size_t offset) {
    return (int)(offset - reader->line_starts.items[line_of(reader, offset)]);
}

// --- Output ---------------------------------------------------------

static void reader_error(Reader *reader, size_t start, size_t end, const char *code, const char *message) {
    lisp_reader_tree_add_error(reader->out, range_of(reader, start, end < start ? start : end), sv_from_cstr(code), sv_from_cstr(message));
}

/** @brief Records a token-level error, unless inside a feature-conditional form (read as if suppressed). */
static void soft_error(Reader *reader, size_t start, size_t end, const char *code, const char *message) {
    if (reader->suppress > 0) return;
    reader_error(reader, start, end, code, message);
}

static void add_comment(Reader *reader, size_t start, size_t end, bool block) {
    lisp_reader_tree_add_comment(reader->out, range_of(reader, start, end), sv_sub(reader->text, start, end - start), block);
}

static int new_node(Reader *reader, LispReaderNodeKind kind, size_t start, size_t end) {
    return lisp_reader_tree_add_node(reader->out, kind, range_of(reader, start, end));
}

static LispReaderNode *node_at(Reader *reader, int index) { return &reader->out->nodes.items[(size_t)(index)]; }

static void set_end(Reader *reader, int node, size_t end) {
    const LispReaderRange r = range_of(reader, end, end);
    node_at(reader, node)->range.end_line = r.line;
    node_at(reader, node)->range.end_col = r.col;
}

static void add_kid(Reader *reader, int parent, int kid) {
    lisp_reader_tree_add_child(reader->out, parent, kid);
}

// --- Atmosphere -----------------------------------------------------

/** @brief Skips whitespace, `;` comments and `#|...|#` comments, recording the comments. */
static void skip_atmosphere(Reader *reader) {
    while (reader->pos < reader->text.len) {
        const char c = reader->text.ptr[reader->pos];
        if (lisp_reader_is_whitespace(c)) {
            reader->pos++;
        } else if (c == ';') {
            size_t eol = sv_find_char(reader->text, '\n', reader->pos);
            if (eol == SV_NPOS) eol = reader->text.len;
            add_comment(reader, reader->pos, eol, false);
            reader->pos = eol;
        } else if (c == '#' && reader->pos + 1 < reader->text.len && reader->text.ptr[reader->pos + 1] == '|') {
            skip_block_comment(reader, reader->pos, reader->pos + 2);
        } else {
            return;
        }
    }
}

/** @brief Skips one (nestable) `#| ... |#` comment that starts at `start` and whose body starts at `body`. */
static void skip_block_comment(Reader *reader, size_t start, size_t body) {
    bool closed = false;
    reader->pos = lisp_reader_block_comment_end(reader->text, body, &closed);
    add_comment(reader, start, reader->pos, true);
    if (!closed) {
        reader_error(reader, start, start + 2, "unterminated-comment",
              "This `#|` comment is never closed with `|#`, so the rest of the file is comment.");
    }
}

// --- Forms ----------------------------------------------------------

/**
 * @brief Reads one form at reader->pos (which is at a non-atmosphere character other than `)`).
 * @return the node, or -1 when nothing could be read (the error is already recorded)
 */
static int read_form(Reader *reader) {
    if (reader->depth >= LISP_READER_MAX_NESTING) {
        const size_t start = reader->pos;
        reader->pos = lisp_reader_skip_raw_form(reader->text, reader->pos);
        Str message = str_printf("This form nests more than %d levels deep; it is not analyzed past that point.",
                                 LISP_READER_MAX_NESTING);
        error_view(reader, start, start < reader->text.len ? start + 1 : reader->text.len, "too-deep", str_view(&message));
        str_free(&message);
        return new_node(reader, LISP_READER_ERROR, start, reader->pos);
    }
    reader->depth++;
    const int node = read_form_inner(reader);
    reader->depth--;
    return node;
}

static int read_form_inner(Reader *reader) {
    const size_t start = reader->pos;
    const char c = reader->text.ptr[reader->pos];
    switch (c) {
        case '(': return read_list(reader, start, start + 1, LISP_READER_LIST);
        case '\'': reader->pos++; return read_prefix(reader, start, LISP_READER_QUOTE, SV_LIT("'"));
        case '`': {
            reader->pos++;
            reader->backquote++;
            const int n = read_prefix(reader, start, LISP_READER_BACKQUOTE, SV_LIT("`"));
            reader->backquote--;
            return n;
        }
        case ',': {
            reader->pos++;
            LispReaderNodeKind kind = LISP_READER_UNQUOTE;
            char spelling_bytes[2] = {','};
            if (reader->pos < reader->text.len && (reader->text.ptr[reader->pos] == '@' || reader->text.ptr[reader->pos] == '.')) {
                spelling_bytes[1] = reader->text.ptr[reader->pos];
                kind = LISP_READER_SPLICE;
                reader->pos++;
            }
            StrView spelling = sv_make(spelling_bytes, reader->pos - start);
            if (reader->backquote == 0) {
                error_parts(reader, true, start, reader->pos, "comma-outside-backquote",
                            PARTS(SV_LIT("`"), spelling,
                                  SV_LIT("` outside a backquote: the reader rejects a comma anywhere else.")));
            }
            const int saved = reader->backquote;
            reader->backquote = reader->backquote > 0 ? reader->backquote - 1 : 0;
            const int n = read_prefix(reader, start, kind, spelling);
            reader->backquote = saved;
            return n;
        }
        case '"': return read_string(reader);
        case '#': return read_dispatch(reader);
        default: return read_token_form(reader);
    }
}

/** @brief Reads the operand of a prefix (`'`, `` ` ``, `,`, `#'`, `#.`, `#P`, ...) and wraps it. */
static int read_prefix(Reader *reader, size_t start, LispReaderNodeKind kind, StrView spelling) {
    const int node = new_node(reader, kind, start, reader->pos);
    str_set(&node_at(reader, node)->text, spelling);
    skip_atmosphere(reader);
    if (reader->pos >= reader->text.len || reader->text.ptr[reader->pos] == ')') {
        StrView reason = reader->pos >= reader->text.len ? SV_LIT("the file ends here.") : SV_LIT("a `)` follows.");
        error_parts(reader, false, start, start + spelling.len, "missing-form",
                    PARTS(SV_LIT("`"), spelling, SV_LIT("` must be followed by a form, but "), reason));
        return node;
    }
    const int operand = read_form(reader);
    add_kid(reader, node, operand);
    set_end(reader, node, reader->pos);
    return node;
}

/** @brief Reads a list or vector whose open paren occupies [start, body). */
static int read_list(Reader *reader, size_t start, size_t body, LispReaderNodeKind kind) {
    const int node = new_node(reader, kind, start, body);
    reader->pos = body;
    reader->list_depth++;
    bool after_dot = false;
    int forms_after_dot = 0;
    bool closed = false;
    for (;;) {
        skip_atmosphere(reader);
        if (reader->pos >= reader->text.len) break;
        const char c = reader->text.ptr[reader->pos];
        if (c == ')') {
            reader->pos++;
            closed = true;
            break;
        }
        // Recovery: a top-level definition written at column 0 while a
        // form is still open almost always means the form above it is
        // missing its close parens. Ending the open forms here keeps
        // one forgotten `)` from swallowing the rest of the file --
        // which is what every structural answer below depends on
        // while the user is mid-edit.
        if (reader->may_recover && c == '(' && col_of(reader, reader->pos) == 0 && lisp_reader_definition_head(reader->text, reader->pos + 1)) {
            reader->recover = true;
            break;
        }
        if (c == '.' && is_lone_dot(reader, reader->pos)) {
            const size_t dot = reader->pos;
            reader->pos++;
            if (node_at(reader, node)->kids.len == 0 || after_dot || kind != LISP_READER_LIST) {
                soft_error(reader, dot, dot + 1, "bad-dot", "A consing dot must follow at least one element of a list.");
            } else {
                after_dot = true;
                node_at(reader, node)->dotted = true;
            }
            continue;
        }
        const int kid = read_form(reader);
        add_kid(reader, node, kid);
        // `. #+a (x) #-a ()`: only one of those exists on any platform.
        if (after_dot && kid >= 0 && node_at(reader, kid)->kind != LISP_READER_FEATURE) {
            forms_after_dot++;
            if (forms_after_dot == 2) {
                soft_error(reader, to_offset(reader, node_at(reader, kid)->range), reader->pos, "bad-dot",
                          "Only one form may follow a consing dot.");
            }
        }
        if (reader->recover) break;
    }
    reader->list_depth--;
    set_end(reader, node, reader->pos);
    bool dot_has_feature = false;
    for (size_t i = 0; i < node_at(reader, node)->kids.len; ++i) {
        const int kid = node_at(reader, node)->kids.items[i];
        if (node_at(reader, kid)->kind == LISP_READER_FEATURE) dot_has_feature = true;
    }
    if (after_dot && forms_after_dot == 0 && closed && !dot_has_feature) {
        soft_error(reader, start, reader->pos, "bad-dot", "A consing dot must be followed by exactly one form.");
    }
    if (!closed) {
        reader->unclosed++;
        if (reader->list_depth == 0) {
            Str message = reader->unclosed == 1
                ? str_from_cstr("This form is never closed: a `)` is missing")
                : str_printf("This form is never closed: %d `)` are missing", reader->unclosed);
            if (reader->recover) {
                str_appendf(&message, " before the next top-level definition (line %d).", line_of(reader, reader->pos) + 1);
            } else {
                str_append_cstr(&message, " before the end of the file.");
            }
            error_view(reader, start, start + 1, "unbalanced-paren", str_view(&message));
            str_free(&message);
            reader->unclosed = 0;
        }
    }
    return node;
}

static size_t to_offset(Reader *reader, LispReaderRange r) {
    return reader->line_starts.items[(size_t)(r.line)] + (size_t)(r.col);
}

/** @brief Reports whether the `.` at `at` is a token on its own (the consing dot). */
static bool is_lone_dot(Reader *reader, size_t at) {
    const size_t next = at + 1;
    return next >= reader->text.len || lisp_reader_is_whitespace(reader->text.ptr[next]) || lisp_reader_is_terminating(reader->text.ptr[next]);
}

static int read_string(Reader *reader) {
    const size_t start = reader->pos;
    LispReaderString value = lisp_reader_read_string(reader->text, start);
    reader->pos = value.end;
    const int node = new_node(reader, LISP_READER_STRING, start, reader->pos);
    str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, reader->pos - start));
    node_at(reader, node)->name = value.value;
    if (!value.closed) {
        reader_error(reader, start, start + 1, "unterminated-string",
              "This string is never closed, so the rest of the file is part of it.");
    }
    return node;
}

// --- Tokens ---------------------------------------------------------

static LispReaderToken scan_token(Reader *reader) {
    LispReaderToken token = lisp_reader_scan_token(reader->text, reader->pos);
    reader->pos = token.end;
    if (token.pending_escape != SV_NPOS) {
        reader_error(reader, token.pending_escape, token.pending_escape + 1, "unterminated-escape",
              "This `|` escape is never closed, so the rest of the file is part of one symbol name.");
    }
    return token;
}

/** @brief Reads a token at reader->pos and interprets it as a number or a symbol. */
static int read_token_form(Reader *reader) {
    LispReaderToken t = scan_token(reader);
    if (t.end == t.start) {
        // Defensive: a character that starts no token. Consume it so
        // the read always makes progress.
        reader->pos++;
        const int node = new_node(reader, LISP_READER_ERROR, t.start, reader->pos);
        str_set(&node_at(reader, node)->text, sv_sub(reader->text, t.start, 1));
        str_free(&t.canonical);
        return node;
    }
    if (!t.escaped) {
        bool all_dots = true;
        for (size_t i = 0; i < t.raw.len; ++i) {
            if (t.raw.ptr[i] != '.') all_dots = false;
        }
        if (all_dots) {
            soft_error(reader, t.start, t.end, "bad-dot",
                      t.raw.len == 1 ? "A consing dot is only allowed inside a list, after an element."
                                        : "A token made only of dots is not valid Lisp syntax.");
            const int node = new_node(reader, LISP_READER_ERROR, t.start, t.end);
            str_set(&node_at(reader, node)->text, t.raw);
            str_free(&t.canonical);
            return node;
        }
        if (lisp_reader_is_number(t.raw)) {
            const int node = new_node(reader, LISP_READER_NUMBER, t.start, t.end);
            str_set(&node_at(reader, node)->text, t.raw);
            const size_t slash = sv_find_char(t.raw, '/', 0);
            if (slash != SV_NPOS && sv_find_any(sv_tail(t.raw, slash + 1), "123456789", 0) == SV_NPOS) {
                soft_error(reader, t.start, t.end, "bad-number", "A ratio with a zero denominator cannot be read.");
            }
            str_free(&t.canonical);
            return node;
        }
    }
    return make_symbol(reader, &t, false);
}

/** @brief Builds a symbol node from a scanned token, splitting off any package prefix. */
static int make_symbol(Reader *reader, LispReaderToken *token, bool uninterned) {
    const LispReaderToken t = *token;
    const int node = new_node(reader, LISP_READER_SYMBOL, uninterned ? t.start - 2 : t.start, t.end);
    LispReaderNode *n = node_at(reader, node);
    if (uninterned) str_append_cstr(&n->text, "#:");
    str_append(&n->text, t.raw);
    n->escaped = t.escaped;
    n->uninterned = uninterned;
    n->name_col = col_of(reader, t.start);
    if (t.colon_count == 0) {
        str_set(&n->name, str_view(&t.canonical));
        str_free(&token->canonical);
        return node;
    }
    if (uninterned) {
        str_set(&n->name, str_view(&t.canonical));
        soft_error(reader, t.start, t.end, "bad-symbol", "An uninterned symbol (`#:`) cannot carry a package prefix.");
        str_free(&token->canonical);
        return node;
    }
    const size_t first = t.first_colon;
    const bool double_colon = t.colon_count == 2 && t.second_colon == first + 1;
    if (t.colon_count > 2 || (t.colon_count == 2 && !double_colon)) {
        str_set(&n->name, str_view(&t.canonical));
        error_parts(reader, true, t.start, t.end, "bad-symbol",
                    PARTS(SV_LIT("Too many package markers in `"), t.raw, SV_LIT("`.")));
        str_free(&token->canonical);
        return node;
    }
    const size_t name_start = first + (double_colon ? 2 : 1);
    size_t after = reader->pos;
    while (after < reader->text.len && lisp_reader_is_whitespace(reader->text.ptr[after])) after++;
    if (name_start >= t.canonical.len && first > 0 && after < reader->text.len && reader->text.ptr[after] == '(') {
        reader->pos = after;
        // SBCL's `sb-kernel::(form ...)`: the form is read with that
        // package current. Kept as a prefix over the form.
        n->kind = LISP_READER_DISPATCH;
        str_set(&n->text, t.raw);
        str_clear(&n->name);
        const int form = read_form(reader);
        add_kid(reader, node, form);
        set_end(reader, node, reader->pos);
        str_free(&token->canonical);
        return node;
    }
    if (name_start >= t.canonical.len) {
        str_set(&n->name, sv_sub(str_view(&t.canonical), 0, first));
        error_parts(reader, true, t.start, t.end, "bad-symbol",
                    PARTS(SV_LIT("`"), t.raw, SV_LIT("` has a package prefix but no symbol name.")));
        str_free(&token->canonical);
        return node;
    }
    str_set(&n->name, sv_tail(str_view(&t.canonical), name_start));
    if (first == 0) {
        str_set(&n->package, sv_from_cstr("KEYWORD"));
    } else {
        str_set(&n->package, sv_sub(str_view(&t.canonical), 0, first));
        n->internal = double_colon;
    }
    const size_t raw_i = lisp_reader_symbol_name_offset(t.raw, name_start);
    n->name_col = col_of(reader, t.start + raw_i);
    str_free(&token->canonical);
    return node;
}

// --- Dispatch macros (#) ----------------------------------------------

static int read_dispatch(Reader *reader) {
    const size_t start = reader->pos;
    reader->pos++;
    const size_t argument_start = reader->pos;
    while (reader->pos < reader->text.len && lisp_reader_is_digit(reader->text.ptr[reader->pos])) ++reader->pos;
    StrView numarg = sv_sub(reader->text, argument_start, reader->pos - argument_start);
    if (reader->pos >= reader->text.len) {
        reader_error(reader, start, reader->pos, "unknown-dispatch", "The file ends in the middle of a `#` dispatch macro.");
        const int node = new_node(reader, LISP_READER_ERROR, start, reader->pos);
        str_set(&node_at(reader, node)->text, sv_tail(reader->text, start));
        return node;
    }
    const char sub = reader->text.ptr[reader->pos];
    const char up = lisp_reader_upcase_ascii(sub);
    switch (up) {
        case '\\': return read_character(reader, start);
        case '\'': reader->pos++; return read_prefix(reader, start, LISP_READER_FUNCTION, SV_LIT("#'"));
        case '(': return read_list(reader, start, reader->pos + 1, LISP_READER_VECTOR);
        case '.': reader->pos++; return read_prefix(reader, start, LISP_READER_READ_EVAL, SV_LIT("#."));
        case ':': {
            reader->pos++;
            LispReaderToken t = scan_token(reader);
            if (t.end == t.start) {
                soft_error(reader, start, reader->pos, "bad-symbol", "`#:` must be followed by a symbol name.");
            }
            return make_symbol(reader, &t, true);
        }
        case '*': {
            reader->pos++;
            LispReaderToken t = scan_token(reader);
            const int node = new_node(reader, LISP_READER_BIT_VECTOR, start, t.end);
            str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, t.end - start));
            if (!bit_vector_digits(t.raw)) {
                soft_error(reader, start, t.end, "bad-number", "A bit vector (`#*`) may only contain 0 and 1.");
            }
            str_free(&t.canonical);
            return node;
        }
        case 'B':
        case 'O':
        case 'X':
        case 'R': {
            int radix = up == 'B' ? 2 : (up == 'O' ? 8 : 16);
            if (up == 'R') {
                radix = dispatch_radix(numarg);
                if (radix < 2 || radix > 36) {
                    soft_error(reader, start, reader->pos + 1, "bad-number", "`#r` needs a radix from 2 to 36, as in `#36rZZ`.");
                    radix = 36;
                }
            }
            reader->pos++;
            LispReaderToken t = scan_token(reader);
            const int node = new_node(reader, LISP_READER_NUMBER, start, t.end);
            str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, t.end - start));
            bool zero_den = false;
            if (t.escaped || !lisp_reader_is_rational(t.raw, radix, &zero_den)) {
                Str suffix = str_printf("` is not a rational number in radix %d.", radix);
                error_parts(reader, true, start, t.end, "bad-number",
                            PARTS(SV_LIT("`"), str_view(&node_at(reader, node)->text), str_view(&suffix)));
                str_free(&suffix);
            } else if (zero_den) {
                soft_error(reader, start, t.end, "bad-number", "A ratio with a zero denominator cannot be read.");
            }
            str_free(&t.canonical);
            return node;
        }
        case 'C':
        case 'A':
        case 'S':
        case 'P': {
            reader->pos++;
            return read_dispatch_prefix(reader, start, numarg, up);
        }
        case '=': {
            reader->pos++;
            if (!numarg.len) {
                soft_error(reader, start, reader->pos, "unknown-dispatch", "`#=` needs a label number, as in `#1=`.");
            }
            return read_dispatch_prefix(reader, start, numarg, '=');
        }
        case '#': {
            reader->pos++;
            const int node = new_node(reader, LISP_READER_LABEL_REF, start, reader->pos);
            str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, reader->pos - start));
            if (!numarg.len) {
                soft_error(reader, start, reader->pos, "unknown-dispatch", "`##` needs a label number, as in `#1#`.");
            }
            return node;
        }
        case '+':
        case '-': return read_feature(reader, start, sub);
        case '|': {
            // `#|` reached here only after a numeric argument (`#1|`),
            // which the standard leaves undefined; treat it as a comment.
            skip_block_comment(reader, start, reader->pos + 1);
            skip_atmosphere(reader);
            if (reader->pos >= reader->text.len || reader->text.ptr[reader->pos] == ')') {
                const int node = new_node(reader, LISP_READER_ERROR, start, reader->pos);
                return node;
            }
            return read_form(reader);
        }
        case '_':
        case '$': {
            // Clozure CL's own reader macros for foreign names (`#_malloc`,
            // `#$O_RDONLY`), part of that implementation's standard
            // readtable: read the name, raise nothing.
            reader->pos++;
            LispReaderToken t = scan_token(reader);
            const int node = new_node(reader, LISP_READER_ERROR, start, t.end);
            str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, t.end - start));
            str_free(&t.canonical);
            return node;
        }
        case '<': {
            reader->pos++;
            soft_error(reader, start, reader->pos, "unreadable-object",
                      "`#<` is how unreadable objects print; the reader always rejects it.");
            const int node = new_node(reader, LISP_READER_ERROR, start, reader->pos);
            str_set(&node_at(reader, node)->text, sv_from_cstr("#<"));
            return node;
        }
        default: break;
    }
    // Unknown, or one the standard reserves (`#)`, `#` + whitespace,
    // `#!`, `#[`, `#{`, `#?` ...): consume the subchar so the read
    // makes progress, unless it is a delimiter the enclosing form needs.
    // A terminating macro character (`#"..."`, ABCL's Java syntax) is
    // left for the normal reader, so the structure around it survives.
    if (sub != ')' && !lisp_reader_is_whitespace(sub) && !lisp_reader_is_terminating(sub)) reader->pos += lisp_reader_utf8_width((unsigned char)(sub));
    size_t end = reader->pos > start ? reader->pos : start + 1;
    if (lisp_reader_is_whitespace(sub) || sub == ')') {
        soft_error(reader, start, end, "unknown-dispatch", "`#` must be followed by a dispatch character.");
    } else {
        error_parts(reader, true, start, end, "unknown-dispatch",
                    PARTS(SV_LIT("`#"), sv_make(&sub, 1),
                          SV_LIT("` is not a standard dispatch macro; this file would need a readtable that defines it.")));
    }
    const int node = new_node(reader, LISP_READER_ERROR, start, reader->pos);
    str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, reader->pos - start));
    return node;
}

static int read_character(Reader *reader, size_t start) {
    reader->pos++;  // past the backslash
    if (reader->pos >= reader->text.len) {
        reader_error(reader, start, reader->pos, "missing-form", "`#\\` must be followed by a character.");
        const int node = new_node(reader, LISP_READER_CHARACTER, start, reader->pos);
        str_set(&node_at(reader, node)->text, sv_tail(reader->text, start));
        return node;
    }
    // The first character is taken whatever it is -- `#\(`, `#\ `
    // and `#\;` are all characters -- and any constituents after it
    // make the whole thing a character *name*.
    const size_t name_start = reader->pos;
    reader->pos += lisp_reader_utf8_width((unsigned char)(reader->text.ptr[reader->pos]));
    reader->pos = reader->pos < reader->text.len ? reader->pos : reader->text.len;
    while (reader->pos < reader->text.len && !lisp_reader_is_whitespace(reader->text.ptr[reader->pos]) && !lisp_reader_is_terminating(reader->text.ptr[reader->pos])) reader->pos++;
    const int node = new_node(reader, LISP_READER_CHARACTER, start, reader->pos);
    str_set(&node_at(reader, node)->text, sv_sub(reader->text, start, reader->pos - start));
    const StrView name = sv_sub(reader->text, name_start, reader->pos - name_start);
    const size_t first_len = lisp_reader_utf8_width((unsigned char)(name.ptr[0]));
    if (name.len > first_len) {
        const char *near = lisp_reader_character_suggestion(name);
        if (near) {
            Str proper = str_from_cstr(near);
            for (size_t i = 1; i < proper.len; ++i) proper.ptr[i] = (char)(proper.ptr[i] - 'A' + 'a');
            error_parts(reader, true, start, reader->pos, "unknown-character-name",
                        PARTS(SV_LIT("`#\\"), name, SV_LIT("` is not a character name; did you mean `#\\"),
                              str_view(&proper), SV_LIT("`?")));
            str_free(&proper);
        }
    }
    return node;
}

static int read_feature(Reader *reader, size_t start, char sign) {
    reader->pos++;
    const int node = new_node(reader, LISP_READER_FEATURE, start, reader->pos);
    str_set(&node_at(reader, node)->text, sv_from_cstr(sign == '+' ? "#+" : "#-"));
    skip_atmosphere(reader);
    if (reader->pos >= reader->text.len || reader->text.ptr[reader->pos] == ')') {
        error_parts(reader, false, start, reader->pos, "missing-form",
                    PARTS(SV_LIT("`"), str_view(&node_at(reader, node)->text), SV_LIT("` must be followed by a feature expression->")));
        return node;
    }
    // The feature expression is read in the keyword package: a bare
    // `sbcl` there is `:sbcl`.
    reader->suppress++;
    const int feature = read_form(reader);
    reader->suppress--;
    make_keywords(reader, feature);
    add_kid(reader, node, feature);
    if (reader->recover) return node;
    skip_atmosphere(reader);
    if (reader->pos >= reader->text.len || reader->text.ptr[reader->pos] == ')') {
        error_parts(reader, false, start, reader->pos, "missing-form",
                    PARTS(SV_LIT("`"), str_view(&node_at(reader, node)->text),
                          SV_LIT("` must be followed by a feature expression and then a form.")));
        set_end(reader, node, reader->pos);
        return node;
    }
    // A form that is read with *read-suppress* on whenever the feature
    // test fails -- which, from source alone, it may. Errors that the
    // suppressed reader would not raise are not raised here either.
    reader->suppress++;
    const int form = read_form(reader);
    reader->suppress--;
    if (form >= 0) node_at(reader, form)->conditional = true;
    add_kid(reader, node, form);
    set_end(reader, node, reader->pos);
    return node;
}

/** @brief Interprets every unqualified symbol inside a feature expression as a keyword. */
static void make_keywords(Reader *reader, int node) {
    if (node < 0) return;
    LispReaderNode *n = node_at(reader, node);
    if (n->kind == LISP_READER_SYMBOL && !n->package.len && !n->uninterned) str_set(&n->package, sv_from_cstr("KEYWORD"));
    const LispReaderIndices kids = n->kids;
    for (size_t i = 0; i < kids.len; ++i) {
        int kid = kids.items[i];
        make_keywords(reader, kid);
    }
}

LispReaderTree lisp_reader_read(const StrView *lines, size_t count) {
    LispReaderTree tree = {0};
    Reader reader = {.out = &tree};
    Str text = {0};
    for (size_t i = 0; i < count; ++i) {
        array_push(&reader.line_starts, text.len);
        str_append(&text, lines[i]);
        if (i + 1 < count) str_push(&text, '\n');
    }
    if (!reader.line_starts.len) array_push(&reader.line_starts, 0);
    reader.text = str_view(&text);
    run(&reader);
    array_free(&reader.line_starts);
    str_free(&text);
    return tree;
}

bool lisp_reader_range_contains(LispReaderRange range, int line, int col) {
    if (line < range.line || line > range.end_line) return false;
    if (line == range.line && col < range.col) return false;
    if (line == range.end_line && col >= range.end_col) return false;
    return true;
}
