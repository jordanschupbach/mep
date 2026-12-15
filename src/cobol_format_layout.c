#include "cobol_format_lines.h"

#include <ctype.h>

#include "cobol_format_render.h"

enum { FIXED_CODE_START = 7, FIXED_AREA_B = 11 };

#define WORD_SET(name, ...) \
    static bool name(StrView word) { \
        static const char *const words[] = {__VA_ARGS__}; \
        for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++) { \
            if (sv_eq_cstr(word, words[i])) return true; \
        } \
        return false; \
    }

// Statement verbs: a line starting with one starts a statement.
WORD_SET(is_verb, "ACCEPT", "ADD", "ALLOCATE", "ALTER", "CALL", "CANCEL", "CHAIN", "CLOSE", "COMMIT", "COMPUTE",
         "CONTINUE", "DELETE", "DESTROY", "DISABLE", "DISPLAY", "DIVIDE", "ENABLE", "ENTRY", "EVALUATE", "EXHIBIT",
         "EXIT", "FREE", "GENERATE", "GO", "GOBACK", "IF", "INITIALIZE", "INITIATE", "INSPECT", "INVOKE", "JSON",
         "MERGE", "MOVE", "MULTIPLY", "NEXT", "OPEN", "PERFORM", "PURGE", "RAISE", "READ", "READY", "RECEIVE",
         "RELEASE", "RESET", "RESUME", "RETURN", "REWRITE", "ROLLBACK", "SEARCH", "SEND", "SET", "SORT", "START",
         "STOP", "STRING", "SUBTRACT", "SUPPRESS", "TERMINATE", "TRANSFORM", "UNLOCK", "UNSTRING", "USE", "VALIDATE",
         "WRITE", "XML")
// The verbs whose statements have an END-<verb> terminator (and so may have conditional phrases).
WORD_SET(has_end, "ACCEPT", "ADD", "CALL", "COMPUTE", "DELETE", "DISPLAY", "DIVIDE", "EVALUATE", "MULTIPLY", "READ",
         "RETURN", "REWRITE", "SEARCH", "START", "STRING", "SUBTRACT", "UNSTRING", "WRITE", "JSON", "XML")
WORD_SET(is_id_paragraph, "PROGRAM-ID", "FUNCTION-ID", "CLASS-ID", "METHOD-ID", "INTERFACE-ID", "FACTORY", "OBJECT",
         "OPTIONS", "AUTHOR", "INSTALLATION", "DATE-WRITTEN", "DATE-COMPILED", "SECURITY", "REMARKS")
WORD_SET(is_comment_entry_paragraph, "AUTHOR", "INSTALLATION", "DATE-WRITTEN", "DATE-COMPILED", "SECURITY", "REMARKS")
WORD_SET(is_env_paragraph, "SOURCE-COMPUTER", "OBJECT-COMPUTER", "SPECIAL-NAMES", "REPOSITORY", "FILE-CONTROL",
         "I-O-CONTROL")
WORD_SET(is_env_section, "CONFIGURATION", "INPUT-OUTPUT")
WORD_SET(is_data_section, "FILE", "WORKING-STORAGE", "LOCAL-STORAGE", "LINKAGE", "REPORT", "SCREEN", "COMMUNICATION")
WORD_SET(is_file_description, "FD", "SD", "RD", "CD")
WORD_SET(is_endable, "PROGRAM", "FUNCTION", "METHOD", "CLASS", "FACTORY", "OBJECT", "INTERFACE")

// What can stand after `END` for it to be the AT END phrase rather than END PROGRAM and the like.
static bool ends_unit(StrView w) { return is_endable(w) || sv_eq_cstr(w, "DECLARATIVES"); }

typedef enum Phrase {
    PHRASE_NONE, PHRASE_AT_END, PHRASE_END_OF_PAGE, PHRASE_INVALID,
    PHRASE_SIZE_ERROR, PHRASE_EXCEPTION, PHRASE_OVERFLOW,
} Phrase;

