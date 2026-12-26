// mep's Haskell formatter: setup (parse, refusals, the comment stream, the
// file-header pragmas, fixities), the printer run, and the safety check that
// parses the output again and compares it with the input.
#include "haskell_format.h"

#include "haskell_format_internal.h"

#include <stdlib.h>
#include <string.h>

const TSLanguage *tree_sitter_haskell(void);

typedef ARRAY(uint32_t) U32s;

static TSTree *parse(StrView src) {
    TSParser *p = ts_parser_new();
    if (!ts_parser_set_language(p, tree_sitter_haskell())) {
        ts_parser_delete(p);
        return NULL;
    }
    TSTree *t = ts_parser_parse_string(p, NULL, src.ptr, (uint32_t)src.len);
    ts_parser_delete(p);
    return t;
}

static bool is_comment_kind(TSNode n) {
    const char *t = ts_node_type(n);
    return !strcmp(t, "comment") || !strcmp(t, "haddock") || !strcmp(t, "pragma");
}

// --- the walk: errors, cpp, comment nodes, element starts, fixities -----------

typedef struct Walk {
    bool error, cpp;
    TSNode error_at;
    ARRAY(TSNode) comments;
    U32s starts;
} Walk;

static void walk(TSNode n, Walk *w) {
    if (ts_node_is_missing(n) || (ts_node_is_error(n))) {
        if (!w->error) w->error_at = n;
        w->error = true;
        return;
    }
    const char *t = ts_node_type(n);
    if (!strcmp(t, "cpp")) {
        if (!w->cpp) w->error_at = n;
        w->cpp = true;
        return;
    }
    if (is_comment_kind(n)) {
        array_push(&w->comments, n);
        return;
    }
    if (ts_node_is_named(n) && ts_node_end_byte(n) > ts_node_start_byte(n) && !ts_node_is_null(ts_node_parent(n)))
        array_push(&w->starts, ts_node_start_byte(n));
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) walk(ts_node_child(n, i), w);
}

