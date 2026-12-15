#include "base/tls.h"
#include "math_speech.h"

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

#include "base/array.h"

// --- the formula as a tree --------------------------------------------------

typedef enum NodeKind { NODE_CHAR, NODE_COMMAND, NODE_GROUP, NODE_ENVIRONMENT } NodeKind;

typedef struct Node Node;
typedef ARRAY(Node) NodeList;
typedef ARRAY(NodeList) CellList;
typedef ARRAY(CellList) RowList;

struct Node {
    NodeKind kind;
    Str text;           // Char: the character(s); Command / Environment: the name
    NodeList children;  // Group: its content; Command: its arguments, each a Group
    NodeList sub, sup;  // scripts on the node (each a list)
    bool has_sub, has_sup;
    int primes;
    // Environment: rows of cells.
    RowList rows;
};

static void list_free(NodeList *l);

static void node_free(Node *n) {
    str_free(&n->text);
    list_free(&n->children);
    list_free(&n->sub);
    list_free(&n->sup);
    for (size_t r = 0; r < n->rows.len; r++) {
        CellList *row = &n->rows.items[r];
        for (size_t c = 0; c < row->len; c++) list_free(&row->items[c]);
        array_free(row);
    }
    array_free(&n->rows);
}

static void list_free(NodeList *l) {
    for (size_t k = 0; k < l->len; k++) node_free(&l->items[k]);
    array_free(l);
}

static Node node_new(void) {
    Node n;
    memset(&n, 0, sizeof n);
    return n;
}

// Moves every node of `*from` onto the end of `*to` (leaving `*from` empty).
static void list_append_move(NodeList *to, NodeList *from) {
    for (size_t k = 0; k < from->len; k++) array_push(to, from->items[k]);
    array_free(from);
}

