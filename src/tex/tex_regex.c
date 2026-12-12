// \pdfmatch's regular expressions (tex_regex.h): GCC libstdc++'s
// std::regex for the POSIX extended grammar, transcribed -- its scanner
// (bits/regex_scanner.tcc), its compiler to an NFA (regex_compiler.tcc,
// regex_automaton.tcc) and its depth-first executor (regex_executor.tcc)
// -- keeping only what that grammar can reach: no back-references, no
// lookahead, no \d-style classes, no ECMAScript. Every step keeps the
// original's order, because the order is what decides which of several
// equally long matches is reported and where each group lies.
//
// A thrown regex_error is the `err` flag: once set, every routine
// returns at once and the search reports -1.

#include "tex/tex_regex.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

enum { kStateLimit = 100000 };  // _GLIBCXX_REGEX_STATE_LIMIT: more states is error_space

// --- The "C" locale ---------------------------------------------------------------------
//
// std::regex used the global locale, which mep-tex never changed from
// the classic one: ASCII classes, ASCII case, bytes 128-255 in no class.

enum {
    kUpper = 1 << 0,
    kLower = 1 << 1,
    kAlpha = 1 << 2,
    kDigit = 1 << 3,
    kXdigit = 1 << 4,
    kSpace = 1 << 5,
    kPrint = 1 << 6,
    kCntrl = 1 << 7,
    kPunct = 1 << 8,
    kBlank = 1 << 9,
    kUnder = 1 << 10,  // _RegexMask::_S_under: `_` is a word character ([[:w:]])
};

static unsigned char_classes(int c) {
    if (c < 0 || c > 127) return 0;
    unsigned m = 0;
    if (c >= 'A' && c <= 'Z') m |= kUpper | kAlpha;
    if (c >= 'a' && c <= 'z') m |= kLower | kAlpha;
    if (c >= '0' && c <= '9') m |= kDigit;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) m |= kXdigit;
    if (c == ' ' || (c >= 9 && c <= 13)) m |= kSpace;
    if (c == ' ' || c == '\t') m |= kBlank;
    if (c < 32 || c == 127) m |= kCntrl;
    if (c >= 32 && c <= 126) m |= kPrint;
    if (c >= 33 && c <= 126 && !(m & (kAlpha | kDigit))) m |= kPunct;
    return m;
}

static int c_tolower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }
static int c_toupper(int c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c; }

// A byte as std::regex<char> saw it: a (signed) char.
static int sc(char b) { return (int)(signed char)b; }

// --- The scanner ------------------------------------------------------------------------

typedef enum Token {
    TK_ANYCHAR,
    TK_ORD_CHAR,
    TK_SUBEXPR_BEGIN,
    TK_SUBEXPR_END,
    TK_BRACKET_BEGIN,
    TK_BRACKET_NEG_BEGIN,
    TK_BRACKET_END,
    TK_INTERVAL_BEGIN,
    TK_INTERVAL_END,
    TK_CHAR_CLASS_NAME,
    TK_COLLSYMBOL,
    TK_EQUIV_CLASS_NAME,
    TK_OPT,
    TK_OR,
    TK_CLOSURE0,
    TK_CLOSURE1,
    TK_LINE_BEGIN,
    TK_LINE_END,
    TK_COMMA,
    TK_DUP_COUNT,
    TK_EOF,
    TK_BRACKET_DASH,
} Token;

typedef enum ScanState { ST_NORMAL, ST_IN_BRACE, ST_IN_BRACKET } ScanState;

// The extended grammar's special characters (_M_extended_spec_char).
static const char kSpec[] = ".[\\()*+?{|^$";

typedef struct Scanner {
    const char *cur, *end;
    ScanState state;
    Token token;
    Str value;
    bool at_bracket_start;
    bool *err;
} Scanner;

static void scan_value_char(Scanner *s, char c) {
    str_clear(&s->value);
    str_push(&s->value, c);
}

static void scan_fail(Scanner *s) {
    *s->err = true;
    s->token = TK_EOF;
}