typedef enum Div { DIV_NONE, DIV_IDENT, DIV_ENV, DIV_DATA, DIV_PROC } Div;
typedef enum Skip { SKIP_NONE, SKIP_COPY, SKIP_REPLACE, SKIP_EXEC } Skip;

typedef enum ScopeKind { SCOPE_IF, SCOPE_PERFORM, SCOPE_STMT } ScopeKind;

typedef struct Scope {
    ScopeKind kind;
    StrView verb;
    int depth;
    bool phrase;
} Scope;

typedef struct Walker {
    CobolFmtLines *lines;
    int indent;
    size_t row;
    Div div;
    Skip skip;
    bool open;
    bool after_period;
    bool comment_entry;
    int ref_orig, ref_new;
    ARRAY(int) levels;
    int item_depth;
    ARRAY(Scope) stack;
} Walker;

static void end_sentence(Walker *walker);
static int level_depth(Walker *walker, int level);
static bool inline_perform(const CobolFmtLine *l, size_t i);
static StrView next_line_word(const Walker *walker);

static void set_depth(int *depth, int value) {
    if (depth) *depth = value;
}

static int level_number(StrView word) {
    int value = 0;
    for (size_t i = 0; i < word.len; i++) value = value * 10 + word.ptr[i] - '0';
    return value;
}

static bool all_digits(StrView word) {
    if (!word.len) return false;
    for (size_t i = 0; i < word.len; i++) {
        if (!isdigit((unsigned char)word.ptr[i])) return false;
    }
    return true;
}

static bool accepts_phrase(StrView verb, Phrase p) {
    switch (p) {
        case PHRASE_AT_END:
            return sv_eq_cstr(verb, "READ") || sv_eq_cstr(verb, "RETURN") || sv_eq_cstr(verb, "SEARCH");
        case PHRASE_END_OF_PAGE:
            return sv_eq_cstr(verb, "WRITE");
        case PHRASE_INVALID:
            return sv_eq_cstr(verb, "READ") || sv_eq_cstr(verb, "WRITE") || sv_eq_cstr(verb, "REWRITE") || sv_eq_cstr(verb, "DELETE") || sv_eq_cstr(verb, "START");
        case PHRASE_SIZE_ERROR:
            return sv_eq_cstr(verb, "ADD") || sv_eq_cstr(verb, "SUBTRACT") || sv_eq_cstr(verb, "MULTIPLY") || sv_eq_cstr(verb, "DIVIDE") || sv_eq_cstr(verb, "COMPUTE");
        case PHRASE_EXCEPTION:
            return sv_eq_cstr(verb, "CALL") || sv_eq_cstr(verb, "JSON") || sv_eq_cstr(verb, "XML");
        case PHRASE_OVERFLOW:
            return sv_eq_cstr(verb, "CALL") || sv_eq_cstr(verb, "STRING") || sv_eq_cstr(verb, "UNSTRING");
        case PHRASE_NONE:
            break;
    }
    return false;
}

static int area_a(const CobolFmtLine *l) { return l->format == COBOL_FORMAT_FIXED ? FIXED_CODE_START : 0; }
static int area_b(const Walker *walker, const CobolFmtLine *l) { return l->format == COBOL_FORMAT_FIXED ? FIXED_AREA_B : walker->indent; }
static int statement_col(const Walker *walker, const CobolFmtLine *l, int depth) { return area_b(walker, l) + depth * walker->indent; }

static int body_depth(const Walker *walker) {
    if (!walker->stack.len) return 0;
    const Scope *s = &array_last(&walker->stack);
    if (s->kind != SCOPE_STMT) return s->depth + 1;
    return s->phrase ? s->depth + 2 : s->depth;
}

static void pop_stale(Walker *walker) {
    while (walker->stack.len && array_last(&walker->stack).kind == SCOPE_STMT && !array_last(&walker->stack).phrase) walker->stack.len--;
}