static int cmp_u32(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

// --- comment normalization (ormolu's mkComment and its haddock rendering) ---

typedef struct Lines {
    StrView src;
    U32s starts; // byte offset of each line
    int consumed; // ormolu's ls: the last line looked at for atoms_before
} Lines;

static StrView line_at(const Lines *l, int row) {
    if (row < 0 || (size_t)row >= l->starts.len) return sv_make(NULL, 0);
    const uint32_t s = l->starts.items[row];
    const uint32_t e = (size_t)row + 1 < l->starts.len ? l->starts.items[row + 1] - 1 : (uint32_t)l->src.len;
    return sv_make(l->src.ptr + s, e - s);
}

static int col_chars(const Lines *l, uint32_t byte, int row) {
    const uint32_t s = l->starts.items[row];
    return (int)utf8_count(sv_make(l->src.ptr + s, byte - s));
}

static bool atoms_before(Lines *l, int row) {
    int r = row > l->consumed ? row : l->consumed + 1;
    if ((size_t)r >= l->starts.len) {
        l->consumed = (int)l->starts.len;
        return false;
    }
    l->consumed = r;
    StrView line = sv_trim_left(line_at(l, r));
    return !(sv_starts_with(line, SV_LIT("--")) || sv_starts_with(line, SV_LIT("{-")));
}

static StrView strip_end(StrView s) { return sv_trim_right(s); }

static void push_line(StrList *out, StrView s) { strlist_push(out, strip_end(s)); }

static void remove_conseq_blanks(StrList *lines) {
    size_t w = 0;
    bool seen_blank = false;
    for (size_t i = 0; i < lines->len; ++i) {
        const bool blank = lines->items[i].len == 0;
        if (i > 0 && seen_blank && blank) {
            str_free(&lines->items[i]);
            continue;
        }
        seen_blank = blank;
        lines->items[w++] = lines->items[i];
    }
    lines->len = w;
}

static bool is_space_only(StrView s) {
    for (size_t i = 0; i < s.len; ++i)
        if (s.ptr[i] != ' ' && s.ptr[i] != '\t' && s.ptr[i] != '\r') return false;
    return true;
}

static size_t leading_spaces(StrView s) {
    size_t k = 0;
    while (k < s.len && (s.ptr[k] == ' ' || s.ptr[k] == '\t')) ++k;
    return k;
}

static void escape_haddock_trigger(StrView s, Str *out) {
    if (s.len && (s.ptr[0] == '|' || s.ptr[0] == '^' || s.ptr[0] == '*' || s.ptr[0] == '$')) str_push(out, '\\');
    str_append(out, s);
}

// A block comment or pragma: the first line as written, the rest re-indented.
static void block_lines(StrView text, int start_col, bool escape, StrList *out) {
    StrList raw = STRLIST_INIT;
    strlist_split(&raw, text, '\n');
    size_t n = (size_t)start_col;
    for (size_t i = 1; i < raw.len; ++i) {
        StrView y = str_view(&raw.items[i]);
        const size_t ind = is_space_only(y) ? (size_t)start_col : leading_spaces(y);
        if (ind < n) n = ind;
    }
    for (size_t i = 0; i < raw.len; ++i) {
        StrView y = str_view(&raw.items[i]);
        if (i == 0) {
            push_line(out, y);
            continue;
        }
        Str s = STR_INIT;
        StrView rest = sv_tail(y, n);
        if (escape) escape_haddock_trigger(rest, &s);
        else str_append(&s, rest);
        push_line(out, str_view(&s));
        str_free(&s);
    }
    strlist_free(&raw);
    remove_conseq_blanks(out);
}

static void line_comment(StrView text, StrList *out) {
    text = strip_end(text);
    if (sv_starts_with(text, SV_LIT("-- ")) || sv_starts_with(text, SV_LIT("---"))) {
        push_line(out, text);
        return;
    }
    Str s = STR_INIT;
    str_append(&s, sv_sub(text, 0, 2));
    str_push(&s, ' ');
    str_append(&s, sv_tail(text, 2));
    push_line(out, str_view(&s));
    str_free(&s);
}

// A haddock comment as ormolu's p_hsDoc prints it.
static void haddock_lines(StrView text, StrList *out) {
    StrList body = STRLIST_INIT;
    char kind = '|';
    Str named = STR_INIT;
    int stars = 0;
    if (sv_starts_with(text, SV_LIT("{-"))) {
        StrView inner = sv_tail(text, 2);
        if (inner.len >= 2 && sv_ends_with(inner, SV_LIT("-}"))) inner.len -= 2;
        size_t k = leading_spaces(inner);
        inner = sv_tail(inner, k);
        if (inner.len) kind = inner.ptr[0];
        inner = sv_tail(inner, 1);
        strlist_split(&body, inner, '\n');
    } else {
        StrList raw = STRLIST_INIT;
        strlist_split(&raw, text, '\n');
        for (size_t i = 0; i < raw.len; ++i) {
            StrView y = sv_trim_left(str_view(&raw.items[i]));
            if (sv_starts_with(y, SV_LIT("--"))) y = sv_tail(y, 2);
            if (i == 0) {
                size_t k = leading_spaces(y);
                y = sv_tail(y, k);
                if (y.len) kind = y.ptr[0];
                y = sv_tail(y, 1);
            }
            strlist_push(&body, y);
        }
        strlist_free(&raw);
    }
    (void)stars;
    // renderHsDocString . lines . stripEnd . dropWhileEnd null . dropPaddingSpace
    for (size_t i = 0; i < body.len; ++i) {
        StrView v = strip_end(str_view(&body.items[i]));
        body.items[i].len = v.len;
        if (body.items[i].ptr) body.items[i].ptr[v.len] = 0;
    }
    while (body.len && body.items[body.len - 1].len == 0) str_free(&body.items[--body.len]);
    size_t first = 0;
    while (first < body.len && body.items[first].len == 0) ++first;
    const bool pad = first < body.len && body.items[first].ptr[0] == ' ';
    if (body.len == 0) strlist_push(&body, SV_LIT(""));
    for (size_t i = 0; i < body.len; ++i) {
        StrView x = str_view(&body.items[i]);
        if (pad && x.len && x.ptr[0] == ' ') x = sv_tail(x, 1);
        Str line = STR_INIT;
        if (i == 0) {
            str_append_cstr(&line, "-- ");
            str_push(&line, kind);
        } else {
            str_append_cstr(&line, "--");
        }
        if (x.len) {
            str_push(&line, ' ');
            if (x.ptr[0] == '$') str_push(&line, '\\');
            str_append(&line, x);
        }
        strlist_push(out, str_view(&line));
        str_free(&line);
    }
    str_free(&named);
    strlist_free(&body);
}

static void add_comment(Hf *h, Lines *l, TSNode n, uint32_t start, uint32_t end, int start_row, int end_row) {
    HfComment c = {0};
    c.start = start;
    c.end = end;
    c.start_row = start_row;
    c.end_row = end_row;
    c.start_col = col_chars(l, start, start_row);
    c.atoms_before = atoms_before(l, start_row);
    StrView text = sv_make(h->src.ptr + start, end - start);
    const char *t = ts_node_type(n);
    if (!strcmp(t, "pragma")) {
        c.block = 2;
        block_lines(text, c.start_col, false, &c.lines);
    } else if (!strcmp(t, "haddock")) {
        c.haddock = true;
        c.block = sv_starts_with(text, SV_LIT("{-")) ? 1 : 0;
        haddock_lines(text, &c.lines);
    } else if (sv_starts_with(text, SV_LIT("{-"))) {
        c.block = 1;
        block_lines(text, c.start_col, true, &c.lines);
    } else {
        line_comment(text, &c.lines);
    }
    if (c.lines.len == 0) strlist_push(&c.lines, text);
    array_push(&h->comments, c);
}

static void collect_comment(Hf *h, Lines *l, TSNode n) {
    const char *t = ts_node_type(n);
    StrView text = hf_text(h, n);
    const int row = (int)ts_node_start_point(n).row;
    if (!strcmp(t, "comment") && sv_starts_with(text, SV_LIT("--")) && sv_find_char(text, '\n', 0) != SV_NPOS) {
        // tree-sitter-haskell joins consecutive line comments: split them
        uint32_t pos = ts_node_start_byte(n);
        const uint32_t end = ts_node_end_byte(n);
        int r = row;
        while (pos < end) {
            uint32_t e = pos;
            while (e < end && h->src.ptr[e] != '\n') ++e;
            uint32_t s = pos;
            while (s < e && (h->src.ptr[s] == ' ')) ++s;
            if (s < e) add_comment(h, l, n, s, e, r, r);
            pos = e + 1;
            ++r;
        }
        return;
    }
    // trailing whitespace inside the node is not the comment's
    uint32_t end = ts_node_end_byte(n);
    while (end > ts_node_start_byte(n) && (h->src.ptr[end - 1] == '\n' || h->src.ptr[end - 1] == ' ')) --end;
    int end_row = row;
    for (uint32_t i = ts_node_start_byte(n); i < end; ++i)
        if (h->src.ptr[i] == '\n') ++end_row;
    add_comment(h, l, n, ts_node_start_byte(n), end, row, end_row);
}

// --- header pragmas ----------------------------------------------------------

static const char *const kPacks[] = {"Haskell98", "Haskell2010", "GHC2021", "GHC2024"};

static int language_class(StrView x) {
    for (size_t i = 0; i < sizeof kPacks / sizeof *kPacks; ++i)
        if (sv_eq_cstr(x, kPacks[i])) return 0;
    if (sv_eq_cstr(x, "ImplicitPrelude") || sv_eq_cstr(x, "CUSKs")) return 3;
    if (x.len > 2 && x.ptr[0] == 'N' && x.ptr[1] == 'o' && x.ptr[2] >= 'A' && x.ptr[2] <= 'Z') return 2;
    return 1;
}

// ormolu's parsePragma: LANGUAGE (split at commas), OPTIONS_GHC, OPTIONS_HADDOCK.
static bool header_pragma(Hf *h, StrView text, size_t comments_from, size_t comments_to, size_t *order) {
    if (!sv_starts_with(text, SV_LIT("{-#")) || !sv_ends_with(text, SV_LIT("#-}"))) return false;
    StrView body = sv_trim(sv_sub(text, 3, text.len - 6));
    size_t k = 0;
    while (k < body.len && body.ptr[k] != ' ' && body.ptr[k] != '\n' && body.ptr[k] != '\t') ++k;
    Str name = str_from(sv_sub(body, 0, k));
    str_ascii_lower(&name);
    StrView rest = sv_trim(sv_tail(body, k));
    bool ok = true;
    if (sv_eq_cstr(str_view(&name), "language")) {
        StrView r = rest, field;
        size_t added = 0;
        while (sv_split_next(&r, ',', &field)) {
            StrView x = sv_trim(field);
            if (!x.len) continue;
            for (size_t i = 0; i < x.len; ++i)
                if (x.ptr[i] == ' ' || x.ptr[i] == '\n') ok = false;
            if (!ok) break;
            HfPragma p = {language_class(x), str_from(x), added ? comments_to : comments_from, comments_to, (*order)++};
            array_push(&h->header_pragmas, p);
            ++added;
        }
        if (sv_eq_cstr(rest, "")) ok = false;
    } else if (sv_eq_cstr(str_view(&name), "options_ghc") || sv_eq_cstr(str_view(&name), "options_haddock")) {
        if (sv_find_char(rest, '\n', 0) != SV_NPOS) ok = false;
        else {
            HfPragma p = {sv_eq_cstr(str_view(&name), "options_ghc") ? 4 : 5, str_from(rest), comments_from,
                          comments_to, (*order)++};
            array_push(&h->header_pragmas, p);
        }
    } else {
        ok = false;
    }
    str_free(&name);
    return ok;
}

static bool has_ext(const Hf *h, const char *ext) {
    bool on = false;
    for (size_t i = 0; i < h->header_pragmas.len; ++i) {
        const HfPragma *p = &h->header_pragmas.items[i];
        if (p->cls >= 4) continue;
        StrView t = str_view(&p->text);
        if (sv_eq_cstr(t, ext)) on = true;
        if (t.len > 2 && sv_starts_with(t, SV_LIT("No")) && sv_eq_cstr(sv_tail(t, 2), ext)) on = false;
    }
    return on;
}

// --- the check ------------------------------------------------------------------

typedef struct Canon {
    const Hf *h;
    StrView src;
    Str out;
    StrList import_entries;
} Canon;

static void canon_node(Canon *c, TSNode n);

static void canon_text(Canon *c, TSNode n) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    StrView t = sv_make(c->src.ptr + s, e - s);
    // whitespace inside a token (a qualified name's dots, `( + )`) is layout
    for (size_t i = 0; i < t.len; ++i) {
        const char ch = t.ptr[i];
        if (ch != ' ' && ch != '\n' && ch != '\t' && ch != '\r') str_push(&c->out, ch);
    }
    str_push(&c->out, ' ');
}