static void scan_normal(Scanner *s) {
    const char c = *s->cur++;
    // (strchr finds the terminating NUL too: a NUL byte is special, and an error)
    if (strchr(kSpec, c) == NULL) {
        s->token = TK_ORD_CHAR;
        scan_value_char(s, c);
        return;
    }
    if (c == '\\') {
        if (s->cur == s->end) {
            scan_fail(s);  // error_escape: `\' at the end
            return;
        }
        // _M_eat_escape_posix: an escaped special character is itself,
        // and so (outside __STRICT_ANSI__, as mep was built) is any other.
        const char e = *s->cur++;
        s->token = TK_ORD_CHAR;
        scan_value_char(s, e);
        return;
    }
    if (c == '(') {
        s->token = TK_SUBEXPR_BEGIN;
    } else if (c == ')') {
        s->token = TK_SUBEXPR_END;
    } else if (c == '[') {
        s->state = ST_IN_BRACKET;
        s->at_bracket_start = true;
        if (s->cur != s->end && *s->cur == '^') {
            s->token = TK_BRACKET_NEG_BEGIN;
            ++s->cur;
        } else {
            s->token = TK_BRACKET_BEGIN;
        }
    } else if (c == '{') {
        s->state = ST_IN_BRACE;
        s->token = TK_INTERVAL_BEGIN;
    } else if (c == 0) {
        scan_fail(s);  // _S_null
    } else {
        switch (c) {
        case '^': s->token = TK_LINE_BEGIN; break;
        case '$': s->token = TK_LINE_END; break;
        case '.': s->token = TK_ANYCHAR; break;
        case '*': s->token = TK_CLOSURE0; break;
        case '+': s->token = TK_CLOSURE1; break;
        case '?': s->token = TK_OPT; break;
        default: s->token = TK_OR; break;  // '|'
        }
    }
}

// [.x.], [:x:], [=x=]: the name up to `ch`, then `ch]`.
static void scan_eat_class(Scanner *s, char ch) {
    str_clear(&s->value);
    while (s->cur != s->end && *s->cur != ch) str_push(&s->value, *s->cur++);
    if (s->cur == s->end || *s->cur++ != ch || s->cur == s->end || *s->cur++ != ']') scan_fail(s);
}

static void scan_in_bracket(Scanner *s) {
    const char c = *s->cur++;
    if (c == '-') {
        s->token = TK_BRACKET_DASH;
    } else if (c == '[') {
        if (s->cur == s->end) {
            scan_fail(s);  // error_brack: an incomplete `[['
            return;
        }
        if (*s->cur == '.') {
            s->token = TK_COLLSYMBOL;
            scan_eat_class(s, *s->cur++);
        } else if (*s->cur == ':') {
            s->token = TK_CHAR_CLASS_NAME;
            scan_eat_class(s, *s->cur++);
        } else if (*s->cur == '=') {
            s->token = TK_EQUIV_CLASS_NAME;
            scan_eat_class(s, *s->cur++);
        } else {
            s->token = TK_ORD_CHAR;
            scan_value_char(s, c);
        }
    } else if (c == ']' && !s->at_bracket_start) {
        s->token = TK_BRACKET_END;
        s->state = ST_NORMAL;
    } else {
        s->token = TK_ORD_CHAR;  // `\' too: no escapes in a POSIX bracket
        scan_value_char(s, c);
    }
    s->at_bracket_start = false;
}

static void scan_in_brace(Scanner *s) {
    const char c = *s->cur++;
    if (c >= '0' && c <= '9') {
        s->token = TK_DUP_COUNT;
        scan_value_char(s, c);
        while (s->cur != s->end && *s->cur >= '0' && *s->cur <= '9') str_push(&s->value, *s->cur++);
    } else if (c == ',') {
        s->token = TK_COMMA;
    } else if (c == '}') {
        s->state = ST_NORMAL;
        s->token = TK_INTERVAL_END;
    } else {
        scan_fail(s);  // error_badbrace
    }
}

static void scan_advance(Scanner *s) {
    if (*s->err) return;
    if (s->cur == s->end) {
        s->token = TK_EOF;
        return;
    }
    if (s->state == ST_NORMAL) scan_normal(s);
    else if (s->state == ST_IN_BRACKET) scan_in_bracket(s);
    else scan_in_brace(s);
}

// --- The automaton ----------------------------------------------------------------------

typedef enum Opcode {
    OP_ALTERNATIVE,
    OP_REPEAT,
    OP_LINE_BEGIN,
    OP_LINE_END,
    OP_SUBEXPR_BEGIN,
    OP_SUBEXPR_END,
    OP_DUMMY,
    OP_MATCH,
    OP_ACCEPT,
} Opcode;

typedef struct NfaState {
    Opcode op;
    int next;      // -1: none
    int alt;       // alternative, repeat
    int subexpr;   // subexpr begin/end
    int matcher;   // match: index into the matchers
} NfaState;

typedef enum MatcherKind { M_ANY, M_CHAR, M_BRACKET } MatcherKind;

typedef ARRAY(int) IntArray;
typedef struct Range {
    int lo, hi;
} Range;
typedef ARRAY(Range) RangeArray;