static void reset_layout(Walker *walker) {
    walker->stack.len = 0;
    walker->levels.len = 0;
    walker->item_depth = 0;
    walker->open = false;
    walker->comment_entry = false;
}

static StrView word_at(const CobolFmtLine *l, size_t i) {
    const StrView none = {0};
    return i < l->tokens.len && l->tokens.items[i].kind == COBOL_FMT_WORD ? str_view(&l->tokens.items[i].upper) : none;
}
static bool is_period(const CobolFmtLine *l, size_t i) { return i < l->tokens.len && l->tokens.items[i].kind == COBOL_FMT_PERIOD; }

// A conditional phrase starting at token i, and how many tokens it takes.
static Phrase phrase_at(const CobolFmtLine *l, size_t i, size_t *len) {
    size_t k = i;
    if (sv_eq_cstr(word_at(l, k), "NOT")) k++;
    StrView w = word_at(l, k);
    Phrase p = PHRASE_NONE;
    size_t n = 0;
    if (sv_eq_cstr(w, "AT") || sv_eq_cstr(w, "END") || sv_eq_cstr(w, "END-OF-PAGE") || sv_eq_cstr(w, "EOP")) {
        size_t m = k;
        if (sv_eq_cstr(w, "AT")) m++;
        StrView v = word_at(l, m);
        if (sv_eq_cstr(v, "END") && !ends_unit(word_at(l, m + 1))) {
            p = PHRASE_AT_END;
            n = m + 1 - i;
        } else if (sv_eq_cstr(v, "END-OF-PAGE") || sv_eq_cstr(v, "EOP")) {
            p = PHRASE_END_OF_PAGE;
            n = m + 1 - i;
        }
    } else if (sv_eq_cstr(w, "INVALID")) {
        p = PHRASE_INVALID;
        n = k + 1 - i + (sv_eq_cstr(word_at(l, k + 1), "KEY") ? 1 : 0);
    } else if (sv_eq_cstr(w, "ON") || sv_eq_cstr(w, "SIZE") || sv_eq_cstr(w, "EXCEPTION") || sv_eq_cstr(w, "OVERFLOW")) {
        size_t m = k;
        if (sv_eq_cstr(w, "ON")) m++;
        StrView v = word_at(l, m);
        if (sv_eq_cstr(v, "SIZE") && sv_eq_cstr(word_at(l, m + 1), "ERROR")) {
            p = PHRASE_SIZE_ERROR;
            n = m + 2 - i;
        } else if (sv_eq_cstr(v, "EXCEPTION")) {
            p = PHRASE_EXCEPTION;
            n = m + 1 - i;
        } else if (sv_eq_cstr(v, "OVERFLOW")) {
            p = PHRASE_OVERFLOW;
            n = m + 1 - i;
        }
    }
    *len = n;
    return p;
}

// The innermost matching scope, or -1. A statement can match by verb or phrase.
static int find_scope(const Walker *walker, ScopeKind kind, StrView verb, StrView other, Phrase phrase) {
    for (size_t j = walker->stack.len; j-- > 0;) {
        const Scope *scope = &walker->stack.items[j];
        if (scope->kind != kind) continue;
        if (kind != SCOPE_STMT || sv_eq(scope->verb, verb) ||
            (other.len && sv_eq(scope->verb, other)) || (phrase != PHRASE_NONE && accepts_phrase(scope->verb, phrase))) {
            return (int)j;
        }
    }
    return -1;
}

