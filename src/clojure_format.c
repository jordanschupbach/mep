#include "clojure_format.h"

#include <stdint.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "clojure_reader.h"

// cljfmt's rules (cljfmt.core, 0.16): the whitespace passes work on the
// gaps between tokens; indentation works line by line, top down, on the
// already re-indented text, as cljfmt's zipper walk does.

typedef ARRAY(size_t) Offsets;
typedef ARRAY(StrView) Views;

static bool is_ws(char c) { return c == ' ' || c == '\t' || c == ',' || c == '\n' || c == '\r' || c == '\f'; }

// The text split at '\n' (views into it).
static Views split_lines(StrView text) {
    Views lines = ARRAY_INIT;
    size_t p = 0;
    for (;;) {
        const size_t nl = sv_find_char(text, '\n', p);
        if (nl == SV_NPOS) {
            array_push(&lines, sv_tail(text, p));
            break;
        }
        array_push(&lines, sv_sub(text, p, nl - p));
        p = nl + 1;
    }
    return lines;
}

static CljReadResult read_text(StrView text) {
    Views lines = split_lines(text);
    CljReadResult r = clj_read(lines.items, lines.len, false);
    array_free(&lines);
    return r;
}

// Offsets <-> (line, col) over a text.
typedef struct Text {
    StrView s;
    Offsets starts;
} Text;

static Text text_make(StrView s) {
    Text t = {s, ARRAY_INIT};
    array_push(&t.starts, 0);
    for (size_t k = 0; k < s.len; k++) {
        if (s.ptr[k] == '\n') array_push(&t.starts, k + 1);
    }
    return t;
}

static size_t text_off(const Text *t, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= t->starts.len) return t->s.len;
    const size_t off = t->starts.items[(size_t)line] + (size_t)col;
    return off < t->s.len ? off : t->s.len;
}

static int text_line(const Text *t, size_t off) {
    size_t lo = 0, hi = t->starts.len;  // upper_bound
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (t->starts.items[mid] <= off) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo - 1;
}

typedef enum TokKind { TK_OPEN, TK_CLOSE, TK_ATOM, TK_PREFIX, TK_COMMENT, TK_DISCARD } TokKind;

typedef struct Tok {
    size_t a, b;
    TokKind k;
    int node;
} Tok;

typedef ARRAY(Tok) Toks;

static bool is_collection(CljNodeKind k) {
    switch (k) {
        case CLJ_NODE_LIST:
        case CLJ_NODE_VECTOR:
        case CLJ_NODE_MAP:
        case CLJ_NODE_SET:
        case CLJ_NODE_FN:
        case CLJ_NODE_READ_COND:
        case CLJ_NODE_READ_COND_SPLICING:
        case CLJ_NODE_NS_MAP: return true;
        default: return false;
    }
}

typedef struct Tree {
    const CljReadResult *r;
    const Text *t;
    Toks toks;
    Offsets visual;  // per node: where it starts, its metadata included
} Tree;

static size_t tree_start(const Tree *tr, int k) {
    const CljRange rg = clj_at(tr->r, k)->range;
    return text_off(tr->t, rg.line, rg.col);
}

static size_t tree_end(const Tree *tr, int k) {
    const CljRange rg = clj_at(tr->r, k)->range;
    return text_off(tr->t, rg.end_line, rg.end_col);
}

static int tok_cmp(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const size_t a = ((const Tok *)x)->a, b = ((const Tok *)y)->a;
    return a < b ? -1 : a > b ? 1 : 0;
}

static void push_tok(Tree *tr, size_t a, size_t b, TokKind k, int node) {
    const Tok tok = {a, b, k, node};
    array_push(&tr->toks, tok);
}