typedef struct Matcher {
    MatcherKind kind;
    int ch;               // M_CHAR: the character, translated
    // M_BRACKET
    IntArray chars;       // translated, sorted, unique
    IntArray equiv;       // [=x=]: the primary keys (the lowercase character)
    RangeArray ranges;
    unsigned classes;
    bool negated;
} Matcher;

typedef ARRAY(NfaState) StateArray;
typedef ARRAY(Matcher) MatcherArray;

typedef struct Nfa {
    StateArray states;
    MatcherArray matchers;
    IntArray paren_stack;
    int subexpr_count;
    bool icase;
} Nfa;

typedef struct Seq {
    int start, end;
} Seq;

typedef ARRAY(Seq) SeqArray;

typedef struct Compiler {
    Scanner sc;
    Nfa *nfa;
    Str value;
    SeqArray stack;
    bool err;
} Compiler;

static int translate(const Nfa *nfa, int c) { return nfa->icase ? c_tolower(c) : c; }

static int insert_state(Compiler *c, NfaState st) {
    array_push(&c->nfa->states, st);
    if (c->nfa->states.len > kStateLimit) c->err = true;  // error_space
    return (int)c->nfa->states.len - 1;
}

static int insert_op(Compiler *c, Opcode op) {
    NfaState st = {op, -1, -1, 0, -1};
    return insert_state(c, st);
}

static int insert_repeat(Compiler *c, int next, int alt) {
    NfaState st = {OP_REPEAT, next, alt, 0, -1};
    return insert_state(c, st);
}

static int insert_subexpr_begin(Compiler *c) {
    const int id = c->nfa->subexpr_count++;
    array_push(&c->nfa->paren_stack, id);
    NfaState st = {OP_SUBEXPR_BEGIN, -1, -1, id, -1};
    return insert_state(c, st);
}

static int insert_subexpr_end(Compiler *c) {
    NfaState st = {OP_SUBEXPR_END, -1, -1, array_pop(&c->nfa->paren_stack), -1};
    return insert_state(c, st);
}

static int insert_matcher(Compiler *c, Matcher m) {
    array_push(&c->nfa->matchers, m);
    NfaState st = {OP_MATCH, -1, -1, 0, (int)c->nfa->matchers.len - 1};
    return insert_state(c, st);
}

static bool has_alt(Opcode op) { return op == OP_ALTERNATIVE || op == OP_REPEAT; }

static Seq seq1(int s) {
    Seq q = {s, s};
    return q;
}

static void seq_append_id(Compiler *c, Seq *q, int id) {
    c->nfa->states.items[q->end].next = id;
    q->end = id;
}

static void seq_append(Compiler *c, Seq *q, Seq s) {
    c->nfa->states.items[q->end].next = s.start;
    q->end = s.end;
}

// _StateSeq::_M_clone: a copy of the states reachable from q.start (not
// past q.end), wired up as the originals were.
static Seq seq_clone(Compiler *c, Seq q) {
    const size_t n0 = c->nfa->states.len;
    int *map = (int *)xmalloc(xmul(n0, sizeof *map));
    for (size_t i = 0; i < n0; i++) map[i] = -1;
    IntArray stack = ARRAY_INIT;
    array_push(&stack, q.start);
    while (stack.len > 0 && !c->err) {
        const int u = array_pop(&stack);
        const NfaState dup = c->nfa->states.items[u];
        const int id = insert_state(c, dup);
        map[u] = id;
        if (has_alt(dup.op) && dup.alt != -1 && map[dup.alt] == -1) array_push(&stack, dup.alt);
        if (u == q.end) continue;
        if (dup.next != -1 && map[dup.next] == -1) array_push(&stack, dup.next);
    }
    array_free(&stack);
    Seq r = {0, 0};
    if (!c->err) {
        for (size_t u = 0; u < n0; u++) {
            if (map[u] < 0) continue;
            NfaState *st = &c->nfa->states.items[map[u]];
            if (st->next != -1 && map[st->next] >= 0) st->next = map[st->next];
            if (has_alt(st->op) && st->alt != -1 && map[st->alt] >= 0) st->alt = map[st->alt];
        }
        r.start = map[q.start];
        r.end = map[q.end] >= 0 ? map[q.end] : 0;  // (std::map's operator[]: 0 when missing)
    }
    free(map);
    return r;
}

static void push(Compiler *c, Seq q) { array_push(&c->stack, q); }

static Seq pop(Compiler *c) {
    if (c->stack.len == 0) {
        c->err = true;
        return seq1(0);
    }
    return array_pop(&c->stack);
}