static TSNode single_inner(TSNode n) {
    // parens around a single constraint or class: (Ord a) is Ord a
    TSNode inner = {0};
    size_t k = 0;
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        TSNode ch = ts_node_named_child(n, i);
        if (is_comment_kind(ch)) continue;
        inner = ch;
        ++k;
    }
    return k == 1 ? inner : (TSNode){0};
}

static void canon_import_text(Canon *c, TSNode n, Str *out) {
    Canon sub = {c->h, c->src, STR_INIT, STRLIST_INIT};
    canon_node(&sub, n);
    str_append(out, str_view(&sub.out));
    str_free(&sub.out);
    strlist_free(&sub.import_entries);
}

static void canon_imports(Canon *c, TSNode imports) {
    StrList entries = STRLIST_INIT;
    for (uint32_t i = 0; i < ts_node_named_child_count(imports); ++i) {
        TSNode imp = ts_node_named_child(imports, i);
        if (is_comment_kind(imp)) continue;
        Str key = STR_INIT;
        // everything but the list, `qualified` wherever it is
        bool qualified = false, hiding = false;
        for (uint32_t k = 0; k < ts_node_child_count(imp); ++k) {
            TSNode ch = ts_node_child(imp, k);
            const char *t = ts_node_type(ch);
            if (!ts_node_is_named(ch) && !strcmp(t, "qualified")) qualified = true;
            else if (!ts_node_is_named(ch) && !strcmp(t, "hiding")) hiding = true;
            else if (!strcmp(t, "import_list") || is_comment_kind(ch)) continue;
            else canon_import_text(c, ch, &key);
        }
        str_append_cstr(&key, qualified ? "Q " : "");
        str_append_cstr(&key, hiding ? "H " : "");
        TSNode names = hf_field(imp, "names");
        if (ts_node_is_null(names)) {
            Str e = str_from(str_view(&key));
            str_append_cstr(&e, "|*");
            strlist_push(&entries, str_view(&e));
            str_free(&e);
        } else {
            Str e = str_from(str_view(&key));
            str_append_cstr(&e, "|()");
            strlist_push(&entries, str_view(&e));
            str_free(&e);
            for (uint32_t k = 0; k < ts_node_named_child_count(names); ++k) {
                TSNode item = ts_node_named_child(names, k);
                if (is_comment_kind(item)) continue;
                TSNode children = hf_field(item, "children");
                Str head = str_from(str_view(&key));
                str_push(&head, '|');
                for (uint32_t j = 0; j < ts_node_child_count(item); ++j) {
                    TSNode ch = ts_node_child(item, j);
                    if (ts_node_eq(ch, children) || is_comment_kind(ch)) continue;
                    canon_import_text(c, ch, &head);
                }
                strlist_push(&entries, str_view(&head));
                if (!ts_node_is_null(children)) {
                    for (uint32_t j = 0; j < ts_node_named_child_count(children); ++j) {
                        TSNode el = ts_node_named_child(children, j);
                        if (is_comment_kind(el)) continue;
                        Str sub = str_from(str_view(&head));
                        str_append_cstr(&sub, ".");
                        canon_import_text(c, el, &sub);
                        strlist_push(&entries, str_view(&sub));
                        str_free(&sub);
                    }
                }
                str_free(&head);
            }
        }
        str_free(&key);
    }
    strlist_sort(&entries);
    // a whole-module import absorbs lists; Foo (..) absorbs Foo (A); duplicates go
    for (size_t i = 0; i < entries.len; ++i) {
        StrView e = str_view(&entries.items[i]);
        if (i && sv_eq(e, str_view(&entries.items[i - 1]))) continue;
        const size_t bar = sv_find_char(e, '|', 0);
        if (bar != SV_NPOS && !sv_eq_cstr(sv_tail(e, bar), "|*")) {
            Str all = str_from(sv_sub(e, 0, bar));
            str_append_cstr(&all, "|*");
            bool absorbed = false;
            for (size_t k = 0; k < entries.len && !absorbed; ++k)
                absorbed = sv_eq(str_view(&entries.items[k]), str_view(&all));
            str_free(&all);
            if (absorbed) continue;
            const size_t dot = sv_find(e, SV_LIT(" ."), bar);
            if (dot != SV_NPOS && sv_find(e, SV_LIT("all_names"), dot) == SV_NPOS) {
                Str dd = str_from(sv_sub(e, 0, dot));
                str_append_cstr(&dd, " .all_names");
                for (size_t k = 0; k < entries.len && !absorbed; ++k)
                    absorbed = sv_starts_with(str_view(&entries.items[k]), str_view(&dd));
                str_free(&dd);
                if (absorbed) continue;
            }
        }
        strlist_push(&c->import_entries, e);
    }
    strlist_free(&entries);
}