static void tree_collect(Tree *tr, int node) {
    const CljNode *n = clj_at(tr->r, node);
    const char *s = tr->t->s.ptr;
    size_t vis = tree_start(tr, node);
    for (size_t i = 0; i < n->meta.len; i++) {
        const int m = n->meta.items[i];
        // The caret before the metadata form (whitespace may follow it).
        size_t c = tree_start(tr, m);
        while (c > 0 && is_ws(s[c - 1])) c--;
        if (c > 0) c--;
        const size_t ca = c > 0 && s[c] == '^' && s[c - 1] == '#' ? c - 1 : c;
        push_tok(tr, ca, c + 1, TK_PREFIX, m);
        if (ca < vis) vis = ca;
        tree_collect(tr, m);
    }
    tr->visual.items[(size_t)node] = vis;
    const size_t a = tree_start(tr, node), b = tree_end(tr, node);
    if (is_collection(n->kind)) {
        size_t oe = a;
        while (oe < b && s[oe] != '(' && s[oe] != '[' && s[oe] != '{') oe++;
        push_tok(tr, a, oe + 1, TK_OPEN, node);
        for (size_t i = 0; i < n->kids.len; i++) tree_collect(tr, n->kids.items[i]);
        push_tok(tr, b - 1, b, TK_CLOSE, node);
        return;
    }
    switch (n->kind) {
        case CLJ_NODE_QUOTE:
        case CLJ_NODE_SYNTAX_QUOTE:
        case CLJ_NODE_UNQUOTE:
        case CLJ_NODE_UNQUOTE_SPLICING:
        case CLJ_NODE_DEREF:
        case CLJ_NODE_VAR:
        case CLJ_NODE_READ_EVAL:
        case CLJ_NODE_TAGGED:
            push_tok(tr, a, a + n->text.len, TK_PREFIX, node);
            for (size_t i = 0; i < n->kids.len; i++) tree_collect(tr, n->kids.items[i]);
            return;
        default: push_tok(tr, a, b, TK_ATOM, node); return;
    }
}

static void tree_init(Tree *tr, const CljReadResult *r, const Text *t) {
    tr->r = r;
    tr->t = t;
    tr->toks = (Toks)ARRAY_INIT;
    tr->visual = (Offsets)ARRAY_INIT;
    array_resize(&tr->visual, r->nodes.len);
    for (size_t k = 0; k < r->nodes.len; k++) tr->visual.items[k] = tree_start(tr, (int)k);
    for (size_t i = 0; i < r->top.len; i++) tree_collect(tr, r->top.items[i]);
    for (size_t i = 0; i < r->discarded.len; i++) tree_collect(tr, r->discarded.items[i]);
    for (size_t i = 0; i < r->comments.len; i++) {
        const CljRange c = r->comments.items[i].range;
        push_tok(tr, text_off(t, c.line, c.col), text_off(t, c.end_line, c.end_col), TK_COMMENT, -1);
    }
    sort_like_std(tr->toks.items, tr->toks.len, sizeof(Tok), tok_cmp, NULL);
}

static void tree_free(Tree *tr) {
    array_free(&tr->toks);
    array_free(&tr->visual);
}

// Splits the gaps' "#_" markers into tokens; false if a gap holds anything else.
static bool tree_markers(Tree *tr) {
    Toks extra = ARRAY_INIT;
    const StrView s = tr->t->s;
    size_t prev = 0;
    for (size_t k = 0; k <= tr->toks.len; k++) {
        const size_t next = k < tr->toks.len ? tr->toks.items[k].a : s.len;
        for (size_t p = prev; p < next; p++) {
            if (is_ws(s.ptr[p]) || (unsigned char)s.ptr[p] < 0x20) continue;
            if (p + 1 < s.len && s.ptr[p] == '#' && s.ptr[p + 1] == '_') {
                const Tok tok = {p, p + 2, TK_DISCARD, -1};
                array_push(&extra, tok);
                p++;
                continue;
            }
            array_free(&extra);
            return false;
        }
        if (k < tr->toks.len && tr->toks.items[k].b > prev) prev = tr->toks.items[k].b;
    }
    for (size_t i = 0; i < extra.len; i++) array_push(&tr->toks, extra.items[i]);
    array_free(&extra);
    sort_like_std(tr->toks.items, tr->toks.len, sizeof(Tok), tok_cmp, NULL);
    return true;
}

// --- the whitespace passes ------------------------------------------------------------

static bool ends_element(TokKind k) { return k == TK_ATOM || k == TK_CLOSE; }
static bool starts_element(TokKind k) { return k == TK_OPEN || k == TK_ATOM || k == TK_PREFIX || k == TK_DISCARD; }

static void pop_blanks(Str *s) {
    while (s->len && (s->ptr[s->len - 1] == ' ' || s->ptr[s->len - 1] == '\t')) str_truncate(s, s->len - 1);
}

