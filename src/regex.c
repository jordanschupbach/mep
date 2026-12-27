#include "regex.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// --- UTF-8 -------------------------------------------------------------------------
//
// Decodes one codepoint at `*pos` and advances past it. Invalid/truncated
// sequences decode as a single raw byte (never under-advances), so a regex
// over slightly-malformed UTF-8 still terminates instead of looping. (Not
// base/str.h's utf8_decode: that one yields U+FFFD for a bad byte, and the
// matcher compares raw byte values for those.)
static int32_t decode_utf8(StrView s, size_t *pos) {
    const unsigned char c = (unsigned char)s.ptr[*pos];
    int len;
    int32_t cp;
    if ((c & 0x80) == 0) {
        len = 1;
        cp = c;
    } else if ((c & 0xE0) == 0xC0) {
        len = 2;
        cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3;
        cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4;
        cp = c & 0x07;
    } else {
        *pos += 1;
        return c;  // stray continuation/invalid lead byte -- treat as raw
    }
    if (*pos + (size_t)len > s.len) {
        *pos += 1;
        return c;  // truncated sequence
    }
    for (int i = 1; i < len; i++) {
        const unsigned char cc = (unsigned char)s.ptr[*pos + (size_t)i];
        if ((cc & 0xC0) != 0x80) {
            *pos += 1;
            return c;  // malformed continuation
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    *pos += (size_t)len;
    return cp;
}

// ASCII-only case folding -- matches this codebase's existing ASCII-only
// assumption elsewhere, and full Unicode case-folding tables are real
// additional surface with no consumer needing them yet.
static int32_t fold_case(int32_t cp) { return (cp >= 'A' && cp <= 'Z') ? cp - 'A' + 'a' : cp; }

static bool is_word_char(int32_t cp) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') || cp == '_';
}
static bool is_digit_char(int32_t cp) { return cp >= '0' && cp <= '9'; }
static bool is_space_char(int32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == '\v';
}

// --- AST ---------------------------------------------------------------------------

typedef enum NodeKind {
    NODE_LITERAL,
    NODE_ANY_CHAR,
    NODE_CHAR_CLASS,
    NODE_CONCAT,
    NODE_ALTERNATE,
    NODE_STAR,
    NODE_PLUS,
    NODE_QUEST,
    NODE_REPEAT,
    NODE_GROUP,
    NODE_START_ANCHOR,
    NODE_END_ANCHOR,
    NODE_WORD_BOUNDARY,
    NODE_NOT_WORD_BOUNDARY,
} NodeKind;

// One [...] range or shorthand-class member.
typedef struct ClassItem {
    bool is_shorthand;
    char shorthand;     // 'd','w','s' (uppercase = negated) when is_shorthand
    int32_t lo, hi;     // inclusive codepoint range when !is_shorthand
} ClassItem;

typedef struct RegexNode RegexNode;
struct RegexNode {
    NodeKind kind;
    int32_t literal;                          // Literal
    ClassItem *items;                         // CharClass
    size_t nitems, items_cap;
    bool negated;                             // CharClass's leading ^
    RegexNode **children;                     // Concat/Alternate
    size_t nchildren, children_cap;
    RegexNode *child;                         // Star/Plus/Quest/Repeat/Group
    bool greedy;                              // Star/Plus/Quest/Repeat
    int min_rep, max_rep;                     // Repeat (-1 = unbounded)
    int group_index;                          // Group (0 = non-capturing)
};

static RegexNode *new_node(NodeKind kind) {
    RegexNode *n = (RegexNode *)xcalloc(1, sizeof *n);
    n->kind = kind;
    n->greedy = true;
    n->max_rep = -1;
    return n;
}

static void free_node(RegexNode *n) {
    if (!n) return;
    for (size_t i = 0; i < n->nchildren; i++) free_node(n->children[i]);
    free(n->children);
    free(n->items);
    free_node(n->child);
    free(n);
}

static void push_child(RegexNode *n, RegexNode *c) {
    n->children = (RegexNode **)array_grow_(n->children, &n->children_cap, n->nchildren + 1, sizeof *n->children);
    n->children[n->nchildren++] = c;
}

static void push_item(RegexNode *n, ClassItem it) {
    n->items = (ClassItem *)array_grow_(n->items, &n->items_cap, n->nitems + 1, sizeof *n->items);
    n->items[n->nitems++] = it;
}

// --- Parser --------------------------------------------------------------------------

typedef struct Parser {
    StrView p;
    size_t pos;
    bool ignore_case;
    bool byte_mode;
    int next_group;
    Str error;  // the first error reported, if any
} Parser;

static int32_t decode_unit(StrView text, size_t *pos, bool byte_mode) {
    if (byte_mode) return (unsigned char)text.ptr[(*pos)++];
    return decode_utf8(text, pos);
}

static bool p_eof(const Parser *ps) { return ps->pos >= ps->p.len; }
static char p_peek(const Parser *ps) { return p_eof(ps) ? '\0' : ps->p.ptr[ps->pos]; }
static char p_get(Parser *ps) { return ps->p.ptr[ps->pos++]; }
static bool p_consume(Parser *ps, char c) {
    if (p_peek(ps) == c) {
        ps->pos++;
        return true;
    }
    return false;
}
// Records a parse error, keeping only the first one reported.
static void p_fail(Parser *ps, const char *msg) {
    if (ps->error.len == 0) str_appendf(&ps->error, "%s (at position %zu)", msg, ps->pos);
}

static RegexNode *parse_alternation(Parser *ps);

static RegexNode *literal_node(Parser *ps, int32_t cp) {
    RegexNode *n = new_node(NODE_LITERAL);
    n->literal = ps->ignore_case ? fold_case(cp) : cp;
    return n;
}

static bool is_shorthand_letter(char e) { return e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S'; }

static RegexNode *parse_char_class(Parser *ps) {
    ps->pos++;  // '['
    RegexNode *n = new_node(NODE_CHAR_CLASS);
    if (p_consume(ps, '^')) n->negated = true;
    bool first = true;
    while (!p_eof(ps) && (p_peek(ps) != ']' || first)) {
        first = false;
        int32_t lo;
        if (p_peek(ps) == '\\') {
            ps->pos++;
            if (p_eof(ps)) {
                p_fail(ps, "trailing backslash in class");
                break;
            }
            const char e = p_get(ps);
            if (is_shorthand_letter(e)) {
                ClassItem it = {true, e, 0, 0};
                push_item(n, it);
                continue;
            }
            if (e == 'n') lo = '\n';
            else if (e == 't') lo = '\t';
            else if (e == 'r') lo = '\r';
            else lo = (unsigned char)e;
        } else {
            lo = decode_unit(ps->p, &ps->pos, ps->byte_mode);
        }
        int32_t hi = lo;
        if (p_peek(ps) == '-' && ps->pos + 1 < ps->p.len && ps->p.ptr[ps->pos + 1] != ']') {
            ps->pos++;  // '-'
            if (p_peek(ps) == '\\') {
                ps->pos++;
                const char e = p_eof(ps) ? '\0' : p_get(ps);
                hi = (e == 'n') ? '\n' : (e == 't') ? '\t' : (e == 'r') ? '\r' : (unsigned char)e;
            } else {
                hi = decode_unit(ps->p, &ps->pos, ps->byte_mode);
            }
        }
        if (ps->ignore_case) {
            lo = fold_case(lo);
            hi = fold_case(hi);
        }
        ClassItem it = {false, 0, lo, hi};
        push_item(n, it);
    }
    if (!p_consume(ps, ']')) p_fail(ps, "missing closing ']'");
    return n;
}

static RegexNode *parse_atom(Parser *ps) {
    if (p_eof(ps)) {
        p_fail(ps, "unexpected end of pattern");
        return new_node(NODE_LITERAL);
    }
    const char c = p_peek(ps);
    if (c == '(') {
        ps->pos++;
        bool capturing = true;
        if (sv_starts_with(sv_tail(ps->p, ps->pos), SV_LIT("?:"))) {
            capturing = false;
            ps->pos += 2;
        }
        RegexNode *n = new_node(NODE_GROUP);
        n->group_index = capturing ? ps->next_group++ : 0;
        n->child = parse_alternation(ps);
        if (!p_consume(ps, ')')) p_fail(ps, "missing closing ')'");
        return n;
    }
    if (c == '.') {
        ps->pos++;
        return new_node(NODE_ANY_CHAR);
    }
    if (c == '^') {
        ps->pos++;
        return new_node(NODE_START_ANCHOR);
    }
    if (c == '$') {
        ps->pos++;
        return new_node(NODE_END_ANCHOR);
    }
    if (c == '[') return parse_char_class(ps);
    if (c == '\\') {
        ps->pos++;
        if (p_eof(ps)) {
            p_fail(ps, "trailing backslash");
            return new_node(NODE_LITERAL);
        }
        const char e = p_get(ps);
        if (is_shorthand_letter(e)) {
            RegexNode *n = new_node(NODE_CHAR_CLASS);
            ClassItem it = {true, e, 0, 0};
            push_item(n, it);
            return n;
        }
        if (e == 'b') return new_node(NODE_WORD_BOUNDARY);
        if (e == 'B') return new_node(NODE_NOT_WORD_BOUNDARY);
        if (e == 'n') return literal_node(ps, '\n');
        if (e == 't') return literal_node(ps, '\t');
        if (e == 'r') return literal_node(ps, '\r');
        // Any other escaped char (including regex metachars and '\\'
        // itself) is just that char, literally.
        return literal_node(ps, (unsigned char)e);
    }
    // Plain literal -- may be a multi-byte UTF-8 codepoint.
    return literal_node(ps, decode_unit(ps->p, &ps->pos, ps->byte_mode));
}

static RegexNode *parse_repeat(Parser *ps) {
    RegexNode *atom = parse_atom(ps);
    if (ps->error.len != 0 || p_eof(ps)) return atom;
    const char c = p_peek(ps);
    if (c == '*' || c == '+' || c == '?') {
        ps->pos++;
        RegexNode *n = new_node(c == '*' ? NODE_STAR : (c == '+' ? NODE_PLUS : NODE_QUEST));
        n->child = atom;
        n->greedy = !p_consume(ps, '?');
        return n;
    }
    if (c == '{') {
        const size_t save = ps->pos;
        ps->pos++;
        int min_v = 0;
        bool have_min = false;
        while (!p_eof(ps) && isdigit((unsigned char)p_peek(ps))) {
            min_v = min_v * 10 + (p_get(ps) - '0');
            have_min = true;
        }
        const bool have_comma = p_consume(ps, ',');
        int max_digits_v = 0;
        bool have_max = false;
        if (have_comma) {
            while (!p_eof(ps) && isdigit((unsigned char)p_peek(ps))) {
                max_digits_v = max_digits_v * 10 + (p_get(ps) - '0');
                have_max = true;
            }
        }
        if (!p_consume(ps, '}') || (!have_min && !have_comma)) {
            // Not a valid {..} construct -- treat '{' as a literal,
            // matching common regex-flavor leniency (Vim/PCRE both do
            // this for a bare stray brace).
            ps->pos = save;
            return atom;
        }
        const int max_v = have_comma ? (have_max ? max_digits_v : -1) : min_v;
        RegexNode *n = new_node(NODE_REPEAT);
        n->child = atom;
        n->min_rep = min_v;
        n->max_rep = max_v;
        n->greedy = !p_consume(ps, '?');
        if (max_v >= 0 && max_v < min_v) p_fail(ps, "{n,m} with m < n");
        return n;
    }
    return atom;
}

static RegexNode *parse_concat(Parser *ps) {
    RegexNode *concat = new_node(NODE_CONCAT);
    while (!p_eof(ps) && p_peek(ps) != '|' && p_peek(ps) != ')' && ps->error.len == 0) push_child(concat, parse_repeat(ps));
    if (concat->nchildren == 1) {  // a single part stands for itself
        RegexNode *only = concat->children[0];
        concat->nchildren = 0;
        free_node(concat);
        return only;
    }
    return concat;  // zero parts: an empty alternative, e.g. "a||b"
}

static RegexNode *parse_alternation(Parser *ps) {
    RegexNode *first = parse_concat(ps);
    if (ps->error.len != 0 || p_peek(ps) != '|') return first;
    RegexNode *alt = new_node(NODE_ALTERNATE);
    push_child(alt, first);
    while (ps->error.len == 0 && p_consume(ps, '|')) push_child(alt, parse_concat(ps));
    return alt;
}

// --- Matcher (continuation-passing backtracker) ----------------------------------------
//
// match(node, pos, k): tries to match `node` starting at byte offset `pos`;
// on success, calls the continuation k at the new position to match
// "everything after this node" and returns whatever k returns. If k returns
// false (the rest of the pattern couldn't complete), match must try any
// other way *it* has of matching (e.g. a different repeat count) before
// giving up -- this is what makes backtracking work: failure propagates
// back through the call stack, not just a single boolean.
//
// A continuation is a struct starting with a Cont, living on the stack of
// the call that made it (what the C++ lambdas captured).

typedef struct Matcher Matcher;
typedef struct Cont Cont;
struct Cont {
    bool (*fn)(const Cont *self, Matcher *m, int pos);
};

struct Matcher {
    StrView text;
    bool ignore_case;
    bool byte_mode;
    // regex_search_bounded's budget: one step per match() call, shared
    // across every start position. Once it hits zero every match() fails,
    // which unwinds the whole backtrack as "no match". NULL: unbounded.
    size_t *steps_left;
    int *groups;     // (start, end) pairs, 2 * ngroups ints
    size_t ngroups;
};

static bool match(Matcher *m, const RegexNode *n, int pos, const Cont *k);

// Captures to put back when an attempt fails. A pattern without groups has
// none (match_at sets the whole match's pair only once it is known).
static int *save_groups(const Matcher *m) {
    if (m->ngroups <= 1) return NULL;
    int *copy = (int *)xmalloc(m->ngroups * 2 * sizeof *copy);
    memcpy(copy, m->groups, m->ngroups * 2 * sizeof *copy);
    return copy;
}

static void restore_groups(Matcher *m, int *saved) {
    if (saved) memcpy(m->groups, saved, m->ngroups * 2 * sizeof *saved);
    free(saved);
}

static int32_t codepoint_at(const Matcher *m, int pos, int *next) {
    size_t p = (size_t)pos;
    const int32_t cp = decode_unit(m->text, &p, m->byte_mode);
    *next = (int)p;
    return m->ignore_case ? fold_case(cp) : cp;
}

static int32_t peek_cp(const Matcher *m, int pos) {
    size_t p = (size_t)pos;
    return decode_unit(m->text, &p, m->byte_mode);
}

// Step back one byte at a time until not mid-sequence, then decode forward
// -- simple and adequate for boundary checks (word chars are always ASCII
// in this engine).
static int32_t prev_cp(const Matcher *m, int pos) {
    int p = pos - 1;
    if (!m->byte_mode) {
        while (p > 0 && ((unsigned char)m->text.ptr[p] & 0xC0) == 0x80) p--;
    }
    return peek_cp(m, p);
}

static bool class_matches(const RegexNode *n, int32_t cp) {
    bool any = false;
    for (size_t i = 0; i < n->nitems; i++) {
        const ClassItem *it = &n->items[i];
        if (it->is_shorthand) {
            const char s = (char)tolower((unsigned char)it->shorthand);
            bool hit;
            if (s == 'd') hit = is_digit_char(cp);
            else if (s == 'w') hit = is_word_char(cp);
            else hit = is_space_char(cp);
            if (isupper((unsigned char)it->shorthand)) hit = !hit;
            if (hit) {
                any = true;
                break;
            }
        } else if (cp >= it->lo && cp <= it->hi) {
            any = true;
            break;
        }
    }
    return n->negated ? !any : any;
}

// --- Concat
typedef struct ConcatCont {
    Cont base;
    RegexNode *const *parts;
    size_t nparts, i;
    const Cont *k;
} ConcatCont;

static bool match_concat(Matcher *m, RegexNode *const *parts, size_t nparts, size_t i, int pos, const Cont *k);

static bool concat_next(const Cont *self, Matcher *m, int next) {
    const ConcatCont *c = (const ConcatCont *)self;
    return match_concat(m, c->parts, c->nparts, c->i + 1, next, c->k);
}

static bool match_concat(Matcher *m, RegexNode *const *parts, size_t nparts, size_t i, int pos, const Cont *k) {
    if (i >= nparts) return k->fn(k, m, pos);
    ConcatCont c = {{concat_next}, parts, nparts, i, k};
    return match(m, parts[i], pos, &c.base);
}

// --- Group
typedef struct GroupCont {
    Cont base;
    int idx, start;
    const Cont *k;
} GroupCont;

// Records this group's capture span, invokes the continuation, and rolls
// back the capture if it ultimately fails.
static bool group_end(const Cont *self, Matcher *m, int end) {
    const GroupCont *g = (const GroupCont *)self;
    int saved0 = -1, saved1 = -1;
    if (g->idx > 0) {
        saved0 = m->groups[2 * g->idx];
        saved1 = m->groups[2 * g->idx + 1];
        m->groups[2 * g->idx] = g->start;
        m->groups[2 * g->idx + 1] = end;
    }
    if (g->k->fn(g->k, m, end)) return true;
    if (g->idx > 0) {
        m->groups[2 * g->idx] = saved0;
        m->groups[2 * g->idx + 1] = saved1;
    }
    return false;
}

// --- Repeat
//
// Matches `child` repeated between `min_n` and `max_n` (-1 = unbounded)
// times, greedy or lazy, via recursion: at each step, either (greedy) try
// consuming one more repetition first and fall back to stopping, or (lazy)
// try stopping first and fall back to consuming one more.
static bool match_repeat_n(Matcher *m, const RegexNode *child, int count, int min_n, int max_n, bool greedy, int pos,
                           const Cont *k);

typedef struct RepeatCont {
    Cont base;
    const RegexNode *child;
    int count, min_n, max_n;
    bool greedy;
    int pos;
    const Cont *k;
} RepeatCont;

static bool repeat_next(const Cont *self, Matcher *m, int next) {
    const RepeatCont *r = (const RepeatCont *)self;
    if (next == r->pos && r->count >= r->min_n) return false;  // guard: empty match can't repeat forever
    return match_repeat_n(m, r->child, r->count + 1, r->min_n, r->max_n, r->greedy, next, r->k);
}

static bool repeat_try_more(Matcher *m, const RegexNode *child, int count, int min_n, int max_n, bool greedy, int pos,
                            const Cont *k) {
    if (!(max_n < 0 || count < max_n)) return false;
    int *saved = save_groups(m);
    RepeatCont r = {{repeat_next}, child, count, min_n, max_n, greedy, pos, k};
    const bool matched = match(m, child, pos, &r.base);
    if (!matched) restore_groups(m, saved);
    else free(saved);
    return matched;
}

static bool is_single_char(const RegexNode *n) {
    return n->kind == NODE_LITERAL || n->kind == NODE_ANY_CHAR || n->kind == NODE_CHAR_CLASS;
}

// Whether the one-character node `n` matches at `pos`, and where it ends.
static bool single_char_at(const Matcher *m, const RegexNode *n, int pos, int *next) {
    if ((size_t)pos >= m->text.len) return false;
    const int32_t cp = codepoint_at(m, pos, next);
    if (n->kind == NODE_LITERAL) return cp == n->literal;
    if (n->kind == NODE_CHAR_CLASS) return class_matches(n, cp);
    return cp != '\n' && !(m->byte_mode && cp == '\r');
}

static bool take_step(Matcher *m) {
    if (!m->steps_left) return true;
    if (*m->steps_left == 0) return false;
    --*m->steps_left;
    return true;
}

// match_repeat_n for a one-character child, which captures nothing and always
// advances: a loop in place of a recursion per repetition. False in `*done`
// if the run cannot be walked backwards a byte at a time (greedy, over
// non-ASCII text); nothing has been tried then.
static bool match_repeat_char(Matcher *m, const RegexNode *child, int min_n, int max_n, bool greedy, int pos, const Cont *k,
                              bool *done) {
    *done = true;
    int next;
    if (!greedy) {
        for (int count = 0;; count++) {
            if (count >= min_n && k->fn(k, m, pos)) return true;
            if (max_n >= 0 && count >= max_n) return false;
            if (!take_step(m) || !single_char_at(m, child, pos, &next)) return false;
            pos = next;
        }
    }
    size_t *const steps = m->steps_left;
    const size_t steps_before = steps ? *steps : 0;
    int count = 0;
    while ((max_n < 0 || count < max_n) && take_step(m) && single_char_at(m, child, pos, &next)) {
        if (next != pos + 1) {
            if (steps) *steps = steps_before;
            *done = false;
            return false;
        }
        pos = next;
        count++;
    }
    for (; count >= min_n; count--, pos--)
        if (k->fn(k, m, pos)) return true;
    return false;
}

static bool match_repeat(Matcher *m, const RegexNode *child, int min_n, int max_n, bool greedy, int pos, const Cont *k) {
    if (is_single_char(child)) {
        bool done;
        const bool matched = match_repeat_char(m, child, min_n, max_n, greedy, pos, k, &done);
        if (done) return matched;
    }
    return match_repeat_n(m, child, 0, min_n, max_n, greedy, pos, k);
}

static bool match_repeat_n(Matcher *m, const RegexNode *child, int count, int min_n, int max_n, bool greedy, int pos,
                           const Cont *k) {
    const bool can_stop = count >= min_n;
    if (greedy) {
        if (repeat_try_more(m, child, count, min_n, max_n, greedy, pos, k)) return true;
        return can_stop && k->fn(k, m, pos);
    }
    if (can_stop && k->fn(k, m, pos)) return true;
    return repeat_try_more(m, child, count, min_n, max_n, greedy, pos, k);
}

static bool match(Matcher *m, const RegexNode *n, int pos, const Cont *k) {
    if (m->steps_left) {
        if (*m->steps_left == 0) return false;
        --*m->steps_left;
    }
    switch (n->kind) {
    case NODE_LITERAL: {
        if ((size_t)pos >= m->text.len) return false;
        int next;
        if (codepoint_at(m, pos, &next) != n->literal) return false;
        return k->fn(k, m, next);
    }
    case NODE_ANY_CHAR: {
        if ((size_t)pos >= m->text.len) return false;
        int next;
        int32_t cp = codepoint_at(m, pos, &next);
        if (cp == '\n' || (m->byte_mode && cp == '\r')) return false;
        return k->fn(k, m, next);
    }
    case NODE_CHAR_CLASS: {
        if ((size_t)pos >= m->text.len) return false;
        int next;
        if (!class_matches(n, codepoint_at(m, pos, &next))) return false;
        return k->fn(k, m, next);
    }
    case NODE_START_ANCHOR: return pos == 0 && k->fn(k, m, pos);
    case NODE_END_ANCHOR: return (size_t)pos == m->text.len && k->fn(k, m, pos);
    case NODE_WORD_BOUNDARY:
    case NODE_NOT_WORD_BOUNDARY: {
        const bool before = pos > 0 && is_word_char(prev_cp(m, pos));
        const bool after = (size_t)pos < m->text.len && is_word_char(peek_cp(m, pos));
        bool boundary = before != after;
        if (n->kind == NODE_NOT_WORD_BOUNDARY) boundary = !boundary;
        return boundary && k->fn(k, m, pos);
    }
    case NODE_CONCAT: return match_concat(m, n->children, n->nchildren, 0, pos, k);
    case NODE_ALTERNATE:
        for (size_t i = 0; i < n->nchildren; i++) {
            int *saved = save_groups(m);
            if (match(m, n->children[i], pos, k)) {
                free(saved);
                return true;
            }
            restore_groups(m, saved);
        }
        return false;
    case NODE_GROUP: {
        GroupCont g = {{group_end}, n->group_index, pos, k};
        return match(m, n->child, pos, &g.base);
    }
    case NODE_STAR: return match_repeat(m, n->child, 0, -1, n->greedy, pos, k);
    case NODE_PLUS: return match_repeat(m, n->child, 1, -1, n->greedy, pos, k);
    case NODE_QUEST: return match_repeat(m, n->child, 0, 1, n->greedy, pos, k);
    case NODE_REPEAT: return match_repeat(m, n->child, n->min_rep, n->max_rep, n->greedy, pos, k);
    }
    return false;
}

// The continuation at the end of the whole pattern: records the match's end.
typedef struct FinalCont {
    Cont base;
    int *result;
} FinalCont;

static bool final_end(const Cont *self, Matcher *m, int end) {
    (void)m;
    *((const FinalCont *)self)->result = end;
    return true;
}

// Tries to match starting exactly at `start`; on success groups[0] is
// {start, end} and the rest hold every captured group. Returns the end
// offset, or -1.
static int match_at(Matcher *m, const RegexNode *root, int start) {
    int result = -1;
    FinalCont f = {{final_end}, &result};
    match(m, root, start, &f.base);
    if (result >= 0) {
        m->groups[0] = start;
        m->groups[1] = result;
    }
    return result;
}

// --- Compiling ---------------------------------------------------------------------

// The top-level sequence a match is made of: the root's children if it is a
// Concat (looking through non-capturing groups around the whole pattern),
// else the root alone.
static void top_sequence(const RegexNode *root, const RegexNode ***seq, size_t *n) {
    while (root && root->kind == NODE_GROUP && root->group_index == 0 && root->child) root = root->child;
    *seq = NULL;
    *n = 0;
    if (!root) return;
    if (root->kind == NODE_CONCAT) {
        *seq = (const RegexNode **)xmalloc((root->nchildren ? root->nchildren : 1) * sizeof **seq);
        for (size_t i = 0; i < root->nchildren; i++) (*seq)[i] = root->children[i];
        *n = root->nchildren;
    } else {
        *seq = (const RegexNode **)xmalloc(sizeof **seq);
        (*seq)[0] = root;
        *n = 1;
    }
}

static bool is_ascii_literal(const RegexNode *n) { return n->kind == NODE_LITERAL && n->literal > 0 && n->literal < 0x80; }

static bool is_zero_width(const RegexNode *n) {
    return n->kind == NODE_START_ANCHOR || n->kind == NODE_WORD_BOUNDARY || n->kind == NODE_NOT_WORD_BOUNDARY;
}

// Marks every byte a non-empty match of `n` can start with; true if `n` can
// also match without consuming anything. A byte over 0x7f may begin any
// codepoint (or stand for itself), so those always count.
static bool first_bytes(const RegexNode *n, bool ignore_case, bool set[256]) {
    switch (n->kind) {
    case NODE_LITERAL:
    case NODE_ANY_CHAR:
    case NODE_CHAR_CLASS:
        for (int b = 0; b < 0x80; b++) {
            const int32_t cp = ignore_case ? fold_case(b) : b;
            if (n->kind == NODE_ANY_CHAR || (n->kind == NODE_LITERAL ? cp == n->literal : class_matches(n, cp))) set[b] = true;
        }
        for (int b = 0x80; b < 0x100; b++) set[b] = true;
        return false;
    case NODE_START_ANCHOR:
    case NODE_END_ANCHOR:
    case NODE_WORD_BOUNDARY:
    case NODE_NOT_WORD_BOUNDARY: return true;
    case NODE_CONCAT:
        for (size_t i = 0; i < n->nchildren; i++)
            if (!first_bytes(n->children[i], ignore_case, set)) return false;
        return true;
    case NODE_ALTERNATE: {
        bool empty = false;
        for (size_t i = 0; i < n->nchildren; i++) empty |= first_bytes(n->children[i], ignore_case, set);
        return empty;
    }
    case NODE_GROUP:
    case NODE_PLUS: return first_bytes(n->child, ignore_case, set);
    case NODE_STAR:
    case NODE_QUEST: first_bytes(n->child, ignore_case, set); return true;
    case NODE_REPEAT: return first_bytes(n->child, ignore_case, set) || n->min_rep == 0;
    }
    return true;
}

static void regex_init_mode(MepRegex *re, StrView pattern, bool ignore_case, bool byte_mode) {
    memset(re, 0, sizeof *re);
    re->ignore_case = ignore_case;
    re->byte_mode = byte_mode;
    Parser ps = {pattern, 0, ignore_case, byte_mode, 1, STR_INIT};
    RegexNode *root = parse_alternation(&ps);
    if (ps.error.len != 0) {
        re->error = ps.error;
        free_node(root);
        return;
    }
    if (ps.pos != pattern.len) {
        str_appendf(&re->error, "unexpected '%c' at position %zu", pattern.ptr[ps.pos], ps.pos);
        free_node(root);
        return;
    }
    re->root = root;
    re->group_count = ps.next_group;
    re->ok = true;
    re->has_first = !first_bytes(root, ignore_case, re->first);
    const RegexNode **seq;
    size_t nseq;
    top_sequence(root, &seq, &nseq);
    // prefix: the literals right at the start (past zero-width assertions,
    // which consume nothing, so the match still starts on the literal).
    size_t i = 0;
    while (i < nseq && is_zero_width(seq[i])) i++;
    const bool anchored_start = i > 0;
    for (size_t k = i; k < nseq && is_ascii_literal(seq[k]); k++) str_push(&re->prefix, (char)seq[k]->literal);
    re->literal_only = !anchored_start && re->group_count == 0 && re->prefix.len > 0 && re->prefix.len == nseq;
    // required: the longest run of consecutive literals anywhere in the sequence.
    Str run = STR_INIT;
    for (size_t k = 0; k < nseq; k++) {
        if (is_ascii_literal(seq[k])) {
            str_push(&run, (char)seq[k]->literal);
            if (run.len > re->required.len) str_set(&re->required, str_view(&run));
        } else {
            str_clear(&run);
        }
    }
    str_free(&run);
    free(seq);
}

void regex_init(MepRegex *re, StrView pattern, bool ignore_case) {
    regex_init_mode(re, pattern, ignore_case, false);
}

void regex_init_bytes(MepRegex *re, StrView pattern) {
    regex_init_mode(re, pattern, false, true);
}

void regex_free(MepRegex *re) {
    free_node(re->root);
    str_free(&re->error);
    str_free(&re->required);
    str_free(&re->prefix);
    memset(re, 0, sizeof *re);
}

void regex_match_free(RegexMatch *m) {
    free(m->groups);
    m->groups = NULL;
    m->ngroups = 0;
    m->start = m->end = -1;
}

// --- Searching -----------------------------------------------------------------------

// First occurrence of `needle` in `hay` at or after `from`; `folded` means
// needle is lowercase and hay's ASCII letters compare case-insensitively
// (the matcher's own fold_case rule).
static size_t find_literal(StrView hay, StrView needle, size_t from, bool folded) {
    if (!folded) return sv_find(hay, needle, from);
    if (needle.len == 0) return from <= hay.len ? from : SV_NPOS;
    const size_t n = needle.len;
    if (hay.len < n) return SV_NPOS;
    const char first = needle.ptr[0];
    const char first_upper = (first >= 'a' && first <= 'z') ? (char)(first - 'a' + 'A') : first;
    for (size_t i = from; i + n <= hay.len; i++) {
        const char c = hay.ptr[i];
        if (c != first && c != first_upper) continue;
        size_t k = 1;
        for (; k < n; k++) {
            char h = hay.ptr[i + k];
            if (h >= 'A' && h <= 'Z') h = (char)(h - 'A' + 'a');
            if (h != needle.ptr[k]) break;
        }
        if (k == n) return i;
    }
    return SV_NPOS;
}

static void set_match(RegexMatch *out, int start, int end, const int *groups, size_t ngroups) {
    out->start = start;
    out->end = end;
    out->ngroups = ngroups;
    out->groups = (int *)xmalloc(ngroups * 2 * sizeof *out->groups);
    memcpy(out->groups, groups, ngroups * 2 * sizeof *groups);
}

static bool search_impl(const MepRegex *re, StrView text, int from, size_t *steps_left, RegexMatch *out) {
    out->start = out->end = -1;
    out->groups = NULL;
    out->ngroups = 0;
    if (!re->ok || !re->root) return false;
    const size_t first = (size_t)(from > 0 ? from : 0);
    if (first > text.len) return false;
    // No match can lack the required literal (a miss -- the common case
    // over a buffer's lines -- costs one find instead of a backtracking
    // attempt at every byte).
    if (re->required.len > 0 && find_literal(text, str_view(&re->required), first, re->ignore_case) == SV_NPOS)
        return false;
    if (re->literal_only) {
        const size_t at = find_literal(text, str_view(&re->prefix), first, re->ignore_case);
        if (at == SV_NPOS) return false;
        const int g[2] = {(int)at, (int)(at + re->prefix.len)};
        set_match(out, g[0], g[1], g, 1);
        return true;
    }
    const size_t ngroups = (size_t)re->group_count + 1;
    int *groups = (int *)xmalloc(ngroups * 2 * sizeof *groups);
    bool found = false;
    for (int start = (int)first; start <= (int)text.len; start++) {
        if (steps_left && *steps_left == 0) break;
        // Only where the leading literal occurs can a match start (an ASCII
        // literal never lands mid-codepoint, so the UTF-8 stepping below
        // stays aligned).
        if (re->prefix.len > 0) {
            const size_t at = find_literal(text, str_view(&re->prefix), (size_t)start, re->ignore_case);
            if (at == SV_NPOS) break;
            start = (int)at;
        } else if (re->has_first) {
            // (Only ASCII bytes are ever skipped, so this stays aligned too.)
            while ((size_t)start < text.len && !re->first[(unsigned char)text.ptr[start]]) start++;
            if ((size_t)start == text.len) break;
        }
        for (size_t g = 0; g < ngroups * 2; g++) groups[g] = -1;
        Matcher m = {text, re->ignore_case, re->byte_mode, steps_left, groups, ngroups};
        const int end = match_at(&m, re->root, start);
        if (end >= 0) {
            set_match(out, start, end, groups, ngroups);
            found = true;
            break;
        }
        // Advance by one *codepoint*, not one byte, so we don't retry
        // mid-sequence on multi-byte UTF-8 text.
        size_t p = (size_t)start;
        if (!re->byte_mode && p < text.len) {
            decode_utf8(text, &p);
            start = (int)p - 1;  // the loop's ++ brings it to p
        }
    }
    free(groups);
    return found;
}

bool regex_search(const MepRegex *re, StrView text, int from, RegexMatch *out) {
    return search_impl(re, text, from, NULL, out);
}

bool regex_search_bounded(const MepRegex *re, StrView text, size_t max_steps, bool *exhausted, RegexMatch *out) {
    size_t steps_left = max_steps;
    const bool found = search_impl(re, text, 0, &steps_left, out);
    if (exhausted) *exhausted = steps_left == 0;
    return found;
}

bool regex_full_match(const MepRegex *re, StrView text) {
    RegexMatch m;
    const bool found = regex_search(re, text, 0, &m);
    const bool full = found && m.start == 0 && (size_t)m.end == text.len;
    regex_match_free(&m);
    return full;
}

void regex_expand_replacement(Str *out, StrView text, const RegexMatch *m, StrView repl) {
    for (size_t i = 0; i < repl.len; i++) {
        const char c = repl.ptr[i];
        if (c == '&') {
            str_append(out, sv_sub(text, (size_t)m->start, (size_t)(m->end - m->start)));
            continue;
        }
        if (c == '\\') {
            const char next = (i + 1 < repl.len) ? repl.ptr[i + 1] : '\0';
            if (next >= '0' && next <= '9') {
                const int idx = next - '0';
                if ((size_t)idx < m->ngroups && m->groups[2 * idx] >= 0) {
                    const int gs = m->groups[2 * idx], ge = m->groups[2 * idx + 1];
                    str_append(out, sv_sub(text, (size_t)gs, (size_t)(ge - gs)));
                }
                i++;
                continue;
            }
            if (next == '&' || next == '\\') {
                str_push(out, next);
                i++;
                continue;
            }
        }
        str_push(out, c);
    }
}

Str regex_replace_first(const MepRegex *re, StrView text, StrView repl) {
    RegexMatch m;
    Str out = STR_INIT;
    if (!regex_search(re, text, 0, &m)) {
        str_append(&out, text);
        return out;
    }
    str_append(&out, sv_sub(text, 0, (size_t)m.start));
    regex_expand_replacement(&out, text, &m, repl);
    str_append(&out, sv_tail(text, (size_t)m.end));
    regex_match_free(&m);
    return out;
}

Str regex_replace_all(const MepRegex *re, StrView text, StrView repl) {
    Str out = STR_INIT;
    int pos = 0;
    while (pos <= (int)text.len) {
        RegexMatch m;
        if (!regex_search(re, text, pos, &m)) {
            str_append(&out, sv_tail(text, (size_t)pos));
            break;
        }
        str_append(&out, sv_sub(text, (size_t)pos, (size_t)(m.start - pos)));
        regex_expand_replacement(&out, text, &m, repl);
        if (m.end == m.start) {
            // Empty match (e.g. pattern "a*" against "bbb") -- copy one
            // codepoint forward to guarantee progress, matching how
            // sed/Vim's own :s handle a zero-width match mid-replace.
            if ((size_t)m.end < text.len) {
                size_t p = (size_t)m.end;
                const size_t before = p;
                decode_utf8(text, &p);
                str_append(&out, sv_sub(text, before, p - before));
                pos = (int)p;
            } else {
                pos = m.end + 1;
            }
        } else {
            pos = m.end;
        }
        regex_match_free(&m);
    }
    return out;
}