static void canon_node(Canon *c, TSNode n) {
    if (is_comment_kind(n)) return;
    const char *t = ts_node_type(n);
    if (!strcmp(t, "imports")) {
        canon_imports(c, n);
        return;
    }
    const uint32_t count = ts_node_child_count(n);
    if (count == 0) {
        if (ts_node_end_byte(n) == ts_node_start_byte(n)) return; // layout tokens
        if (!ts_node_is_named(n) && (!strcmp(t, ",") || !strcmp(t, ";"))) return;
        canon_text(c, n);
        return;
    }
    // (C a) => and deriving (C): parentheses around a single constraint
    if ((!strcmp(t, "parens") || !strcmp(t, "tuple"))) {
        TSNode parent = ts_node_parent(n);
        const bool constraint_spot =
            !ts_node_is_null(parent) &&
            ((hf_is(parent, "context") && ts_node_eq(hf_field(parent, "context"), n)) ||
             (hf_is(parent, "deriving") && ts_node_eq(hf_field(parent, "classes"), n)));
        TSNode inner = single_inner(n);
        if (constraint_spot && !ts_node_is_null(inner) && !strcmp(t, "parens")) {
            canon_node(c, inner);
            return;
        }
    }
    str_append_cstr(&c->out, t);
    str_append_cstr(&c->out, "( ");
    for (uint32_t i = 0; i < count; ++i) canon_node(c, ts_node_child(n, i));
    str_append_cstr(&c->out, ") ");
}