// Applies token i (and any it consumes) to the scopes. When `depth` is given, the depth the
// line goes at if it starts with this token: the scopes it closes are closed first, those it
// opens are opened after. -1 means the line continues a statement.
static size_t apply_token(Walker *walker, const CobolFmtLine *l, size_t i, int *depth) {
    const CobolFmtToken *t = &l->tokens.items[i];
    if (walker->skip != SKIP_NONE) {
        set_depth(depth, -1);
        if (walker->skip == SKIP_EXEC) {
            if (sv_eq_cstr(str_view(&t->upper), "END-EXEC")) walker->skip = SKIP_NONE;
        } else if (t->kind == COBOL_FMT_PERIOD) {
            // COPY's period also ends the sentence it stands in; REPLACE's ends only itself.
            if (walker->skip == SKIP_COPY) end_sentence(walker);
            walker->skip = SKIP_NONE;
        }
        return i + 1;
    }
    if (t->kind == COBOL_FMT_PERIOD) {
        set_depth(depth, 0);
        end_sentence(walker);
        return i + 1;
    }
    StrView w = str_view(&t->upper);
    if (t->kind != COBOL_FMT_WORD) {
        walker->open = true;
        set_depth(depth, -1);
        return i + 1;
    }
    if (sv_eq_cstr(w, "COPY")) {
        walker->skip = SKIP_COPY;
        set_depth(depth, -1);
        return i + 1;
    }
    if (sv_eq_cstr(w, "REPLACE")) {
        walker->skip = SKIP_REPLACE;
        set_depth(depth, -1);
        return i + 1;
    }
    if (sv_eq_cstr(w, "EXEC") || sv_eq_cstr(w, "EXECUTE")) {
        walker->skip = SKIP_EXEC;
        set_depth(depth, -1);
        return i + 1;
    }
    walker->open = true;
    if (walker->div != DIV_PROC) {
        if (walker->div == DIV_DATA && (i == 0 || is_period(l, i - 1) || walker->after_period)) {
            if (all_digits(w) && w.len <= 2) level_depth(walker, level_number(w));
            if (is_file_description(w)) {
                walker->levels.len = 0;
                walker->item_depth = 0;
            }
        }
        walker->after_period = false;
        set_depth(depth, -1);
        return i + 1;
    }
    if (sv_eq_cstr(w, "FUNCTION")) {  // the function's name is no verb
        set_depth(depth, -1);
        return i + 2;
    }
    if (sv_eq_cstr(w, "ELSE")) {
        const int j = find_scope(walker, SCOPE_IF, (StrView){0}, (StrView){0}, PHRASE_NONE);
        if (j >= 0) {
            walker->stack.len = (size_t)j + 1;
            const int if_depth = array_last(&walker->stack).depth;
            set_depth(depth, if_depth);
            if (sv_eq_cstr(word_at(l, i + 1), "IF")) {
                // ELSE IF: the inner IF at the outer one's depth, an else-if chain.
                array_push(&walker->stack, ((Scope){SCOPE_IF, {0}, if_depth, false}));
                i++;
            }
        } else {
            set_depth(depth, body_depth(walker));
        }
        return i + 1;
    }
    if (sv_starts_with(w, SV_LIT("END-")) && !sv_eq_cstr(w, "END-OF-PAGE")) {
        const StrView verb = sv_tail(w, 4);
        int j = -1;
        if (sv_eq_cstr(verb, "IF")) {
            j = find_scope(walker, SCOPE_IF, (StrView){0}, (StrView){0}, PHRASE_NONE);
        } else if (sv_eq_cstr(verb, "PERFORM")) {
            j = find_scope(walker, SCOPE_PERFORM, (StrView){0}, (StrView){0}, PHRASE_NONE);
        } else {
            j = find_scope(walker, SCOPE_STMT, verb, (StrView){0}, PHRASE_NONE);
        }
        if (j >= 0) {
            set_depth(depth, walker->stack.items[(size_t)j].depth);
            walker->stack.len = (size_t)j;
        } else {
            set_depth(depth, body_depth(walker));
        }
        return i + 1;
    }
    if (sv_eq_cstr(w, "WHEN")) {
        const int j = find_scope(walker, SCOPE_STMT, SV_LIT("EVALUATE"), SV_LIT("SEARCH"), PHRASE_NONE);
        if (j >= 0) {
            walker->stack.len = (size_t)j + 1;
            array_last(&walker->stack).phrase = true;
            set_depth(depth, array_last(&walker->stack).depth + 1);
        } else {
            set_depth(depth, -1);
        }
        return i + 1;
    }
    size_t len = 0;
    const Phrase p = phrase_at(l, i, &len);
    if (p != PHRASE_NONE) {
        const int j = find_scope(walker, SCOPE_STMT, (StrView){0}, (StrView){0}, p);
        if (j >= 0) {
            walker->stack.len = (size_t)j + 1;
            array_last(&walker->stack).phrase = true;
            set_depth(depth, array_last(&walker->stack).depth + 1);
            return i + len;
        }
    }
    if (is_verb(w)) {
        pop_stale(walker);
        const int d = body_depth(walker);
        set_depth(depth, d);
        if (sv_eq_cstr(w, "IF")) {
            array_push(&walker->stack, ((Scope){SCOPE_IF, {0}, d, false}));
        } else if (sv_eq_cstr(w, "PERFORM")) {
            if (inline_perform(l, i)) array_push(&walker->stack, ((Scope){SCOPE_PERFORM, {0}, d, false}));
        } else if (sv_eq_cstr(w, "EXIT")) {
            StrView n = word_at(l, i + 1);
            if (sv_eq_cstr(n, "PERFORM") || sv_eq_cstr(n, "PARAGRAPH") || sv_eq_cstr(n, "SECTION") || sv_eq_cstr(n, "PROGRAM") || sv_eq_cstr(n, "METHOD") ||
                sv_eq_cstr(n, "FUNCTION")) {
                i++;
            }
        } else if (sv_eq_cstr(w, "NEXT") && sv_eq_cstr(word_at(l, i + 1), "SENTENCE")) {
            i++;
        } else if (has_end(w)) {
            array_push(&walker->stack, ((Scope){SCOPE_STMT, w, d, false}));
        }
        return i + 1;
    }
    set_depth(depth, -1);
    return i + 1;
}