static bool match_token(Compiler *c, Token t) {
    if (c->err || c->sc.token != t) return false;
    str_set(&c->value, str_view(&c->sc.value));
    scan_advance(&c->sc);
    return !c->err;
}

static bool try_char(Compiler *c) { return match_token(c, TK_ORD_CHAR); }

// The value of a {count}: error_backref (an error all the same) past INT_MAX.
static int cur_int_value(Compiler *c) {
    int v = 0;
    for (size_t i = 0; i < c->value.len; i++) {
        const int d = c->value.ptr[i] - '0';
        if (v > (2147483647 - d) / 10) {
            c->err = true;
            return 0;
        }
        v = v * 10 + d;
    }
    return v;
}

// --- Bracket expressions ------------------------------------------------------------------

static const char *const kCollateNames[128] = {
    "NUL", "SOH", "STX", "ETX", "EOT", "ENQ", "ACK", "alert", "backspace", "tab", "newline", "vertical-tab",
    "form-feed", "carriage-return", "SO", "SI", "DLE", "DC1", "DC2", "DC3", "DC4", "NAK", "SYN", "ETB", "CAN",
    "EM", "SUB", "ESC", "IS4", "IS3", "IS2", "IS1", "space", "exclamation-mark", "quotation-mark",
    "number-sign", "dollar-sign", "percent-sign", "ampersand", "apostrophe", "left-parenthesis",
    "right-parenthesis", "asterisk", "plus-sign", "comma", "hyphen", "period", "slash", "zero", "one", "two",
    "three", "four", "five", "six", "seven", "eight", "nine", "colon", "semicolon", "less-than-sign",
    "equals-sign", "greater-than-sign", "question-mark", "commercial-at", "A", "B", "C", "D", "E", "F", "G",
    "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "left-square-bracket", "backslash", "right-square-bracket", "circumflex", "underscore", "grave-accent",
    "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t", "u",
    "v", "w", "x", "y", "z", "left-curly-bracket", "vertical-line", "right-curly-bracket", "tilde", "DEL",
};

// regex_traits::lookup_collatename: the character a [.name.] names, -1 if none.
static int lookup_collatename(StrView s) {
    for (int i = 0; i < 128; i++) {
        if (sv_eq_cstr(s, kCollateNames[i])) return i;
    }
    return -1;
}

// regex_traits::lookup_classname: a [:name:]'s classes, 0 if none.
static unsigned lookup_classname(StrView s, bool icase) {
    static const struct {
        const char *name;
        unsigned mask;
    } kClasses[] = {
        {"d", kDigit},
        {"w", kAlpha | kDigit | kUnder},
        {"s", kSpace},
        {"alnum", kAlpha | kDigit},
        {"alpha", kAlpha},
        {"blank", kBlank},
        {"cntrl", kCntrl},
        {"digit", kDigit},
        {"graph", kAlpha | kDigit | kPunct},
        {"lower", kLower},
        {"print", kPrint},
        {"punct", kPunct},
        {"space", kSpace},
        {"upper", kUpper},
        {"xdigit", kXdigit},
    };
    Str lower = STR_INIT;
    for (size_t i = 0; i < s.len; i++) str_push(&lower, (char)c_tolower(sc(s.ptr[i])));
    unsigned r = 0;
    for (size_t i = 0; i < sizeof kClasses / sizeof kClasses[0]; i++) {
        if (sv_eq_cstr(str_view(&lower), kClasses[i].name)) {
            r = kClasses[i].mask;
            if (icase && (r == kLower || r == kUpper)) r = kAlpha;
            break;
        }
    }
    str_free(&lower);
    return r;
}

static bool in_class(int c, unsigned classes) {
    return (char_classes(c) & classes & ~(unsigned)kUnder) != 0 || ((classes & kUnder) && c == '_');
}