static void canon_comments(const Hf *h, StrList *out) {
    for (size_t i = 0; i < h->comments.len; ++i) {
        const HfComment *c = &h->comments.items[i];
        StrView text = sv_make(h->src.ptr + c->start, c->end - c->start);
        StrList lines = STRLIST_INIT;
        strlist_split(&lines, text, '\n');
        for (size_t k = 0; k < lines.len; ++k) {
            StrView l = str_view(&lines.items[k]);
            Str s = STR_INIT;
            bool lead = true;
            for (size_t j = 0; j < l.len; ++j) {
                const char ch = l.ptr[j];
                if (ch == ' ' || ch == '\t' || ch == '\r') continue;
                if (lead && (ch == '-' || ch == '{' || ch == '}' || ch == '|' || ch == '\\')) continue;
                lead = false;
                str_push(&s, ch);
            }
            while (s.len && (s.ptr[s.len - 1] == '-' || s.ptr[s.len - 1] == '}')) s.len--;
            if (s.len) strlist_push(out, str_view(&s));
            str_free(&s);
        }
        strlist_free(&lines);
    }
    for (size_t i = 0; i < h->header_pragmas.len; ++i) {
        const HfPragma *p = &h->header_pragmas.items[i];
        Str s = str_printf("#pragma %d %s", p->cls, str_cstr(&p->text));
        strlist_push(out, str_view(&s));
        str_free(&s);
    }
    strlist_sort(out);
}