// Whether the PERFORM at token i is an inline one (a body and END-PERFORM follow) rather than a
// call of a procedure.
static bool inline_perform(const CobolFmtLine *l, size_t i) {
    if (i + 1 >= l->tokens.len) return true;
    const CobolFmtToken *n = &l->tokens.items[i + 1];
    if (n->kind == COBOL_FMT_PERIOD) return false;
    StrView w = str_view(&n->upper);
    if (sv_eq_cstr(w, "VARYING") || sv_eq_cstr(w, "UNTIL") || sv_eq_cstr(w, "WITH") || sv_eq_cstr(w, "TEST") || sv_eq_cstr(w, "FOREVER")) return true;
    return sv_eq_cstr(word_at(l, i + 2), "TIMES");
}

static void end_sentence(Walker *walker) {
    walker->stack.len = 0;
    walker->open = false;
    walker->after_period = true;
}

// The depth of a data entry of level `n` in the record's hierarchy, -1 for no level number.
static int level_depth(Walker *walker, int n) {
    if (n == 1) {
        walker->levels.len = 0;
        array_push(&walker->levels, 1);
        walker->item_depth = 0;
        return 0;
    }
    if (n >= 2 && n <= 49) {
        // A copybook of fields with no 01 of its own: they belong to a record around them.
        if (!walker->levels.len) array_push(&walker->levels, 0);
        while (walker->levels.len > 1 && array_last(&walker->levels) >= n) walker->levels.len--;
        if (array_last(&walker->levels) >= n) array_last(&walker->levels) = 0;
        const int d = (int)walker->levels.len;
        array_push(&walker->levels, n);
        walker->item_depth = d;
        return d;
    }
    if (n == 66) return 0;
    if (n == 77 || n == 78) {
        walker->levels.len = 0;
        walker->item_depth = 0;
        return 0;
    }
    if (n == 88) return walker->item_depth + 1;
    return -1;
}

// Applies the tokens from i on.
static void apply_from(Walker *walker, const CobolFmtLine *l, size_t i) {
    while (i < l->tokens.len) i = apply_token(walker, l, i, NULL);
}