// Appends the gap between two tokens, fixed.
static void fix_gap(Str *out, StrView gap, const Tok *prev, const Tok *next, StrView prev_text, StrView next_text,
                    bool top_level) {
    if (prev->k == TK_OPEN && next->k != TK_COMMENT) return;
    // Nothing between a reader macro and its form (`@ (x)` is `@(x)`, `#_`
    // newline `(f)` is `#_(f)`) -- but `~ @x` must not become `~@x`, and a
    // tagged literal's tag keeps its space.
    const bool prefixish = prev->k == TK_PREFIX || prev->k == TK_DISCARD;
    if (prefixish && next->k != TK_COMMENT && prev_text.ptr[0] != '#') {
        if (sv_eq_cstr(prev_text, "~") && next_text.len && next_text.ptr[0] == '@') str_push(out, ' ');
        return;
    }
    if (prefixish && next->k != TK_COMMENT &&
        (sv_eq_cstr(prev_text, "#_") || sv_eq_cstr(prev_text, "#'") || sv_eq_cstr(prev_text, "#=") ||
         sv_eq_cstr(prev_text, "#^"))) {
        return;
    }
    if (next->k == TK_CLOSE && prev->k != TK_COMMENT) return;
    if (next->k == TK_CLOSE && prev->k == TK_COMMENT) {
        str_push(out, '\n');
        return;
    }
    if (sv_find_char(gap, '\n', 0) == SV_NPOS) {
        if (gap.len == 0 && ends_element(prev->k) && starts_element(next->k)) {
            str_push(out, ' ');
            return;
        }
        str_append(out, gap);
        return;
    }
    // Lines: trailing blanks dropped; a run of blank lines is one, and the
    // line after it starts over at column 0 (cljfmt rewrites the run) --
    // except after a top-level comment, where cljfmt keeps them all.
    Str seg = STR_INIT;
    int newlines = 0;
    for (size_t i = 0; i < gap.len; i++) {
        const char c = gap.ptr[i];
        if (c == '\n') {
            pop_blanks(&seg);
            if (newlines == 0) str_append(out, str_view(&seg));  // a comma left on the line keeps it
            str_clear(&seg);
            newlines++;
            continue;
        }
        str_push(&seg, c);
    }
    if (newlines > 2 && !(prev->k == TK_COMMENT && next->k != TK_COMMENT && top_level)) {
        str_append_cstr(out, "\n\n");
    } else {
        for (int i = 0; i < newlines; i++) str_push(out, '\n');
        str_append(out, str_view(&seg));
    }
    str_free(&seg);
}

// --- indentation ---------------------------------------------------------------------------

typedef struct RuleSpec {
    int type;  // 1 block (a = idx), 0 inner (a = depth, b = idx or -1), -1 none
    int a, b;
} RuleSpec;

typedef struct Rule {
    const char *key;  // NULL for a pattern
    int pattern;      // 0 symbol, 1 ^def(?!ault)(?!late)(?!er), 2 ^with-
    RuleSpec specs[2];
} Rule;