// --- setup and teardown ------------------------------------------------------------

static void hf_free(Hf *h) {
    str_free(&h->out);
    for (size_t i = 0; i < h->pending.len; ++i) str_free(&h->pending.items[i].text);
    array_free(&h->pending);
    array_free(&h->enclosing);
    for (size_t i = 0; i < h->comments.len; ++i) strlist_free(&h->comments.items[i].lines);
    array_free(&h->comments);
    array_free(&h->leaves);
    for (size_t i = 0; i < h->header_pragmas.len; ++i) str_free(&h->header_pragmas.items[i].text);
    array_free(&h->header_pragmas);
    hf_fixity_free(h);
    str_free(&h->error);
    if (h->tree) ts_tree_delete(h->tree);
}

// Parses and prepares; false with h->error set on a refusal.
static bool setup(Hf *h, StrView src, bool print) {
    memset(h, 0, sizeof *h);
    h->src = src;
    h->req = HF_VERY_BEGINNING;
    h->line_atom_end_row = -1;
    for (size_t i = 0; i < src.len; ++i) {
        if (src.ptr[i] == '\t') {
            str_set(&h->error, SV_LIT("tab characters (ormolu's layout is in spaces)"));
            int line = 1;
            for (size_t k = 0; k < i; ++k) line += src.ptr[k] == '\n';
            h->error_line = line;
            return false;
        }
    }
    h->tree = parse(src);
    if (!h->tree) {
        str_set(&h->error, SV_LIT("no Haskell parser"));
        return false;
    }
    TSNode root = ts_tree_root_node(h->tree);
    Walk w = {0};
    walk(root, &w);
    bool ok = true;
    if (w.error || w.cpp) {
        str_set(&h->error, w.cpp ? SV_LIT("CPP directives (formatting them is not attempted)")
                                 : SV_LIT("a syntax error"));
        h->error_line = (int)ts_node_start_point(w.error_at).row + 1;
        ok = false;
    }
    if (ok && print) {
        qsort(w.starts.items, w.starts.len, sizeof *w.starts.items, cmp_u32);
        size_t k = 0;
        for (size_t i = 0; i < w.starts.len; ++i)
            if (!k || w.starts.items[i] != w.starts.items[k - 1]) w.starts.items[k++] = w.starts.items[i];
        w.starts.len = k;
        h->leaves.items = w.starts.items;
        h->leaves.len = w.starts.len;
        h->leaves.cap = w.starts.cap;
        w.starts.items = NULL;
        w.starts.len = w.starts.cap = 0;
    }
    if (ok) {
        Lines l = {src, ARRAY_INIT, -1};
        array_push(&l.starts, 0);
        for (size_t i = 0; i < src.len; ++i)
            if (src.ptr[i] == '\n') array_push(&l.starts, (uint32_t)(i + 1));
        const uint32_t first_code = h->leaves.len ? h->leaves.items[0] : (uint32_t)src.len;
        size_t pending_from = 0, order = 0;
        bool in_header = true;
        for (size_t i = 0; i < w.comments.len; ++i) {
            TSNode n = w.comments.items[i];
            // the SOURCE pragma of an import is part of the import
            TSNode parent = ts_node_parent(n);
            if (hf_is(n, "pragma") && hf_is(parent, "import")) continue;
            if (in_header && ts_node_start_byte(n) < first_code && hf_is(n, "pragma")) {
                const size_t before = h->comments.len;
                if (header_pragma(h, hf_text(h, n), pending_from, before, &order)) {
                    // keep the row bookkeeping of mkComment in step
                    (void)atoms_before(&l, (int)ts_node_start_point(n).row);
                    pending_from = before;
                    continue;
                }
            }
            if (ts_node_start_byte(n) >= first_code) in_header = false;
            collect_comment(h, &l, n);
        }
        // comments that went with a header pragma leave the stream's order
        array_free(&l.starts);
        h->qualified_post = has_ext(h, "ImportQualifiedPost") || has_ext(h, "GHC2021") || has_ext(h, "GHC2024");
        hf_fixity_setup(h, root, !has_ext(h, "NoImplicitPrelude"));
    }
    array_free(&w.comments);
    array_free(&w.starts);
    return ok;
}