// Skips a header's tokens up to and including its period, then applies the rest.
static void after_header(Walker *walker, const CobolFmtLine *l) {
    size_t i = 0;
    while (i < l->tokens.len && l->tokens.items[i].kind != COBOL_FMT_PERIOD) i++;
    if (i < l->tokens.len) {
        end_sentence(walker);
        i++;
    } else {
        walker->open = true;
    }
    apply_from(walker, l, i);
}

// The column of line l's code: >= 0, -1 for as it is, -2 for a continuation line.
static int place_line(Walker *walker, CobolFmtLine *l) {
    StrView w0 = word_at(l, 0);
    // The second word, from the next line when this one has only one: `DATA` / `DIVISION.`.
    StrView w1 = l->tokens.len == 1 ? next_line_word(walker) : word_at(l, 1);
    const bool at_start = !walker->open && walker->skip == SKIP_NONE;
    if (walker->skip != SKIP_NONE) {
        apply_from(walker, l, 0);
        return -1;
    }
    if (sv_eq_cstr(w0, "COPY") || sv_eq_cstr(w0, "REPLACE") || sv_eq_cstr(w0, "EXEC") || sv_eq_cstr(w0, "EXECUTE")) {
        apply_from(walker, l, 0);
        return -1;
    }
    // Division headers and END PROGRAM, wherever they are.
    if (sv_eq_cstr(w1, "DIVISION") && (sv_eq_cstr(w0, "IDENTIFICATION") || sv_eq_cstr(w0, "ID") || sv_eq_cstr(w0, "ENVIRONMENT") || sv_eq_cstr(w0, "DATA") ||
                             sv_eq_cstr(w0, "PROCEDURE"))) {
        // A header in Area B inside the procedure division (no END PROGRAM before it) may be
        // read as part of the procedure division where Area A is checked: left where it is.
        const bool stay = walker->div == DIV_PROC && l->format == COBOL_FORMAT_FIXED && l->first > FIXED_AREA_B - 1;
        reset_layout(walker);
        walker->div = sv_eq_cstr(w0, "ENVIRONMENT") ? DIV_ENV : sv_eq_cstr(w0, "DATA") ? DIV_DATA : sv_eq_cstr(w0, "PROCEDURE") ? DIV_PROC : DIV_IDENT;
        after_header(walker, l);
        return stay ? -1 : area_a(l);
    }
    if (sv_eq_cstr(w0, "END") && is_endable(w1)) {
        reset_layout(walker);
        walker->div = DIV_NONE;
        after_header(walker, l);
        return area_a(l);
    }
    if (walker->div == DIV_NONE) {
        if (is_id_paragraph(w0)) {
            walker->div = DIV_IDENT;
        } else if (at_start && all_digits(w0) && w0.len <= 2) {
            walker->div = DIV_DATA;  // a copybook of data entries
        } else if (is_verb(w0)) {
            walker->div = DIV_PROC;  // a copybook of statements
        } else {
            apply_from(walker, l, 0);
            return -1;
        }
    }
    switch (walker->div) {
        case DIV_IDENT:
            if (is_id_paragraph(w0) && is_period(l, 1)) {
                walker->comment_entry = is_comment_entry_paragraph(w0);
                if (walker->comment_entry) {
                    walker->open = false;
                } else {
                    after_header(walker, l);
                }
                return area_a(l);
            }
            if (!walker->comment_entry) apply_from(walker, l, 0);
            return -1;
        case DIV_ENV: {
            if ((is_env_section(w0) && sv_eq_cstr(w1, "SECTION")) || (is_env_paragraph(w0) && is_period(l, 1))) {
                after_header(walker, l);
                return area_a(l);
            }
            apply_from(walker, l, 0);
            return at_start ? area_b(walker, l) : -2;
        }
        case DIV_DATA: {
            if (is_data_section(w0) && sv_eq_cstr(w1, "SECTION")) {
                after_header(walker, l);
                walker->levels.len = 0;
                walker->item_depth = 0;
                return area_a(l);
            }
            if (!at_start) {
                apply_from(walker, l, 0);
                return -2;
            }
            if (is_file_description(w0)) {
                apply_from(walker, l, 0);
                return area_a(l);
            }
            if (all_digits(w0) && w0.len <= 2) {
                const int d = level_depth(walker, level_number(w0));
                size_t i = 1;
                walker->open = true;
                walker->after_period = false;
                apply_from(walker, l, i);
                if (d < 0) return -1;
                StrView name = word_at(l, 1);
                l->pic = l->tokens.len > 2 && l->tokens.items[1].kind == COBOL_FMT_WORD &&
                        (sv_eq_cstr(name, "FILLER") || !cobol_is_keyword(name)) &&
                        (sv_eq_cstr(word_at(l, 2), "PIC") || sv_eq_cstr(word_at(l, 2), "PICTURE"));
                return area_a(l) + d * walker->indent;
            }
            apply_from(walker, l, 0);
            return -1;
        }
        case DIV_PROC: {
            if (at_start && l->tokens.items[0].kind == COBOL_FMT_WORD) {
                const bool section = sv_eq_cstr(w1, "SECTION");
                const bool paragraph = is_period(l, 1) && !is_verb(w0) && !cobol_is_keyword(w0);
                if (section || paragraph || (sv_eq_cstr(w0, "DECLARATIVES") && is_period(l, 1)) ||
                    (sv_eq_cstr(w0, "END") && sv_eq_cstr(w1, "DECLARATIVES"))) {
                    after_header(walker, l);
                    return area_a(l);
                }
            }
            int depth = -1;
            size_t i = 0;
            const bool was_open = walker->open;
            i = apply_token(walker, l, i, &depth);
            if (depth == -1 && !was_open) {
                // Not a verb this formatter knows, at the start of a sentence: a statement.
                pop_stale(walker);
                depth = body_depth(walker);
            }
            apply_from(walker, l, i);
            return depth < 0 ? -2 : statement_col(walker, l, depth);
        }
        case DIV_NONE:
            break;
    }
    return -1;
}