static int cmp_int(const void *a, const void *b) {
    const int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static bool bracket_apply(const Nfa *nfa, const Matcher *m, int ch) {
    bool r = false;
    const int t = translate(nfa, ch);
    if (m->chars.len > 0 && bsearch(&t, m->chars.items, m->chars.len, sizeof(int), cmp_int)) r = true;
    for (size_t i = 0; !r && i < m->ranges.len; i++) {
        const Range g = m->ranges.items[i];
        if (!nfa->icase) {
            r = g.lo <= ch && ch <= g.hi;
        } else {
            const int lo = c_tolower(ch), up = c_toupper(ch);
            r = (g.lo <= lo && lo <= g.hi) || (g.lo <= up && up <= g.hi);
        }
    }
    if (!r && in_class(ch, m->classes)) r = true;
    for (size_t i = 0; !r && i < m->equiv.len; i++) {
        if (m->equiv.items[i] == c_tolower(ch)) r = true;
    }
    return r != m->negated;
}

typedef enum LastKind { LAST_NONE, LAST_CHAR, LAST_CLASS } LastKind;

typedef struct BracketState {
    LastKind kind;
    int ch;
} BracketState;

static void bracket_add_char(Compiler *c, Matcher *m, int ch) { array_push(&m->chars, translate(c->nfa, ch)); }

static void push_char(Compiler *c, BracketState *last, Matcher *m, int ch) {
    if (last->kind == LAST_CHAR) bracket_add_char(c, m, last->ch);
    last->kind = LAST_CHAR;
    last->ch = ch;
}

static void push_class(Compiler *c, BracketState *last, Matcher *m) {
    if (last->kind == LAST_CHAR) bracket_add_char(c, m, last->ch);
    last->kind = LAST_CLASS;
}

static void make_range(Compiler *c, Matcher *m, int lo, int hi) {
    if (lo > hi) {
        c->err = true;  // error_range
        return;
    }
    Range g = {lo, hi};
    array_push(&m->ranges, g);
}

// _M_expression_term: false at the closing `]' (or an error).
static bool expression_term(Compiler *c, BracketState *last, Matcher *m) {
    if (match_token(c, TK_BRACKET_END)) return false;
    if (c->err) return false;
    if (match_token(c, TK_COLLSYMBOL)) {
        const int ch = lookup_collatename(str_view(&c->value));
        if (ch < 0) {
            c->err = true;  // error_collate
            return false;
        }
        bracket_add_char(c, m, ch);
        push_char(c, last, m, ch);  // (a name is one character: never a class)
    } else if (match_token(c, TK_EQUIV_CLASS_NAME)) {
        push_class(c, last, m);
        const int ch = lookup_collatename(str_view(&c->value));
        if (ch < 0) {
            c->err = true;
            return false;
        }
        array_push(&m->equiv, c_tolower(ch));
    } else if (match_token(c, TK_CHAR_CLASS_NAME)) {
        push_class(c, last, m);
        const unsigned mask = lookup_classname(str_view(&c->value), c->nfa->icase);
        if (mask == 0) {
            c->err = true;
            return false;
        }
        m->classes |= mask;
    } else if (try_char(c)) {
        push_char(c, last, m, sc(c->value.ptr[0]));
    } else if (match_token(c, TK_BRACKET_DASH)) {
        if (match_token(c, TK_BRACKET_END)) {
            push_char(c, last, m, '-');  // "-]": the dash is a literal character
            return false;
        } else if (last->kind == LAST_CLASS) {
            c->err = true;  // a range must start with one character
        } else if (last->kind == LAST_CHAR) {
            if (try_char(c)) {
                make_range(c, m, last->ch, sc(c->value.ptr[0]));
                last->kind = LAST_NONE;
            } else if (match_token(c, TK_BRACKET_DASH)) {
                make_range(c, m, last->ch, '-');
                last->kind = LAST_NONE;
            } else {
                c->err = true;
            }
        } else {
            c->err = true;  // a dash where POSIX allows none
        }
    } else {
        c->err = true;  // error_brack
    }
    return !c->err;
}

static void insert_bracket_matcher(Compiler *c, bool neg) {
    Matcher m;
    memset(&m, 0, sizeof m);
    m.kind = M_BRACKET;
    m.negated = neg;
    BracketState last = {LAST_NONE, 0};
    if (try_char(c)) {
        last.kind = LAST_CHAR;
        last.ch = sc(c->value.ptr[0]);
    } else if (match_token(c, TK_BRACKET_DASH)) {
        last.kind = LAST_CHAR;  // a dash first is a normal character
        last.ch = '-';
    }
    while (!c->err && expression_term(c, &last, &m)) {
    }
    if (c->err) {
        array_free(&m.chars);
        array_free(&m.equiv);
        array_free(&m.ranges);
        return;
    }
    if (last.kind == LAST_CHAR) bracket_add_char(c, &m, last.ch);
    // _M_ready: sorted, duplicates dropped
    if (m.chars.len > 1) qsort(m.chars.items, m.chars.len, sizeof(int), cmp_int);
    size_t n = 0;
    for (size_t i = 0; i < m.chars.len; i++) {
        if (n == 0 || m.chars.items[n - 1] != m.chars.items[i]) m.chars.items[n++] = m.chars.items[i];
    }
    m.chars.len = n;
    push(c, seq1(insert_matcher(c, m)));
}

// --- The grammar ------------------------------------------------------------------------

static void disjunction(Compiler *c);

static bool assertion(Compiler *c) {
    if (match_token(c, TK_LINE_BEGIN)) push(c, seq1(insert_op(c, OP_LINE_BEGIN)));
    else if (match_token(c, TK_LINE_END)) push(c, seq1(insert_op(c, OP_LINE_END)));
    else return false;
    return true;
}

static bool atom(Compiler *c) {
    if (match_token(c, TK_ANYCHAR)) {
        Matcher m;
        memset(&m, 0, sizeof m);
        m.kind = M_ANY;
        push(c, seq1(insert_matcher(c, m)));
    } else if (try_char(c)) {
        Matcher m;
        memset(&m, 0, sizeof m);
        m.kind = M_CHAR;
        m.ch = translate(c->nfa, sc(c->value.ptr[0]));
        push(c, seq1(insert_matcher(c, m)));
    } else if (match_token(c, TK_SUBEXPR_BEGIN)) {
        Seq r = seq1(insert_subexpr_begin(c));
        disjunction(c);
        if (c->err) return true;
        if (!match_token(c, TK_SUBEXPR_END)) {
            c->err = true;  // error_paren
            return true;
        }
        seq_append(c, &r, pop(c));
        seq_append_id(c, &r, insert_subexpr_end(c));
        push(c, r);
    } else {
        const bool neg = match_token(c, TK_BRACKET_NEG_BEGIN);
        if (!(neg || match_token(c, TK_BRACKET_BEGIN))) return false;
        insert_bracket_matcher(c, neg);
    }
    return true;
}

static bool quantifier(Compiler *c) {
    if (c->err) return false;
    if (match_token(c, TK_CLOSURE0)) {
        if (c->stack.len == 0) {
            c->err = true;  // error_badrepeat
            return false;
        }
        Seq e = pop(c);
        Seq r = seq1(insert_repeat(c, -1, e.start));
        seq_append(c, &e, r);
        push(c, r);
    } else if (match_token(c, TK_CLOSURE1)) {
        if (c->stack.len == 0) {
            c->err = true;
            return false;
        }
        Seq e = pop(c);
        seq_append_id(c, &e, insert_repeat(c, -1, e.start));
        push(c, e);
    } else if (match_token(c, TK_OPT)) {
        if (c->stack.len == 0) {
            c->err = true;
            return false;
        }
        Seq e = pop(c);
        const int end = insert_op(c, OP_DUMMY);
        Seq r = seq1(insert_repeat(c, -1, e.start));
        seq_append_id(c, &e, end);
        seq_append_id(c, &r, end);
        push(c, r);
    } else if (match_token(c, TK_INTERVAL_BEGIN)) {
        if (c->stack.len == 0 || !match_token(c, TK_DUP_COUNT)) {
            c->err = true;  // error_badrepeat, error_badbrace
            return false;
        }
        Seq r = pop(c);
        Seq e = seq1(insert_op(c, OP_DUMMY));
        const long min_rep = cur_int_value(c);
        bool infi = false;
        long n = 0;
        if (match_token(c, TK_COMMA)) {
            if (match_token(c, TK_DUP_COUNT)) n = cur_int_value(c) - min_rep;  // {3,7}
            else infi = true;                                                 // {3,}
        }
        if (c->err || !match_token(c, TK_INTERVAL_END)) {
            c->err = true;  // error_brace
            return false;
        }
        for (long i = 0; i < min_rep && !c->err; ++i) seq_append(c, &e, seq_clone(c, r));
        if (c->err) return false;
        if (infi) {
            Seq tmp = seq_clone(c, r);
            if (c->err) return false;
            Seq s = seq1(insert_repeat(c, -1, tmp.start));
            seq_append(c, &tmp, s);
            seq_append(c, &e, s);
        } else {
            if (n < 0) {
                c->err = true;  // error_badbrace
                return false;
            }
            const int end = insert_op(c, OP_DUMMY);
            // the "match more" branch is _M_alt, "match less" _M_next:
            // made the other way round, then swapped (as libstdc++ does)
            IntArray alts = ARRAY_INIT;
            for (long i = 0; i < n && !c->err; ++i) {
                Seq tmp = seq_clone(c, r);
                if (c->err) break;
                const int alt = insert_repeat(c, tmp.start, end);
                array_push(&alts, alt);
                Seq a = {alt, tmp.end};
                seq_append(c, &e, a);
            }
            if (!c->err) {
                seq_append_id(c, &e, end);
                while (alts.len > 0) {
                    NfaState *st = &c->nfa->states.items[array_pop(&alts)];
                    const int t = st->next;
                    st->next = st->alt;
                    st->alt = t;
                }
            }
            array_free(&alts);
            if (c->err) return false;
        }
        push(c, e);
    } else {
        return false;
    }
    return !c->err;
}

static bool term(Compiler *c) {
    if (c->err) return false;
    if (assertion(c)) return true;
    if (atom(c)) {
        while (quantifier(c)) {
        }
        return true;
    }
    return false;
}

static void alternative(Compiler *c) {
    if (term(c)) {
        if (c->err) return;
        Seq re = pop(c);
        alternative(c);
        if (c->err) return;
        seq_append(c, &re, pop(c));
        push(c, re);
    } else if (!c->err) {
        push(c, seq1(insert_op(c, OP_DUMMY)));
    }
}

static void disjunction(Compiler *c) {
    alternative(c);
    while (!c->err && match_token(c, TK_OR)) {
        Seq alt1 = pop(c);
        alternative(c);
        if (c->err) return;
        Seq alt2 = pop(c);
        const int end = insert_op(c, OP_DUMMY);
        seq_append_id(c, &alt1, end);
        seq_append_id(c, &alt2, end);
        NfaState st = {OP_ALTERNATIVE, alt2.start, alt1.start, 0, -1};
        Seq q = {insert_state(c, st), end};
        push(c, q);
    }
}

static void nfa_free(Nfa *nfa) {
    for (size_t i = 0; i < nfa->matchers.len; i++) {
        array_free(&nfa->matchers.items[i].chars);
        array_free(&nfa->matchers.items[i].equiv);
        array_free(&nfa->matchers.items[i].ranges);
    }
    array_free(&nfa->matchers);
    array_free(&nfa->states);
    array_free(&nfa->paren_stack);
}

// The _Compiler constructor: false on a regex_error.
static bool compile(Nfa *nfa, StrView pattern) {
    Compiler c;
    memset(&c, 0, sizeof c);
    c.nfa = nfa;
    c.sc.cur = pattern.ptr;
    c.sc.end = pattern.ptr + pattern.len;
    c.sc.err = &c.err;
    scan_advance(&c.sc);
    if (!c.err) {
        // state 0 (the start) is group 0's beginning
        Seq r = {0, 0};
        const int b = insert_subexpr_begin(&c);
        seq_append_id(&c, &r, b);
        disjunction(&c);
        if (!c.err && !match_token(&c, TK_EOF)) c.err = true;  // error_paren
        if (!c.err) {
            seq_append(&c, &r, pop(&c));
            seq_append_id(&c, &r, insert_subexpr_end(&c));
            seq_append_id(&c, &r, insert_op(&c, OP_ACCEPT));
        }
        if (!c.err) {
            // _M_eliminate_dummy
            NfaState *s = nfa->states.items;
            for (size_t i = 0; i < nfa->states.len; i++) {
                while (s[i].next >= 0 && s[s[i].next].op == OP_DUMMY) s[i].next = s[s[i].next].next;
                if (has_alt(s[i].op)) {
                    while (s[i].alt >= 0 && s[s[i].alt].op == OP_DUMMY) s[i].alt = s[s[i].alt].next;
                }
            }
        }
    }
    str_free(&c.sc.value);
    str_free(&c.value);
    array_free(&c.stack);
    return !c.err;
}

// --- The executor (depth first, POSIX: the longest match wins) -------------------------------

typedef struct Sub {
    int64_t first, second;  // -1: a default (singular) iterator
    bool matched;
} Sub;

typedef struct RepCount {
    int64_t pos;  // -1: a default iterator
    int count;
} RepCount;

typedef struct Exec {
    const Nfa *nfa;
    const char *s;
    int64_t begin, cur, end;
    bool prev_avail;     // match_prev_avail: after the first start position
    Sub *cur_results;
    Sub *results;
    size_t nsub;
    RepCount *rep;
    int64_t sol_pos;     // -1: none yet
    bool has_sol;
} Exec;

static bool matcher_matches(const Nfa *nfa, const Matcher *m, int ch) {
    switch (m->kind) {
    case M_ANY: return translate(nfa, ch) != translate(nfa, 0);  // POSIX `.': anything but NUL
    case M_CHAR: return m->ch == translate(nfa, ch);
    default: return bracket_apply(nfa, m, ch);
    }
}

static void dfs(Exec *x, int i);

static void rep_once_more(Exec *x, int i) {
    const NfaState *st = &x->nfa->states.items[i];
    RepCount *rc = &x->rep[i];
    if (rc->count == 0 || rc->pos != x->cur) {
        const RepCount back = *rc;
        rc->pos = x->cur;
        rc->count = 1;
        dfs(x, st->alt);
        x->rep[i] = back;
    } else if (rc->count < 2) {
        rc->count++;
        dfs(x, st->alt);
        x->rep[i].count--;
    }
}

static void dfs(Exec *x, int i) {
    const NfaState *st = &x->nfa->states.items[i];
    switch (st->op) {
    case OP_REPEAT:
        rep_once_more(x, i);
        if (!x->has_sol) dfs(x, st->next);
        break;
    case OP_SUBEXPR_BEGIN: {
        Sub *res = &x->cur_results[st->subexpr];
        const int64_t back = res->first;
        res->first = x->cur;
        dfs(x, st->next);
        x->cur_results[st->subexpr].first = back;
        break;
    }
    case OP_SUBEXPR_END: {
        Sub *res = &x->cur_results[st->subexpr];
        const Sub back = *res;
        res->second = x->cur;
        res->matched = true;
        dfs(x, st->next);
        x->cur_results[st->subexpr] = back;
        break;
    }
    case OP_LINE_BEGIN:
        // `^' matches at the subject's start only (no multiline)
        if (x->cur == x->begin && !x->prev_avail) dfs(x, st->next);
        break;
    case OP_LINE_END:
        if (x->cur == x->end) dfs(x, st->next);
        break;
    case OP_MATCH:
        if (x->cur == x->end) return;
        if (matcher_matches(x->nfa, &x->nfa->matchers.items[st->matcher], sc(x->s[x->cur]))) {
            ++x->cur;
            dfs(x, st->next);
            --x->cur;
        }
        break;
    case OP_ACCEPT:
        x->has_sol = true;
        if (x->sol_pos < 0 || x->sol_pos - x->begin < x->cur - x->begin) {
            x->sol_pos = x->cur;
            memcpy(x->results, x->cur_results, x->nsub * sizeof *x->results);
        }
        break;
    case OP_ALTERNATIVE: {
        dfs(x, st->alt);
        const bool had = x->has_sol;
        x->has_sol = false;
        dfs(x, st->next);
        x->has_sol = x->has_sol || had;
        break;
    }
    default: break;
    }
}

static bool search_from_first(Exec *x) {
    x->cur = x->begin;
    x->has_sol = false;
    x->sol_pos = -1;
    memcpy(x->cur_results, x->results, x->nsub * sizeof *x->results);
    dfs(x, 0);
    return x->has_sol;
}

int tex_regex_search(StrView pattern, bool icase, StrView subject, TexRegexGroups *groups) {
    array_clear(groups);
    Nfa nfa;
    memset(&nfa, 0, sizeof nfa);
    nfa.icase = icase;
    if (!compile(&nfa, pattern)) {
        nfa_free(&nfa);
        return -1;
    }
    Exec x;
    memset(&x, 0, sizeof x);
    x.nfa = &nfa;
    x.s = subject.ptr;
    x.begin = 0;
    x.end = (int64_t)subject.len;
    x.nsub = (size_t)nfa.subexpr_count;
    x.cur_results = (Sub *)xmalloc(xmul(x.nsub, sizeof(Sub)));
    x.results = (Sub *)xmalloc(xmul(x.nsub, sizeof(Sub)));
    for (size_t k = 0; k < x.nsub; k++) {
        x.results[k].first = x.results[k].second = -1;
        x.results[k].matched = false;
    }
    x.rep = (RepCount *)xmalloc(xmul(nfa.states.len, sizeof(RepCount)));
    for (size_t k = 0; k < nfa.states.len; k++) {
        x.rep[k].pos = -1;
        x.rep[k].count = 0;
    }
    bool found = search_from_first(&x);
    if (!found) {
        x.prev_avail = true;
        while (x.begin != x.end) {
            ++x.begin;
            if (search_from_first(&x)) {
                found = true;
                break;
            }
        }
    }
    if (found) {
        for (size_t k = 0; k < x.nsub; k++) {
            TexRegexGroup g;
            g.matched = x.results[k].matched;
            g.start = g.matched ? x.results[k].first : x.end;
            g.end = g.matched ? x.results[k].second : x.end;
            array_push(groups, g);
        }
    }
    free(x.cur_results);
    free(x.results);
    free(x.rep);
    nfa_free(&nfa);
    return found ? 1 : 0;
}