static bool canon(StrView src, Str *tree_out, StrList *comments_out, Str *error, int *error_line) {
    Hf h;
    if (!setup(&h, src, false)) {
        if (error) str_set(error, str_view(&h.error));
        if (error_line) *error_line = h.error_line;
        hf_free(&h);
        return false;
    }
    Canon c = {&h, src, STR_INIT, STRLIST_INIT};
    canon_node(&c, ts_tree_root_node(h.tree));
    for (size_t i = 0; i < c.import_entries.len; ++i) {
        str_append(&c.out, str_view(&c.import_entries.items[i]));
        str_push(&c.out, '\n');
    }
    *tree_out = c.out;
    strlist_free(&c.import_entries);
    canon_comments(&h, comments_out);
    hf_free(&h);
    return true;
}

static bool strlists_eq(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

static int first_diff_line(StrView a, StrView b) {
    int line = 1;
    for (size_t i = 0; i < a.len && i < b.len; ++i) {
        if (a.ptr[i] != b.ptr[i]) return line;
        if (a.ptr[i] == '\n') ++line;
    }
    return line;
}

HaskellFormatResult haskell_format(StrView source) {
    HaskellFormatResult r = {0};
    Hf h;
    if (!setup(&h, source, true)) {
        r.error = h.error;
        h.error = (Str)STR_INIT;
        r.error_line = h.error_line;
        hf_free(&h);
        return r;
    }
    hf_module(&h, ts_tree_root_node(h.tree));
    if (!h.failed) {
        for (size_t i = 0; i < h.comments.len; ++i) {
            if (h.comments.items[i].lines.len) {
                hf_fail(&h, (TSNode){0}, "a comment the printer did not place");
                h.error_line = h.comments.items[i].start_row + 1;
                break;
            }
        }
    }
    if (h.failed) {
        r.error = h.error;
        h.error = (Str)STR_INIT;
        r.error_line = h.error_line;
        hf_free(&h);
        return r;
    }
    // trailing whitespace, and exactly one final newline
    Str out = STR_INIT;
    {
        StrView o = str_view(&h.out);
        StrView rest = o, line;
        while (sv_split_next(&rest, '\n', &line)) {
            str_append(&out, sv_trim_right(line));
            str_push(&out, '\n');
        }
        while (out.len >= 2 && out.ptr[out.len - 1] == '\n' && out.ptr[out.len - 2] == '\n') out.len--;
        if (out.len == 1) out.len = 0;
        if (out.ptr) out.ptr[out.len] = 0;
    }
    hf_free(&h);
    // the check: same tree, same comments
    Str t1 = STR_INIT, t2 = STR_INIT;
    StrList c1 = STRLIST_INIT, c2 = STRLIST_INIT;
    int line = 0;
    Str err = STR_INIT;
    canon(source, &t1, &c1, NULL, NULL);
    if (!canon(str_view(&out), &t2, &c2, &err, &line)) {
        r.error = str_printf("the formatted text would not parse (%s)", str_cstr(&err));
        r.error_line = 0;
        str_free(&out);
    } else if (!sv_eq(str_view(&t1), str_view(&t2))) {
        r.error = str_from_cstr("formatting would change the code; refused");
        (void)first_diff_line;
        str_free(&out);
    } else if (!strlists_eq(&c1, &c2)) {
        r.error = str_from_cstr("formatting would change the comments; refused");
        str_free(&out);
    } else {
        r.ok = true;
        r.text = out;
    }
    str_free(&err);
    str_free(&t1);
    str_free(&t2);
    strlist_free(&c1);
    strlist_free(&c2);
    return r;
}

void haskell_format_free(HaskellFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