// The first word of the next code line ("" when there is none).
static StrView next_line_word(const Walker *walker) {
    const StrView none = {0};
    for (size_t k = walker->row + 1; k < walker->lines->len; k++) {
        const CobolFmtLine *n = &walker->lines->items[k];
        if (n->kind == COBOL_FMT_CODE) return !n->tokens.len ? none : word_at(n, 0);
        if (n->kind != COBOL_FMT_BLANK && n->kind != COBOL_FMT_COMMENT) break;
    }
    return none;
}

void cobol_fmt_place_lines(CobolFmtLines *lines, int indent) {
    Walker state = {.lines = lines, .indent = indent};
    Walker *walker = &state;
    for (walker->row = 0; walker->row < lines->len; walker->row++) {
        CobolFmtLine *line = &lines->items[walker->row];
        if (line->kind == COBOL_FMT_CONTINUATION) {
            // A period may follow a continued literal.
            apply_from(walker, line, 0);
            continue;
        }
        if (line->kind != COBOL_FMT_CODE || !line->tokens.len) continue;
        const int column = place_line(walker, line);
        line->col = column;
        if (column == -2) {
            const int offset = line->first - walker->ref_orig;
            const int min_offset = walker->div == DIV_PROC ? indent : 0;
            line->col = walker->ref_new + (offset > min_offset ? offset : min_offset);
        }
        // A kept line or one that cannot fit is the reference for its continuations.
        if (line->keep) {
            line->col = -1;
        } else if (line->col >= 0 && line->col != line->first) {
            Str rewritten = cobol_fmt_render_line(line->text, line->format, line->first, line->col, -1, -1);
            if (sv_eq(str_view(&rewritten), line->text)) line->col = -1;
            str_free(&rewritten);
        }
        if (column != -2) {
            walker->ref_orig = line->first;
            walker->ref_new = line->col >= 0 ? line->col : line->first;
        }
    }
    array_free(&walker->levels);
    array_free(&walker->stack);
}