// cljfmt's order: deeper :inner rules first, symbols before patterns, then by name.
static const Rule kRules[] = {
    {"letfn", 0, {{1, 1, 0}, {0, 2, 0}}},
    {"defprotocol", 0, {{1, 1, 0}, {0, 1, -1}}},
    {"defrecord", 0, {{1, 2, 0}, {0, 1, -1}}},
    {"deftype", 0, {{1, 2, 0}, {0, 1, -1}}},
    {"extend-protocol", 0, {{1, 1, 0}, {0, 1, -1}}},
    {"extend-type", 0, {{1, 1, 0}, {0, 1, -1}}},
    {"proxy", 0, {{1, 2, 0}, {0, 1, -1}}},
    {"reify", 0, {{0, 0, -1}, {0, 1, -1}}},
    {"ANY", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"DELETE", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"GET", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"HEAD", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"OPTIONS", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"PATCH", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"POST", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"PUT", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"alt!", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"alt!!", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"are", 0, {{1, 2, 0}, {-1, 0, 0}}},
    {"as->", 0, {{1, 2, 0}, {-1, 0, 0}}},
    {"binding", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"bound-fn", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"case", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"catch", 0, {{1, 2, 0}, {-1, 0, 0}}},
    {"comment", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"cond", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"cond->", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"cond->>", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"condp", 0, {{1, 2, 0}, {-1, 0, 0}}},
    {"context", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"def", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defmacro", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defmethod", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defmulti", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defn", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defn-", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defonce", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defroutes", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"defstruct", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"deftest", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"delay", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"do", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"doseq", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"dotimes", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"doto", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"extend", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"fdef", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"finally", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"fn", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"for", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"future", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"go", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"go-loop", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"if", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"if-let", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"if-not", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"if-some", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"let", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"let*", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"let-routes", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"locking", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"loop", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"match", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"ns", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"rfn", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"struct-map", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"testing", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"thread", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"try", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"use-fixtures", 0, {{0, 0, -1}, {-1, 0, 0}}},
    {"when", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"when-first", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"when-let", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"when-not", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"when-some", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"while", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"with-local-vars", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"with-open", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"with-out-str", 0, {{1, 0, 0}, {-1, 0, 0}}},
    {"with-precision", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {"with-redefs", 0, {{1, 1, 0}, {-1, 0, 0}}},
    {NULL, 1, {{0, 0, -1}, {-1, 0, 0}}},
    {NULL, 2, {{0, 0, -1}, {-1, 0, 0}}},
};

static bool key_matches(const Rule *rule, StrView name) {
    if (rule->pattern == 0) return sv_eq_cstr(name, rule->key);
    if (rule->pattern == 2) return sv_starts_with(name, SV_LIT("with-"));
    return sv_starts_with(name, SV_LIT("def")) && !sv_starts_with(name, SV_LIT("default")) &&
           !sv_starts_with(name, SV_LIT("deflate")) && !sv_starts_with(name, SV_LIT("defer"));
}

typedef struct Indenter {
    const CljReadResult *r;
    const Text *t;
    const Tree *tree;
    int *delta;
    bool *done;
    int *enclosing;
} Indenter;

// The current column of an offset (its line already re-indented when above).
// Columns count characters, as cljfmt does, not bytes.
static int char_col(const Indenter *in, size_t off) {
    const int l = text_line(in->t, off);
    int col = 0;
    for (size_t p = in->t->starts.items[(size_t)l]; p < off; p++) {
        if (((unsigned char)in->t->s.ptr[p] & 0xC0) != 0x80) col++;
    }
    return col;
}

static int col_of(const Indenter *in, size_t off) {
    const int l = text_line(in->t, off);
    return char_col(in, off) + (in->done[l] ? in->delta[l] : 0);
}

// The collection whose element (or closer) a token starts, with the
// element's index (kids before it); -1 at the top level.
static void place(const Indenter *in, const Tok *tk, size_t k, int *coll, int *index) {
    *coll = -1;
    *index = 0;
    if (tk->k == TK_CLOSE) {
        *coll = tk->node;
        *index = (int)clj_at(in->r, tk->node)->kids.len;
        return;
    }
    const int best = in->enclosing[k];
    if (best < 0) return;
    *coll = best;
    // Kids are in source order: the count of those starting before the token.
    const CljNodeIndices *kids = &clj_at(in->r, best)->kids;
    size_t lo = 0, hi = kids->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (tree_start(in->tree, kids->items[mid]) < tk->a) lo = mid + 1;
        else hi = mid;
    }
    *index = (int)lo;
}

static int open_len(const Indenter *in, int coll) {
    const size_t a = tree_start(in->tree, coll);
    size_t oe = a;
    const StrView s = in->t->s;
    while (oe < s.len && s.ptr[oe] != '(' && s.ptr[oe] != '[' && s.ptr[oe] != '{') oe++;
    return (int)(oe + 1 - a);
}

static int margin(const Indenter *in, int coll) { return col_of(in, tree_start(in->tree, coll)); }
static int coll_indent(const Indenter *in, int coll) { return margin(in, coll) + open_len(in, coll); }
static int width(const Indenter *in, int coll) { return clj_at(in->r, coll)->kind == CLJ_NODE_FN ? 3 : 2; }

// Past the first argument, under it -- "it" being whatever comes first
// after the head, a #_ form included (cljfmt counts arguments without
// them, but aligns with the next thing after the head).
static int list_indent(const Indenter *in, int coll, int index) {
    const CljNodeIndices *kids = &clj_at(in->r, coll)->kids;
    if (index > 1 && kids->len > 1) {
        size_t at = in->tree->visual.items[(size_t)kids->items[1]];
        const size_t head_end = tree_end(in->tree, kids->items[0]);
        const Toks *toks = &in->tree->toks;
        size_t lo = 0, hi = toks->len;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (toks->items[mid].a < head_end) lo = mid + 1;
            else hi = mid;
        }
        for (size_t j = lo; j < toks->len && toks->items[j].a < at; j++) {
            if (toks->items[j].k == TK_DISCARD) {
                at = toks->items[j].a;
                break;
            }
        }
        return col_of(in, at);
    }
    return coll_indent(in, coll);
}