// How many brace arguments a command takes (and whether an optional [..] first).
static int ArgCount(StrView name) {
    static const struct {
        const char *name;
        int n;
    } k[] = {
        {"frac", 2},      {"tfrac", 2},      {"dfrac", 2},     {"binom", 2},      {"sqrt", 1},       {"hat", 1},
        {"widehat", 1},   {"bar", 1},        {"overline", 1},  {"tilde", 1},      {"widetilde", 1},  {"vec", 1},
        {"dot", 1},       {"ddot", 1},       {"mathbf", 1},    {"boldsymbol", 1}, {"bm", 1},         {"mathrm", 1},
        {"mathit", 1},    {"mathsf", 1},     {"mathtt", 1},    {"mathcal", 1},    {"mathbb", 1},     {"mathfrak", 1},
        {"text", 1},      {"textbf", 1},     {"textit", 1},    {"textrm", 1},     {"operatorname", 1}, {"underbrace", 1},
        {"overbrace", 1}, {"overset", 2},    {"underset", 2},  {"stackrel", 2},   {"underline", 1},  {"boxed", 1},
        {"mbox", 1},      {"pmb", 1},        {"left", 0},      {"right", 0},      {"color", 1},      {"textcolor", 2},
        {"phantom", 1},   {"tag", 1},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return k[i].n;
    return 0;
}

static bool is_eq(const Str *s, const char *lit) { return sv_eq_cstr(str_view(s), lit); }

typedef struct Parser {
    const char *s;
    size_t len;
    size_t i;
    int depth;
} Parser;

static NodeList parser_list(Parser *p, bool cells);
static Node parser_one(Parser *p);
static Node parser_env(Parser *p);

static void parser_blanks(Parser *p) {
    while (p->i < p->len && isspace((unsigned char)p->s[p->i])) ++p->i;
}

// Whether `\end` starts at `i` (all four characters there).
static bool at_end_cmd(const Parser *p, size_t i) { return i <= p->len && p->len - i >= 4 && memcmp(p->s + i, "\\end", 4) == 0; }

// The first `c` at or after `from`, or SV_NPOS.
static size_t find_char(const Parser *p, char c, size_t from) { return sv_find_char(sv_make(p->s, p->len), c, from); }

// One argument: a brace group's content, or a single node.
static NodeList parser_argument(Parser *p) {
    parser_blanks(p);
    NodeList out = ARRAY_INIT;
    if (p->i < p->len && p->s[p->i] == '{') {
        ++p->i;
        // (Nesting deeper than any formula's is not followed.)
        if (p->depth < 60) {
            ++p->depth;
            out = parser_list(p, false);
            --p->depth;
        }
        if (p->i < p->len && p->s[p->i] == '}') ++p->i;
        return out;
    }
    if (p->i >= p->len) return out;
    array_push(&out, parser_one(p));
    return out;
}

// A run of nodes up to a closing brace, an \end, a `&` or `\\` (when
// `cells`), or the end.
static NodeList parser_list(Parser *p, bool cells) {
    NodeList out = ARRAY_INIT;
    while (p->i < p->len) {
        parser_blanks(p);
        if (p->i >= p->len) break;
        const char c = p->s[p->i];
        if (c == '}') break;
        if (cells && c == '&') break;
        if (c == '\\' && p->i + 1 < p->len && p->s[p->i + 1] == '\\') {
            if (cells) break;
            p->i += 2;
            Node sep = node_new();
            str_append_cstr(&sep.text, ";");
            array_push(&out, sep);
            continue;
        }
        if (at_end_cmd(p, p->i) && (p->i + 4 >= p->len || !isalpha((unsigned char)p->s[p->i + 4]))) break;
        if (c == '^' || c == '_') {
            ++p->i;
            NodeList script = parser_argument(p);
            if (out.len == 0) array_push(&out, node_new());  // a script on nothing: on an empty node
            Node *base = &array_last(&out);
            if (c == '^') {
                list_append_move(&base->sup, &script);
                base->has_sup = true;
            } else {
                list_append_move(&base->sub, &script);
                base->has_sub = true;
            }
            continue;
        }
        if (c == '\'') {
            ++p->i;
            if (out.len == 0) array_push(&out, node_new());
            ++array_last(&out).primes;
            continue;
        }
        Node one = parser_one(p);
        array_push(&out, one);
    }
    return out;
}

static void parser_name(Parser *p, Str *out) {
    // (after a backslash)
    if (p->i < p->len && !isalpha((unsigned char)p->s[p->i])) {
        str_push(out, p->s[p->i++]);
        return;
    }
    while (p->i < p->len && isalpha((unsigned char)p->s[p->i])) str_push(out, p->s[p->i++]);
}

static Node group_of(NodeList children) {
    Node g = node_new();
    g.kind = NODE_GROUP;
    g.children = children;
    return g;
}

static Node parser_one(Parser *p) {
    Node n = node_new();
    const char c = p->s[p->i];
    if (c == '{') {
        n.kind = NODE_GROUP;
        n.children = parser_argument(p);
        return n;
    }
    if (c == '\\') {
        ++p->i;
        n.kind = NODE_COMMAND;
        parser_name(p, &n.text);
        if (is_eq(&n.text, "begin")) {
            node_free(&n);
            return parser_env(p);
        }
        if (is_eq(&n.text, "text") || is_eq(&n.text, "mbox") || is_eq(&n.text, "textrm") || is_eq(&n.text, "textbf") ||
            is_eq(&n.text, "textit")) {
            // Text is said as it is written.
            parser_blanks(p);
            Node arg = node_new();
            arg.kind = NODE_GROUP;
            if (p->i < p->len && p->s[p->i] == '{') {
                int level = 0;
                Node ch = node_new();
                for (; p->i < p->len; ++p->i) {
                    if (p->s[p->i] == '{' && level++ == 0) continue;
                    if (p->s[p->i] == '}' && --level == 0) {
                        ++p->i;
                        break;
                    }
                    str_push(&ch.text, p->s[p->i]);
                }
                array_push(&arg.children, ch);
            }
            array_push(&n.children, arg);
            return n;
        }
        NodeList root_index = ARRAY_INIT;  // \sqrt[n]{x}'s n
        if (is_eq(&n.text, "sqrt")) {
            parser_blanks(p);
            if (p->i < p->len && p->s[p->i] == '[') {
                const size_t close = find_char(p, ']', p->i);
                if (close != SV_NPOS) {
                    Parser sub = {p->s + p->i + 1, close - p->i - 1, 0, 0};
                    root_index = parser_list(&sub, false);
                    p->i = close + 1;
                }
            }
        }
        const int args = ArgCount(str_view(&n.text));
        for (int k = 0; k < args; ++k) array_push(&n.children, group_of(parser_argument(p)));
        if (root_index.len > 0) array_push(&n.children, group_of(root_index));
        else array_free(&root_index);
        return n;
    }
    // A number is one node.
    if (isdigit((unsigned char)c)) {
        while (p->i < p->len &&
               (isdigit((unsigned char)p->s[p->i]) ||
                ((p->s[p->i] == '.' || p->s[p->i] == ',') && p->i + 1 < p->len && isdigit((unsigned char)p->s[p->i + 1]) &&
                 n.text.len > 0)))
            str_push(&n.text, p->s[p->i++]);
        return n;
    }
    // (One UTF-8 character.)
    size_t len = 1;
    const unsigned char u = (unsigned char)c;
    if (u >= 0xF0) len = 4;
    else if (u >= 0xE0) len = 3;
    else if (u >= 0xC0) len = 2;
    const size_t avail = p->len - p->i;
    str_append_n(&n.text, p->s + p->i, len < avail ? len : avail);
    p->i += len;
    return n;
}

static bool row_all_empty(const CellList *row) {
    for (size_t c = 0; c < row->len; c++)
        if (row->items[c].len > 0) return false;
    return true;
}

static Node parser_env(Parser *p) {
    Node n = node_new();
    n.kind = NODE_ENVIRONMENT;
    parser_blanks(p);
    if (p->i < p->len && p->s[p->i] == '{') {
        const size_t close = find_char(p, '}', p->i);
        if (close != SV_NPOS) str_append_n(&n.text, p->s + p->i + 1, close - p->i - 1);
        p->i = close == SV_NPOS ? p->len : close + 1;
    }
    // (An array's column spec.)
    parser_blanks(p);
    if (is_eq(&n.text, "array") && p->i < p->len && p->s[p->i] == '{') {
        const size_t close = find_char(p, '}', p->i);
        p->i = close == SV_NPOS ? p->len : close + 1;
    }
    (void)array_push_zeroed(&n.rows, 1);
    if (p->depth >= 60) return n;
    ++p->depth;
    while (p->i < p->len) {
        NodeList cell = parser_list(p, true);
        array_push(&array_last(&n.rows), cell);
        parser_blanks(p);
        if (p->i >= p->len) break;
        if (p->s[p->i] == '&') {
            ++p->i;
            continue;
        }
        if (p->s[p->i] == '\\' && p->i + 1 < p->len && p->s[p->i + 1] == '\\') {
            p->i += 2;
            (void)array_push_zeroed(&n.rows, 1);
            continue;
        }
        if (at_end_cmd(p, p->i)) {
            const size_t close = find_char(p, '}', p->i);
            p->i = close == SV_NPOS ? p->len : close + 1;
            break;
        }
        if (p->s[p->i] == '}') ++p->i;  // (stray)
    }
    --p->depth;
    // A trailing empty row (after a final \\) says nothing.
    while (n.rows.len > 0 && row_all_empty(&array_last(&n.rows))) {
        CellList row = array_pop(&n.rows);
        for (size_t c = 0; c < row.len; c++) list_free(&row.items[c]);
        array_free(&row);
    }
    return n;
}

// --- saying it --------------------------------------------------------------

typedef struct WordEntry {
    const char *name;
    const char *word;
} WordEntry;

static const char *Word(StrView name) {
    static const WordEntry k[] = {
        // Greek
        {"alpha", "alpha"}, {"beta", "beta"}, {"gamma", "gamma"}, {"delta", "delta"}, {"epsilon", "epsilon"},
        {"varepsilon", "epsilon"}, {"zeta", "zeta"}, {"eta", "eta"}, {"theta", "theta"}, {"vartheta", "theta"},
        {"iota", "iota"}, {"kappa", "kappa"}, {"lambda", "lambda"}, {"mu", "mu"}, {"nu", "nu"}, {"xi", "xi"},
        {"pi", "pi"}, {"varpi", "pi"}, {"rho", "rho"}, {"varrho", "rho"}, {"sigma", "sigma"}, {"varsigma", "sigma"},
        {"tau", "tau"}, {"upsilon", "upsilon"}, {"phi", "phi"}, {"varphi", "phi"}, {"chi", "chi"}, {"psi", "psi"},
        {"omega", "omega"}, {"Gamma", "capital gamma"}, {"Delta", "capital delta"}, {"Theta", "capital theta"},
        {"Lambda", "capital lambda"}, {"Xi", "capital xi"}, {"Pi", "capital pi"}, {"Sigma", "capital sigma"},
        {"Upsilon", "capital upsilon"}, {"Phi", "capital phi"}, {"Psi", "capital psi"}, {"Omega", "capital omega"},
        {"ell", "l"}, {"hbar", "h bar"}, {"imath", "i"}, {"jmath", "j"},
        // relations
        {"le", "is less than or equal to"}, {"leq", "is less than or equal to"}, {"ge", "is greater than or equal to"},
        {"geq", "is greater than or equal to"}, {"ne", "is not equal to"}, {"neq", "is not equal to"},
        {"approx", "is approximately"}, {"sim", "is distributed as"}, {"simeq", "is approximately"},
        {"equiv", "is equivalent to"}, {"propto", "is proportional to"}, {"in", "in"}, {"notin", "not in"},
        {"subset", "is a subset of"}, {"subseteq", "is a subset of"}, {"perp", "is perpendicular to"},
        {"parallel", "is parallel to"}, {"mid", "given"}, {"ll", "is much less than"}, {"gg", "is much greater than"},
        // arrows
        {"to", "to"}, {"rightarrow", "to"}, {"longrightarrow", "to"}, {"mapsto", "maps to"}, {"leftarrow", "from"},
        {"Rightarrow", "implies"}, {"Longrightarrow", "implies"}, {"implies", "implies"},
        {"Leftrightarrow", "if and only if"}, {"Longleftrightarrow", "if and only if"}, {"iff", "if and only if"},
        // operators
        {"cdot", "times"}, {"times", "times"}, {"div", "divided by"}, {"pm", "plus or minus"}, {"mp", "minus or plus"},
        {"ast", "star"}, {"star", "star"}, {"circ", "composed with"}, {"oplus", "direct sum"}, {"otimes", "tensor"},
        {"cup", "union"}, {"cap", "intersection"}, {"setminus", "minus"}, {"land", "and"}, {"lor", "or"},
        {"neg", "not"}, {"forall", "for all"}, {"exists", "there exists"},
        // symbols
        {"infty", "infinity"}, {"partial", "partial"}, {"nabla", "del"}, {"emptyset", "the empty set"},
        {"dots", "and so on"}, {"ldots", "and so on"}, {"cdots", "and so on"}, {"vdots", "and so on"},
        {"ddots", "and so on"}, {"top", "transpose"}, {"prime", "prime"}, {"dagger", "dagger"},
        {"langle", "the inner product of"}, {"rangle", ""}, {"lVert", "norm"}, {"rVert", ""},
        {"lvert", "bar"}, {"rvert", ""}, {"%", "percent"}, {"$", "dollars"}, {"&", "and"}, {"#", "number"},
        {"_", "underscore"}, {"{", "the set"}, {"}", ""},
        // functions
        {"log", "log"}, {"ln", "natural log"}, {"exp", "exp"}, {"sin", "sine"}, {"cos", "cosine"}, {"tan", "tangent"},
        {"min", "the minimum"}, {"max", "the maximum"}, {"arg", "arg"}, {"det", "the determinant of"},
        {"dim", "the dimension of"}, {"lim", "the limit"}, {"sup", "the supremum"}, {"inf", "the infimum"},
        {"Pr", "the probability of"}, {"tr", "trace"},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return k[i].word;
    return NULL;
}

static bool in_list(StrView n, const char *const *k, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (sv_eq_cstr(n, k[i])) return true;
    return false;
}

static bool IsGreek(StrView n) {
    static const char *const k[] = {"alpha", "beta", "gamma", "delta", "epsilon", "varepsilon", "zeta", "eta", "theta", "vartheta",
                                    "iota", "kappa", "lambda", "mu", "nu", "xi", "pi", "varpi", "rho", "varrho", "sigma", "varsigma",
                                    "tau", "upsilon", "phi", "varphi", "chi", "psi", "omega", "Gamma", "Delta", "Theta", "Lambda",
                                    "Xi", "Pi", "Sigma", "Upsilon", "Phi", "Psi", "Omega", "ell"};
    return in_list(n, k, sizeof k / sizeof k[0]);
}

// Commands that say nothing: spacing, sizes, styles.
static bool Silent(StrView n) {
    static const char *const k[] = {",",  ";",  "!",  ":",  " ",  "left",  "right",  "big",  "Big",  "bigg",  "Bigg",
                                    "bigl", "bigr", "Bigl", "Bigr", "biggl", "biggr", "displaystyle", "textstyle", "scriptstyle",
                                    "limits", "nolimits", "nonumber", "notag", "quad", "hfill", "hspace", "vspace", "phantom",
                                    "color", "tag", "label", "mathstrut", "strut", "middle"};
    return in_list(n, k, sizeof k / sizeof k[0]);
}

static bool IsFont(StrView n) {
    static const char *const k[] = {"mathbf", "boldsymbol", "bm", "mathrm", "mathit", "mathsf", "mathtt", "mathcal", "mathbb",
                                    "mathfrak", "pmb", "underline", "boxed", "mbox", "text", "textbf", "textit", "textrm"};
    return in_list(n, k, sizeof k / sizeof k[0]);
}

typedef struct Speaker {
    Str out;
    // Whether what was just said can be applied to something in brackets: f(x), E[Y], \log(...).
    bool after_function;
    // ... or a letter of any kind (then `a(\phi)` is "a of phi" when the
    // brackets hold no sum or relation), or a number (`8(0.5)`: a product).
    bool after_letter, after_number;
} Speaker;

static void speaker_list(Speaker *sp, const Node *list, size_t len);

static char out_back(const Speaker *sp) { return sp->out.ptr[sp->out.len - 1]; }

static void Say(Speaker *sp, StrView words) {
    if (words.len == 0) return;
    const bool punct = words.ptr[0] == ',' || words.ptr[0] == ';' || words.ptr[0] == '.' || words.ptr[0] == ':';
    if (sp->out.len > 0 && out_back(sp) != ' ' && !punct) str_push(&sp->out, ' ');
    // (No two commas in a row, and none at the start.)
    if (punct) {
        while (sp->out.len > 0 && out_back(sp) == ' ') str_truncate(&sp->out, sp->out.len - 1);
        if (sp->out.len == 0 || out_back(sp) == ',' || out_back(sp) == ';' || out_back(sp) == ':') return;
    }
    str_append(&sp->out, words);
}

static void say_cstr(Speaker *sp, const char *words) { Say(sp, sv_from_cstr(words)); }

// Says the concatenation of `n` pieces.
static void say_parts(Speaker *sp, size_t n, const StrView *parts) {
    Str t = STR_INIT;
    for (size_t k = 0; k < n; k++) str_append(&t, parts[k]);
    Say(sp, str_view(&t));
    str_free(&t);
}
#define SAY_CAT(sp, ...) say_parts((sp), sizeof((StrView[]){__VA_ARGS__}) / sizeof(StrView), (StrView[]){__VA_ARGS__})

static Str speaker_done(Speaker *sp) {
    while (sp->out.len > 0 && (out_back(sp) == ' ' || out_back(sp) == ',' || out_back(sp) == ';'))
        str_truncate(&sp->out, sp->out.len - 1);
    return sp->out;
}

MEP_TLS_DEFINE(static, int, nesting)
#ifdef __TINYC__
#define nesting (*nesting_slot())
#endif

static Str Text(const Node *list, size_t len) {
    // (Brackets inside brackets inside brackets: not followed for ever.)
    if (nesting > 80) return (Str)STR_INIT;
    ++nesting;
    Speaker s;
    memset(&s, 0, sizeof s);
    speaker_list(&s, list, len);
    --nesting;
    return speaker_done(&s);
}

static Str text_of(const NodeList *l) { return Text(l->items, l->len); }

static int WordCount(const Str *t) {
    int n = 0;
    bool in = false;
    for (size_t k = 0; k < t->len; k++) {
        const bool sp = t->ptr[k] == ' ';
        if (!sp && !in) ++n;
        in = !sp;
    }
    return n;
}

// The plain characters of a list ("-1", "(t)") appended to `t`; false (with
// `t` emptied) if it holds anything else.
static bool plain_into(const Node *list, size_t len, Str *t) {
    for (size_t k = 0; k < len; k++) {
        const Node *n = &list[k];
        if (n->has_sub || n->has_sup || n->primes) goto fail;
        if (n->kind == NODE_CHAR) str_append(t, str_view(&n->text));
        else if (n->kind == NODE_COMMAND && n->children.len == 0) {
            str_push(t, '\\');
            str_append(t, str_view(&n->text));
        } else if (n->kind == NODE_COMMAND && IsFont(str_view(&n->text)) && n->children.len == 1) {
            Str inner = STR_INIT;
            plain_into(n->children.items[0].children.items, n->children.items[0].children.len, &inner);
            str_append(t, str_view(&inner));
            str_free(&inner);
        } else goto fail;
    }
    return true;
fail:
    str_clear(t);
    return false;
}

static Str Plain(const Node *list, size_t len) {
    Str t = STR_INIT;
    plain_into(list, len, &t);
    return t;
}

static Str plain_of(const NodeList *l) { return Plain(l->items, l->len); }

static void Scripts(Speaker *sp, const Node *n, bool big_operator) {
    if (big_operator) {
        // "the sum from i equals 1 to n of" / "the sum over i of"
        if (n->has_sub && n->has_sup) {
            Str a = text_of(&n->sub), b = text_of(&n->sup);
            SAY_CAT(sp, SV_LIT("from "), str_view(&a), SV_LIT(" to "), str_view(&b));
            str_free(&a);
            str_free(&b);
        } else if (n->has_sub) {
            Str a = text_of(&n->sub);
            SAY_CAT(sp, SV_LIT("over "), str_view(&a));
            str_free(&a);
        } else if (n->has_sup) {
            Str b = text_of(&n->sup);
            SAY_CAT(sp, SV_LIT("to "), str_view(&b));
            str_free(&b);
        }
        say_cstr(sp, "of");
        return;
    }
    if (n->has_sub) {
        Str plain = plain_of(&n->sub);
        Str t = STR_INIT;
        if (is_eq(&plain, "\\max")) str_append_cstr(&t, "max");
        else if (is_eq(&plain, "\\min")) str_append_cstr(&t, "min");
        else t = text_of(&n->sub);
        // A plain index is just said after its letter: "x i", "theta 0".
        if (WordCount(&t) <= 1) Say(sp, str_view(&t));
        else SAY_CAT(sp, SV_LIT("sub "), str_view(&t), SV_LIT(","));
        str_free(&t);
        str_free(&plain);
    }
    for (int p = 0; p < n->primes; ++p) say_cstr(sp, "prime");
    if (n->has_sup) {
        Str plain = plain_of(&n->sup);
        if (is_eq(&plain, "2")) say_cstr(sp, "squared");
        else if (is_eq(&plain, "3")) say_cstr(sp, "cubed");
        else if (is_eq(&plain, "\\top") || is_eq(&plain, "T") || is_eq(&plain, "\\intercal")) say_cstr(sp, "transpose");
        else if (is_eq(&plain, "-1")) say_cstr(sp, "inverse");
        else if (is_eq(&plain, "-\\top") || is_eq(&plain, "-T")) say_cstr(sp, "inverse transpose");
        else if (is_eq(&plain, "*") || is_eq(&plain, "\\ast") || is_eq(&plain, "\\star")) say_cstr(sp, "star");
        else if (is_eq(&plain, "*\\top") || is_eq(&plain, "\\ast\\top")) say_cstr(sp, "star transpose");
        else if (is_eq(&plain, "\\prime")) say_cstr(sp, "prime");
        else if (is_eq(&plain, "\\circ")) say_cstr(sp, "degrees");
        else if (is_eq(&plain, "1/2")) say_cstr(sp, "to the one half");
        else if (is_eq(&plain, "-1/2")) say_cstr(sp, "to the minus one half");
        else if (plain.len >= 2 && plain.ptr[0] == '(' && plain.ptr[plain.len - 1] == ')') {
            Str t = Text(n->sup.items + 1, n->sup.len - 2);
            SAY_CAT(sp, SV_LIT("superscript "), str_view(&t), SV_LIT(","));
            str_free(&t);
        } else {
            Str t = text_of(&n->sup);
            if (t.len > 0) SAY_CAT(sp, SV_LIT("to the "), str_view(&t), WordCount(&t) > 1 ? SV_LIT(",") : SV_LIT(""));
            str_free(&t);
        }
        str_free(&plain);
    }
}

static bool char_is(const Node *n, const char *lit) { return n->kind == NODE_CHAR && is_eq(&n->text, lit); }

// The nodes from an opening bracket at list[at] to its match: says
// them, and returns the index of the closing one (or the last node).
static size_t Bracket(Speaker *sp, const Node *list, size_t len, size_t at, const char *open, const char *close) {
    int level = 0;
    size_t end = at;
    for (size_t k = at; k < len; ++k) {
        if (char_is(&list[k], open)) ++level;
        else if (char_is(&list[k], close) && --level == 0) {
            end = k;
            break;
        }
        end = k;
    }
    const bool closed = end > at && char_is(&list[end], close);
    const Node *inner = list + at + 1;
    const size_t inner_len = (closed ? end : end + 1) - (at + 1);
    Str t = Text(inner, inner_len);
    bool top_operator = false;
    int top_comma = 0;
    int depth = 0;
    for (size_t k = 0; k < inner_len; k++) {
        const Node *n = &inner[k];
        const StrView nt = str_view(&n->text);
        if (n->kind == NODE_COMMAND && depth == 0 && Word(nt) && !IsGreek(nt) && !sv_eq_cstr(nt, "top") && !sv_eq_cstr(nt, "prime") &&
            !sv_eq_cstr(nt, "log") && !sv_eq_cstr(nt, "exp") && !sv_eq_cstr(nt, "partial") && !sv_eq_cstr(nt, "nabla") &&
            !sv_eq_cstr(nt, "infty"))
            top_operator = true;
        if (n->kind != NODE_CHAR) continue;
        if (sv_eq_cstr(nt, "(") || sv_eq_cstr(nt, "[")) ++depth;
        else if (sv_eq_cstr(nt, ")") || sv_eq_cstr(nt, "]")) --depth;
        else if (sv_eq_cstr(nt, ",") && depth == 0) ++top_comma;
        else if (depth == 0 && (sv_eq_cstr(nt, "+") || sv_eq_cstr(nt, "-") || sv_eq_cstr(nt, "=") || sv_eq_cstr(nt, "<") ||
                                sv_eq_cstr(nt, ">")))
            top_operator = true;
    }
    const bool applied = sp->after_function || (sp->after_letter && !top_operator);
    // ("the trace of" already says "of".)
    const bool said_of = sp->out.len >= 3 && memcmp(sp->out.ptr + sp->out.len - 3, " of", 3) == 0;
    const int words = WordCount(&t);
    if (applied) SAY_CAT(sp, said_of ? SV_LIT("") : SV_LIT("of "), str_view(&t), words > 1 ? SV_LIT(",") : SV_LIT(""));
    else if (sp->after_number && words <= 1) SAY_CAT(sp, SV_LIT("times "), str_view(&t));
    else if (words <= 1) Say(sp, str_view(&t));
    else if (top_comma) SAY_CAT(sp, top_comma == 1 ? SV_LIT("the pair ") : SV_LIT("the tuple "), str_view(&t), SV_LIT(","));
    else SAY_CAT(sp, SV_LIT("the quantity "), str_view(&t), SV_LIT(","));
    str_free(&t);
    sp->after_function = sp->after_letter = sp->after_number = false;
    // The bracket's own scripts: "(X transpose X) inverse".
    if (closed) Scripts(sp, &list[end], false);
    return end;
}

// `\| ... \|` and `| ... |` around something: its norm, its absolute value.
static bool Bars(Speaker *sp, const Node *list, size_t len, size_t at, size_t *end) {
    const Node *open = &list[at];
    const bool norm = open->kind == NODE_COMMAND && is_eq(&open->text, "|");
    if (!norm && !char_is(open, "|")) return false;
    if (open->has_sub || open->has_sup) return false;
    for (size_t k = at + 1; k < len; ++k) {
        const Node *n = &list[k];
        const bool same = norm ? (n->kind == NODE_COMMAND && is_eq(&n->text, "|")) : char_is(n, "|");
        if (!same) continue;
        if (k == at + 1) return false;
        Str t = Text(list + at + 1, k - (at + 1));
        SAY_CAT(sp, norm ? SV_LIT("the norm of ") : SV_LIT("the absolute value of "), str_view(&t), SV_LIT(","));
        str_free(&t);
        Scripts(sp, n, false);
        *end = k;
        return true;
    }
    return false;
}

static void speaker_one(Speaker *sp, const Node *n);

static void speaker_list(Speaker *sp, const Node *list, size_t len) {
    for (size_t k = 0; k < len; ++k) {
        const Node *n = &list[k];
        if (char_is(n, "(") || char_is(n, "[")) {
            const bool paren = is_eq(&n->text, "(");
            k = Bracket(sp, list, len, k, paren ? "(" : "[", paren ? ")" : "]");
            continue;
        }
        size_t end = k;
        if (Bars(sp, list, len, k, &end)) {
            k = end;
            sp->after_function = sp->after_letter = sp->after_number = false;
            continue;
        }
        speaker_one(sp, n);
    }
}

// The argument `k` of a command, said; "" when it has none.
static Str arg_text(const Node *n, size_t k) {
    if (k < n->children.len) return text_of(&n->children.items[k].children);
    return (Str)STR_INIT;
}

static void say_command_arg(Speaker *sp, const Node *n, size_t k) {
    Str a = arg_text(n, k);
    Say(sp, str_view(&a));
    str_free(&a);
}

static void say_arg_then(Speaker *sp, const Node *n, const char *suffix) {
    Str a = arg_text(n, 0);
    SAY_CAT(sp, str_view(&a), sv_from_cstr(suffix));
    str_free(&a);
}

static bool function_letter(const Str *plain) { return plain->len == 1 && strchr("fghFGLNEPVQbacsq", plain->ptr[0]) != NULL; }

// Returns whether the command names something applied to what follows.
static bool Command(Speaker *sp, const Node *n) {
    const StrView c = str_view(&n->text);
    if (sv_eq_cstr(c, "frac") || sv_eq_cstr(c, "tfrac") || sv_eq_cstr(c, "dfrac")) {
        Str a = arg_text(n, 0), b = arg_text(n, 1);
        if (WordCount(&a) <= 1 && WordCount(&b) <= 1) SAY_CAT(sp, str_view(&a), SV_LIT(" over "), str_view(&b));
        else SAY_CAT(sp, SV_LIT("the fraction "), str_view(&a), SV_LIT(", over "), str_view(&b), SV_LIT(","));
        str_free(&a);
        str_free(&b);
        return false;
    }
    if (sv_eq_cstr(c, "binom")) {
        Str a = arg_text(n, 0), b = arg_text(n, 1);
        SAY_CAT(sp, str_view(&a), SV_LIT(" choose "), str_view(&b));
        str_free(&a);
        str_free(&b);
        return false;
    }
    if (sv_eq_cstr(c, "sqrt")) {
        Str index = arg_text(n, 1);
        Str a = arg_text(n, 0);
        const bool comma = WordCount(&a) > 1;
        if (index.len == 0) SAY_CAT(sp, SV_LIT("the square root of "), str_view(&a), comma ? SV_LIT(",") : SV_LIT(""));
        else SAY_CAT(sp, SV_LIT("the "), str_view(&index), SV_LIT("-th root of "), str_view(&a), comma ? SV_LIT(",") : SV_LIT(""));
        str_free(&index);
        str_free(&a);
        return false;
    }
    if (sv_eq_cstr(c, "hat") || sv_eq_cstr(c, "widehat")) return say_arg_then(sp, n, " hat"), false;
    if (sv_eq_cstr(c, "bar") || sv_eq_cstr(c, "overline")) return say_arg_then(sp, n, " bar"), false;
    if (sv_eq_cstr(c, "tilde") || sv_eq_cstr(c, "widetilde")) return say_arg_then(sp, n, " tilde"), false;
    if (sv_eq_cstr(c, "dot")) return say_arg_then(sp, n, " dot"), false;
    if (sv_eq_cstr(c, "ddot")) return say_arg_then(sp, n, " double dot"), false;
    if (sv_eq_cstr(c, "vec")) {
        Str a = arg_text(n, 0);
        SAY_CAT(sp, SV_LIT("vector "), str_view(&a));
        str_free(&a);
        return false;
    }
    if (sv_eq_cstr(c, "operatorname")) {
        Str name = n->children.len == 0 ? (Str)STR_INIT : plain_of(&n->children.items[0].children);
        static const WordEntry k[] = {
            {"tr", "the trace of"}, {"diag", "diag"}, {"rank", "the rank of"}, {"Var", "the variance of"},
            {"Cov", "the covariance of"}, {"SD", "the standard deviation of"}, {"logit", "logit"},
            {"Bernoulli", "Bernoulli"}, {"Poisson", "Poisson"}, {"argmin", "the minimizer"}, {"argmax", "the maximizer"}};
        const char *word = NULL;
        for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
            if (is_eq(&name, k[i].name)) word = k[i].word;
        if (word) say_cstr(sp, word);
        else if (name.len == 0) say_command_arg(sp, n, 0);
        else Say(sp, str_view(&name));
        str_free(&name);
        return true;
    }
    if (sv_eq_cstr(c, "mathrm") || sv_eq_cstr(c, "text") || sv_eq_cstr(c, "mbox") || sv_eq_cstr(c, "textrm") ||
        sv_eq_cstr(c, "textbf") || sv_eq_cstr(c, "textit")) {
        Str t = n->children.len == 0 ? (Str)STR_INIT : plain_of(&n->children.items[0].children);
        Str said = t.len == 0 ? arg_text(n, 0) : str_from(str_view(&t));
        str_free(&t);
        // (Trim: \text{ known} )
        size_t lead = 0;
        while (lead < said.len && said.ptr[lead] == ' ') ++lead;
        str_erase(&said, 0, lead);
        while (said.len > 0 && said.ptr[said.len - 1] == ' ') str_truncate(&said, said.len - 1);
        Say(sp, str_view(&said));
        // An upright name is a function's (SSE, logit) when brackets follow.
        const bool fn = sv_eq_cstr(c, "mathrm") && said.len > 0 && sv_find_char(str_view(&said), ' ', 0) == SV_NPOS;
        str_free(&said);
        return fn;
    }
    if (IsFont(c)) {
        say_command_arg(sp, n, 0);
        Str plain = n->children.len == 0 ? (Str)STR_INIT : plain_of(&n->children.items[0].children);
        const bool fn = function_letter(&plain);
        str_free(&plain);
        return fn;
    }
    if (sv_eq_cstr(c, "underbrace") || sv_eq_cstr(c, "overbrace")) return say_command_arg(sp, n, 0), false;
    if (sv_eq_cstr(c, "overset") || sv_eq_cstr(c, "stackrel") || sv_eq_cstr(c, "underset")) {
        // What sits above qualifies what is below: "is distributed as, iid,".
        Str a = arg_text(n, 1), b = arg_text(n, 0);
        SAY_CAT(sp, str_view(&a), SV_LIT(", "), str_view(&b), SV_LIT(","));
        str_free(&a);
        str_free(&b);
        return false;
    }
    if (sv_eq_cstr(c, "textcolor")) return say_command_arg(sp, n, 1), false;
    if (sv_eq_cstr(c, "qquad")) return say_cstr(sp, ";"), false;
    if (sv_eq_cstr(c, "sum")) return say_cstr(sp, "the sum"), false;
    if (sv_eq_cstr(c, "prod")) return say_cstr(sp, "the product"), false;
    if (sv_eq_cstr(c, "int")) return say_cstr(sp, "the integral"), false;
    if (sv_eq_cstr(c, "|")) return say_cstr(sp, "norm"), false;
    if (Silent(c)) return sp->after_function;  // (spacing between a function and its bracket: \exp\!\left( )
    const char *w = Word(c);
    if (w) {
        say_cstr(sp, w);
        return sv_eq_cstr(c, "log") || sv_eq_cstr(c, "ln") || sv_eq_cstr(c, "exp") || sv_eq_cstr(c, "sin") || sv_eq_cstr(c, "cos") ||
               sv_eq_cstr(c, "tan") || sv_eq_cstr(c, "ell") || sv_eq_cstr(c, "Pr") || sv_eq_cstr(c, "det") || sv_eq_cstr(c, "dim") ||
               sv_eq_cstr(c, "tr");
    }
    Say(sp, c);  // (not a command this knows: its name)
    return false;
}

static void say_cells(Speaker *sp, const NodeList *cell) {
    Str t = text_of(cell);
    Say(sp, str_view(&t));
    str_free(&t);
}

static void Environment(Speaker *sp, const Node *n) {
    const StrView e = str_view(&n->text);
    const bool matrix = sv_find(e, SV_LIT("matrix"), 0) != SV_NPOS || sv_eq_cstr(e, "array");
    if (!matrix) {
        // aligned, cases, gathered ...: its lines, one after another.
        for (size_t r = 0; r < n->rows.len; ++r) {
            for (size_t c = 0; c < n->rows.items[r].len; c++) speaker_list(sp, n->rows.items[r].items[c].items, n->rows.items[r].items[c].len);
            if (r + 1 < n->rows.len) say_cstr(sp, ";");
        }
        return;
    }
    size_t cols = 0;
    for (size_t r = 0; r < n->rows.len; ++r)
        if (n->rows.items[r].len > cols) cols = n->rows.items[r].len;
    if (cols <= 1) {
        say_cstr(sp, "the vector");
        for (size_t r = 0; r < n->rows.len; ++r) {
            if (n->rows.items[r].len > 0) say_cells(sp, &n->rows.items[r].items[0]);
            if (r + 1 < n->rows.len) say_cstr(sp, ",");
        }
        say_cstr(sp, ",");
        return;
    }
    if (n->rows.len == 1) {
        say_cstr(sp, "the row vector");
        for (size_t c = 0; c < n->rows.items[0].len; ++c) {
            say_cells(sp, &n->rows.items[0].items[c]);
            if (c + 1 < n->rows.items[0].len) say_cstr(sp, ",");
        }
        say_cstr(sp, ",");
        return;
    }
    say_cstr(sp, "the matrix with rows");
    for (size_t r = 0; r < n->rows.len; ++r) {
        for (size_t c = 0; c < n->rows.items[r].len; ++c) {
            say_cells(sp, &n->rows.items[r].items[c]);
            if (c + 1 < n->rows.items[r].len) say_cstr(sp, ",");
        }
        if (r + 1 < n->rows.len) say_cstr(sp, ";");
    }
    say_cstr(sp, ",");
}

static void speaker_one(Speaker *sp, const Node *n) {
    bool function = false;
    bool letter = false, number = false;
    const StrView nt = str_view(&n->text);
    switch (n->kind) {
        case NODE_CHAR: {
            if (nt.len == 0) break;
            if (sv_eq_cstr(nt, "=")) say_cstr(sp, "equals");
            else if (sv_eq_cstr(nt, "+")) say_cstr(sp, "plus");
            else if (sv_eq_cstr(nt, "-")) say_cstr(sp, "minus");
            else if (sv_eq_cstr(nt, "<")) say_cstr(sp, "is less than");
            else if (sv_eq_cstr(nt, ">")) say_cstr(sp, "is greater than");
            else if (sv_eq_cstr(nt, "/")) say_cstr(sp, "over");
            else if (sv_eq_cstr(nt, "*")) say_cstr(sp, "times");
            else if (sv_eq_cstr(nt, "!")) say_cstr(sp, "factorial");
            else if (sv_eq_cstr(nt, "|")) say_cstr(sp, "given");
            else if (sv_eq_cstr(nt, ":")) say_cstr(sp, ":");
            else if (sv_eq_cstr(nt, ",")) say_cstr(sp, ",");
            else if (sv_eq_cstr(nt, ";")) say_cstr(sp, ";");
            else if (sv_eq_cstr(nt, ".")) say_cstr(sp, ".");
            else if (sv_eq_cstr(nt, ")") || sv_eq_cstr(nt, "]") || sv_eq_cstr(nt, "~") || sv_eq_cstr(nt, "&")) break;
            else {
                Say(sp, nt);
                function = nt.len == 1 && strchr("fghFGLNEPVQbacsq", nt.ptr[0]) != NULL;
                number = isdigit((unsigned char)nt.ptr[0]) != 0;
                letter = !number && (nt.len > 1 || isalpha((unsigned char)nt.ptr[0]));
            }
            break;
        }
        case NODE_GROUP: {
            Str t = text_of(&n->children);
            Say(sp, str_view(&t));
            str_free(&t);
            break;
        }
        case NODE_ENVIRONMENT: Environment(sp, n); break;
        case NODE_COMMAND:
            function = Command(sp, n);
            // (A Greek letter, a letter in some font, a letter with a hat.)
            letter = !Silent(nt) && (IsFont(nt) || sv_eq_cstr(nt, "hat") || sv_eq_cstr(nt, "bar") || sv_eq_cstr(nt, "tilde") ||
                                     sv_eq_cstr(nt, "operatorname") || (Word(nt) && IsGreek(nt)));
            if (Silent(nt)) letter = sp->after_letter, number = sp->after_number;
            break;
    }
    const bool big = n->kind == NODE_COMMAND &&
                     (sv_eq_cstr(nt, "sum") || sv_eq_cstr(nt, "prod") || sv_eq_cstr(nt, "int") || sv_eq_cstr(nt, "min") ||
                      sv_eq_cstr(nt, "max") || sv_eq_cstr(nt, "lim") || sv_eq_cstr(nt, "sup") || sv_eq_cstr(nt, "inf") ||
                      sv_eq_cstr(nt, "bigcup") || sv_eq_cstr(nt, "bigcap") || sv_eq_cstr(nt, "arg"));
    if (n->kind == NODE_COMMAND && (sv_eq_cstr(nt, "underbrace") || sv_eq_cstr(nt, "overbrace"))) {
        // "x, which is y,": the brace's label says what the piece is.
        const bool under = sv_eq_cstr(nt, "underbrace");
        Str label = text_of(under ? &n->sub : &n->sup);
        if (label.len > 0) SAY_CAT(sp, SV_LIT(", which is "), str_view(&label), SV_LIT(","));
        else say_cstr(sp, ",");
        str_free(&label);
        Node rest = *n;  // (a shallow copy: Scripts only reads it)
        if (under) rest.has_sub = false;
        else rest.has_sup = false;
        Scripts(sp, &rest, false);
    } else if (big && (n->has_sub || n->has_sup)) {
        Scripts(sp, n, true);
    } else {
        Scripts(sp, n, false);
    }
    sp->after_function = function && !n->has_sup;
    sp->after_letter = letter && !n->has_sup;
    sp->after_number = number && !n->has_sup && !n->has_sub;
}

Str math_speak(StrView tex) {
    Parser p = {tex.ptr ? tex.ptr : "", tex.len, 0, 0};
    NodeList list = ARRAY_INIT;
    // (A stray closing brace must not stop the reading.)
    while (p.i < p.len) {
        NodeList part = parser_list(&p, false);
        list_append_move(&list, &part);
        if (p.i < p.len) ++p.i;
    }
    Speaker s;
    memset(&s, 0, sizeof s);
    speaker_list(&s, list.items, list.len);
    list_free(&list);
    return speaker_done(&s);
}