// The name a collection's first form gives it (a #? head: its first symbol).
static StrView head_name(const Indenter *in, int coll) {
    if (coll < 0 || clj_at(in->r, coll)->kids.len == 0) return (StrView){0};
    int h = clj_at(in->r, coll)->kids.items[0];
    if (clj_at(in->r, h)->kind == CLJ_NODE_READ_COND) {
        const CljNodeIndices *ck = &clj_at(in->r, h)->kids;
        h = ck->len > 1 ? ck->items[1] : -1;
    }
    const CljNode *n = clj_at(in->r, h);
    return n->kind == CLJ_NODE_SYMBOL ? str_view(&n->name) : (StrView){0};
}

static bool first_in_line(const Indenter *in, int node) {
    const size_t v = in->tree->visual.items[(size_t)node];
    const int l = text_line(in->t, v);
    for (size_t p = in->t->starts.items[(size_t)l]; p < v; p++) {
        const char c = in->t->s.ptr[p];
        if (c != ' ' && c != '\t' && c != ',') return false;
    }
    return true;
}

static int container(const Indenter *in, int node) {
    int p = clj_at(in->r, node)->parent;
    while (p >= 0 && !is_collection(clj_at(in->r, p)->kind)) p = clj_at(in->r, p)->parent;
    return p;
}

static int index_in(const Indenter *in, int coll, int node) {
    const CljNodeIndices *kids = &clj_at(in->r, coll)->kids;
    for (size_t k = 0; k < kids->len; k++) {
        if (kids->items[k] == node) return (int)k;
    }
    return -1;
}

static int block(const Indenter *in, const Rule *rule, int idx, int coll, int index) {
    if (!key_matches(rule, head_name(in, coll))) return -1;
    const CljNodeIndices *kids = &clj_at(in->r, coll)->kids;
    const bool after_ok = (size_t)(idx + 1) >= kids->len || first_in_line(in, kids->items[(size_t)(idx + 1)]);
    if (after_ok && index > idx) return margin(in, coll) + width(in, coll);
    return list_indent(in, coll, index);
}

// :inner at depth: the form `depth` levels up from the element (0: the
// element itself) must sit in a form headed by the key.
static int inner(const Indenter *in, const Rule *rule, int depth, int idx, int coll, int index) {
    if (index < 1) return -1;  // the head itself
    int cont = coll;   // the collection holding the depth-0 form
    int top_node = -1;  // the depth-d form (-1: the element itself)
    for (int d = 0; d < depth; d++) {
        top_node = cont;
        cont = container(in, cont);
        if (cont < 0) return -1;
    }
    if (!key_matches(rule, head_name(in, cont))) return -1;
    if (idx >= 0 && depth > 0 && index_in(in, cont, top_node) != idx + 1) return -1;
    return margin(in, coll) + width(in, coll);
}

static int amount(const Indenter *in, const Tok *tk, size_t k) {
    int coll = -1, index = 0;
    place(in, tk, k, &coll, &index);
    if (coll < 0) return 0;
    const CljNodeKind kind = clj_at(in->r, coll)->kind;
    if (kind == CLJ_NODE_READ_COND || kind == CLJ_NODE_READ_COND_SPLICING) return coll_indent(in, coll);
    if (kind != CLJ_NODE_LIST && kind != CLJ_NODE_FN) return coll_indent(in, coll);
    for (size_t i = 0; i < sizeof kRules / sizeof kRules[0]; i++) {
        const Rule *rule = &kRules[i];
        for (int s = 0; s < 2; s++) {
            const RuleSpec *spec = &rule->specs[s];
            if (spec->type < 0) continue;
            const int got = spec->type == 1 ? block(in, rule, spec->a, coll, index)
                                            : inner(in, rule, spec->a, spec->b, coll, index);
            if (got >= 0) return got;
        }
    }
    return list_indent(in, coll, index);
}

// The new indentation of each line, top down; -1 to leave a line alone.
static int *indent_run(const CljReadResult *r, const Text *t, const Tree *tree) {
    const size_t nl = t->starts.len;
    Indenter in = {r, t, tree, xcalloc(nl, sizeof(int)), xcalloc(nl, sizeof(bool)),
                   xcalloc(tree->toks.len + 1, sizeof(int))};
    // Each token's innermost enclosing collection, from the openers and closers.
    {
        ARRAY(int) stack = ARRAY_INIT;
        for (size_t k = 0; k < tree->toks.len; k++) {
            const Tok *tk = &tree->toks.items[k];
            if (tk->k == TK_CLOSE && stack.len) stack.len--;
            in.enclosing[k] = stack.len ? array_last(&stack) : -1;
            if (tk->k == TK_OPEN) array_push(&stack, tk->node);
        }
        array_free(&stack);
    }
    int *out = xmalloc(nl * sizeof(int));
    int *first = xmalloc(nl * sizeof(int));
    bool *inside = xcalloc(nl, sizeof(bool));
    for (size_t l = 0; l < nl; l++) out[l] = first[l] = -1;
    // The token starting each line, if the line does not continue one.
    for (size_t k = 0; k < tree->toks.len; k++) {
        const Tok *tk = &tree->toks.items[k];
        const int la = text_line(t, tk->a), lb = text_line(t, tk->b > tk->a ? tk->b - 1 : tk->a);
        for (int l = la + 1; l <= lb; l++) inside[l] = true;
        if (first[la] < 0) first[la] = (int)k;
    }
    for (size_t l = 0; l < nl; l++) {
        const int k = first[l];
        if (k < 0 || inside[l]) {
            in.done[l] = true;
            continue;
        }
        const Tok *tk = &tree->toks.items[(size_t)k];
        // The token must be the line's first non-blank.
        const int col = char_col(&in, tk->a);
        bool blank_before = true;
        for (size_t p = t->starts.items[l]; p < tk->a; p++) {
            const char c = t->s.ptr[p];
            if (c != ' ' && c != '\t' && c != ',') blank_before = false;
        }
        if (!blank_before || tk->k == TK_COMMENT || l == 0) {
            in.done[l] = true;
            continue;
        }
        const int want = amount(&in, tk, (size_t)k);
        out[l] = want;
        in.delta[l] = want - col;
        in.done[l] = true;
    }
    free(first);
    free(inside);
    free(in.delta);
    free(in.done);
    free(in.enclosing);
    return out;
}

// Compares two token streams the way the check does: kinds and texts, no whitespace.
static void token_signature(const Tree *tree, size_t k, Str *out) {
    const Tok *tk = &tree->toks.items[k];
    StrView s = sv_sub(tree->t->s, tk->a, tk->b - tk->a);
    str_clear(out);
    str_appendf(out, "%d", (int)tk->k);
    if (tk->k == TK_COMMENT) {
        while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r')) s.len--;
    }
    for (size_t i = 0; i < s.len; i++) {
        if (tk->k == TK_OPEN && is_ws(s.ptr[i])) continue;  // `#? (` and `#?(` are one opener
        str_push(out, s.ptr[i]);
    }
}

static bool same_signature(const Tree *x, const Tree *y) {
    if (x->toks.len != y->toks.len) return false;
    Str a = STR_INIT, b = STR_INIT;
    bool same = true;
    for (size_t k = 0; k < x->toks.len && same; k++) {
        token_signature(x, k, &a);
        token_signature(y, k, &b);
        same = sv_eq(str_view(&a), str_view(&b));
    }
    str_free(&a);
    str_free(&b);
    return same;
}

static const char kLayoutError[] = "could not lay this file out without changing it; left as it is";

void clj_format_result_free(CljFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}

static bool only_chars(StrView s, const char *set) {
    for (size_t i = 0; i < s.len; i++) {
        if (!strchr(set, s.ptr[i]) || s.ptr[i] == '\0') return false;
    }
    return true;
}

// Pass 1. The gaps: no whitespace inside brackets, a space between touching
// forms, no trailing blanks, one blank line at most.
static void fix_gaps(const Tree *tree, StrView in, Str *a) {
    const Toks *tk = &tree->toks;
    const StrView lead = sv_sub(in, 0, tk->items[0].a);
    if (!(only_chars(lead, " \t\n,") && sv_find_char(lead, '\n', 0) != SV_NPOS)) str_append(a, lead);
    int depth = 0;
    for (size_t k = 0; k < tk->len; k++) {
        const Tok *cur = &tk->items[k];
        const StrView text = sv_sub(in, cur->a, cur->b - cur->a);
        str_append(a, text);
        if (cur->k == TK_OPEN) depth++;
        if (cur->k == TK_CLOSE) depth--;
        if (k + 1 < tk->len) {
            const Tok *nx = &tk->items[k + 1];
            fix_gap(a, sv_sub(in, cur->b, nx->a - cur->b), cur, nx, text, sv_sub(in, nx->a, nx->b - nx->a),
                    depth == 0);
        }
    }
    // The end: what followed the last form, its lines' trailing blanks dropped.
    const StrView tail = sv_tail(in, array_last(tk).b);
    Str kept = STR_INIT;
    for (size_t i = 0; i < tail.len; i++) {
        if (tail.ptr[i] == '\n') pop_blanks(&kept);
        str_push(&kept, tail.ptr[i]);
    }
    if (only_chars(str_view(&kept), " \t,")) {
        str_clear(&kept);  // no newline: nothing
    } else if (kept.ptr[kept.len - 1] != '\n') {
        const size_t nl = sv_rfind_char(str_view(&kept), '\n');
        str_truncate(&kept, nl == SV_NPOS ? 0 : nl + 1);
    }
    str_append(a, str_view(&kept));
    str_free(&kept);
}

CljFormatResult clj_format(StrView input) {
    CljFormatResult res = {false, str_from(input), STR_INIT, 0};
    Text in = text_make(input);
    CljReadResult r = read_text(input);
    Tree tree = {0};
    Str a = STR_INIT, b = STR_INIT;
    if (r.errors.len) {
        str_set(&res.error, str_view(&r.errors.items[0].message));
        res.error_line = r.errors.items[0].range.line + 1;
        goto done;
    }
    tree_init(&tree, &r, &in);
    if (!tree_markers(&tree)) {
        str_set(&res.error, SV_LIT("could not read this file's layout; left as it is"));
        goto done;
    }
    if (tree.toks.len == 0) {
        res.ok = true;
        goto done;
    }
    fix_gaps(&tree, input, &a);

    // 2. Indentation, top down.
    {
        Text mid = text_make(str_view(&a));
        CljReadResult r2 = read_text(str_view(&a));
        bool failed = r2.errors.len > 0;
        if (!failed) {
            Tree tree2 = {0};
            tree_init(&tree2, &r2, &mid);
            if (!tree_markers(&tree2)) {
                failed = true;
            } else {
                int *want = indent_run(&r2, &mid, &tree2);
                Views ls = split_lines(str_view(&a));
                for (size_t l = 0; l < ls.len; l++) {
                    StrView line = ls.items[l];
                    if (l < mid.starts.len && want[l] >= 0) {
                        size_t f = 0;
                        while (f < line.len && (line.ptr[f] == ' ' || line.ptr[f] == '\t')) f++;
                        for (int i = 0; i < want[l]; i++) str_push(&b, ' ');
                        line = sv_tail(line, f);
                    }
                    str_append(&b, line);
                    if (l + 1 < ls.len) str_push(&b, '\n');
                }
                array_free(&ls);
                free(want);
            }
            tree_free(&tree2);
        }
        clj_read_result_free(&r2);
        array_free(&mid.starts);
        if (failed) {
            str_set(&res.error, sv_from_cstr(kLayoutError));
            goto done;
        }
    }

    // 3. The check: the same tokens, in the same order.
    {
        Text out = text_make(str_view(&b));
        CljReadResult r3 = read_text(str_view(&b));
        Tree t3 = {0};
        tree_init(&t3, &r3, &out);
        const bool bad = r3.errors.len || !tree_markers(&t3) || !same_signature(&t3, &tree);
        tree_free(&t3);
        clj_read_result_free(&r3);
        array_free(&out.starts);
        if (bad) {
            str_set(&res.error, sv_from_cstr(kLayoutError));
            goto done;
        }
    }
    res.ok = true;
    str_free(&res.text);
    res.text = b;
    b = (Str)STR_INIT;
done:
    str_free(&a);
    str_free(&b);
    tree_free(&tree);
    clj_read_result_free(&r);
    array_free(&in.starts);
    return res;
}
