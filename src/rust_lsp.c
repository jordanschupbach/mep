// mep's Rust language server, analysis half: see rust_lsp.h.
//
// The document is lexed (rust_lex.h) and its items extracted
// (rust_lsp_index.h); the workspace index holds every other file's items.
// Types are strings ("Result<Option<DataFrame>>"): an expression's type is
// worked out backwards from the token before the cursor's `.` -- a local
// binding, a call through its declared return type, `?`, a field -- and the
// members of a type are its inherent and trait impls' items, its traits'
// provided methods, its Deref target's, and for std types the vocabulary's
// (rust_lsp_vocab.h).
//
// Every string a query makes lives in the query's arena (StrViews
// throughout); the document owns its text, tokens and items.
#include "rust_lsp.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/arena_array.h"
#include "base/map.h"
#include "base/sort.h"
#include "rust_format.h"
#include "rust_lex.h"
#include "rust_lsp_index.h"
#include "rust_lsp_vocab.h"
#include "rust_parse.h"

#define LIST(T)        \
    struct {           \
        T *items;      \
        size_t len;    \
        size_t cap;    \
    }

typedef LIST(StrView) SVList;
typedef LIST(uint32_t) U32List;

struct RustLspDocument {
    StrList lines;
    Str text;
    Str path;  // canonical, "" if none
    U32List line_starts;
    Arena arena;  // the tokens and the diagnostics' messages
    LexResult lex;
    size_t ntok;  // tokens without Eof
    RustIndexedFile items;
    LIST(RustLspDiagnostic) diagnostics;
};

// --- Strings in an arena ---------------------------------------------------------------------------

static StrView acopy(Arena *a, StrView s) {
    char *p = arena_alloc(a, s.len + 1);
    if (s.len) memcpy(p, s.ptr, s.len);
    p[s.len] = '\0';
    return sv_make(p, s.len);
}

static StrView cat_n(Arena *a, const StrView *parts, size_t n) {
    size_t len = 0;
    for (size_t i = 0; i < n; i++) len += parts[i].len;
    char *p = arena_alloc(a, len + 1);
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        if (parts[i].len) memcpy(p + at, parts[i].ptr, parts[i].len);
        at += parts[i].len;
    }
    p[len] = '\0';
    return sv_make(p, len);
}

#define CAT(a, ...) \
    cat_n((a), (const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))
#define L(lit) SV_LIT(lit)
#define CS(cstr) sv_from_cstr(cstr)

static StrView take_str(Arena *a, Str *s) {
    StrView v = acopy(a, str_view(s));
    str_free(s);
    return v;
}

static size_t sv_rfind(StrView s, StrView needle) {
    if (needle.len > s.len) return SV_NPOS;
    for (size_t i = s.len - needle.len + 1; i-- > 0;)
        if (needle.len == 0 || memcmp(s.ptr + i, needle.ptr, needle.len) == 0) return i;
    return SV_NPOS;
}

static bool starts(StrView s, const char *prefix) { return sv_starts_with(s, sv_from_cstr(prefix)); }
static bool eq(StrView s, const char *c) { return sv_eq_cstr(s, c); }
static StrView sv_of(const Str *s) { return str_view(s); }

// --- Small helpers -----------------------------------------------------------------------------------

static bool is_word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static bool starts_with_i(StrView s, StrView prefix) {
    if (prefix.len > s.len) return false;
    for (size_t i = 0; i < prefix.len; i++)
        if (tolower((unsigned char)s.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    return true;
}

static SVList split_path(Arena *a, StrView s) {
    SVList out = {0};
    size_t start = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (i + 1 < s.len && s.ptr[i] == ':' && s.ptr[i + 1] == ':') {
            arena_push(a, &out, sv_sub(s, start, i - start));
            start = i + 2;
            i++;
        }
    }
    arena_push(a, &out, sv_tail(s, start));
    return out;
}

static StrView join_path(Arena *a, const SVList *segs, size_t from, size_t to) {
    Str out = STR_INIT;
    for (size_t i = from; i < to && i < segs->len; i++) {
        if (out.len) str_append_cstr(&out, "::");
        str_append(&out, segs->items[i]);
    }
    return take_str(a, &out);
}

// The first sentence of a doc (its first paragraph, cut at ". ").
static StrView summary(Arena *a, StrView doc) {
    Str para = STR_INIT;
    size_t start = 0;
    while (start < doc.len) {
        size_t nl = sv_find_char(doc, '\n', start);
        if (nl == SV_NPOS) nl = doc.len;
        const StrView t = sv_trim(sv_sub(doc, start, nl - start));
        start = nl + 1;
        if (t.len == 0) {
            if (para.len) break;
            continue;
        }
        if (starts(t, "```") || t.ptr[0] == '#') {
            if (para.len) break;
            continue;
        }
        if (para.len) str_push(&para, ' ');
        str_append(&para, t);
    }
    const size_t dot = sv_find(str_view(&para), L(". "), 0);
    if (dot != SV_NPOS) str_truncate(&para, dot + 1);
    if (para.len > 200) {
        str_truncate(&para, 197);
        str_append_cstr(&para, "...");
    }
    for (size_t i = 0; i < para.len; i++)
        if (para.ptr[i] == '\t') para.ptr[i] = ' ';
    return take_str(a, &para);
}

// --- Types as strings ----------------------------------------------------------------------------------

// Drops `&`, `&mut`, `mut`, lifetimes, `dyn`/`impl` and surrounding space.
static StrView norm_type(StrView t) {
    static const char *const kws[] = {"mut ", "dyn ", "impl ", "const "};
    t = sv_trim(t);
    for (;;) {
        if (t.len && t.ptr[0] == '&') {
            t = sv_trim(sv_tail(t, 1));
            continue;
        }
        if (t.len && t.ptr[0] == '\'') {
            size_t i = 1;
            while (i < t.len && is_word_char(t.ptr[i])) i++;
            t = sv_trim(sv_tail(t, i));
            continue;
        }
        bool changed = false;
        for (size_t k = 0; k < 4; k++) {
            if (starts(t, kws[k])) {
                t = sv_trim(sv_tail(t, strlen(kws[k])));
                changed = true;
            }
        }
        if (starts(t, "*const ") || starts(t, "*mut ")) {
            t = sv_trim(sv_tail(t, sv_find_char(t, ' ', 0) + 1));
            changed = true;
        }
        if (!changed) break;
    }
    return t;
}

// Top-level comma split of s.
static SVList split_top(Arena *a, StrView s) {
    SVList out = {0};
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') {
            depth++;
        } else if (c == '>' && !(i > 0 && s.ptr[i - 1] == '-')) {
            depth--;
        } else if (c == ')' || c == ']' || c == '}') {
            depth--;
        } else if (c == ',' && depth == 0) {
            arena_push(a, &out, sv_trim(sv_sub(s, start, i - start)));
            start = i + 1;
        }
    }
    const StrView last = sv_trim(sv_tail(s, start));
    if (last.len) arena_push(a, &out, last);
    return out;
}

// "Vec<T>" -> "Vec"; "std::result::Result<T, E>" -> "Result"; "[T]" -> "slice"; "[T; 3]" -> "array";
// "(A, B)" -> "tuple".
static StrView type_head(StrView raw) {
    const StrView t = norm_type(raw);
    if (t.len == 0) return t;
    if (t.ptr[0] == '[') return sv_find_char(t, ';', 0) != SV_NPOS ? L("array") : L("slice");
    if (t.ptr[0] == '(') return eq(t, "()") ? L("unit") : L("tuple");
    size_t end = 0;
    while (end < t.len && t.ptr[end] != '<' && t.ptr[end] != ' ' && t.ptr[end] != '(') end++;
    StrView path = sv_sub(t, 0, end);
    const size_t colon = sv_rfind(path, L("::"));
    if (colon != SV_NPOS) path = sv_tail(path, colon + 2);
    return path;
}

// The generic arguments of the outermost type, lifetimes dropped; [T] / [T; N] give {T}.
static SVList type_args(Arena *a, StrView raw) {
    const StrView t = norm_type(raw);
    SVList out = {0};
    if (t.len == 0) return out;
    if (t.ptr[0] == '[') {
        StrView inner = sv_sub(t, 1, t.len >= 2 ? t.len - 2 : 0);
        const size_t semi = sv_rfind_char(inner, ';');
        if (semi != SV_NPOS) inner = sv_sub(inner, 0, semi);
        arena_push(a, &out, sv_trim(inner));
        return out;
    }
    if (t.ptr[0] == '(') return split_top(a, sv_sub(t, 1, t.len >= 2 ? t.len - 2 : 0));
    const size_t lt = sv_find_char(t, '<', 0);
    if (lt == SV_NPOS) return out;
    int depth = 0;
    size_t close = SV_NPOS;
    for (size_t i = lt; i < t.len; i++) {
        if (t.ptr[i] == '<') {
            depth++;
        } else if (t.ptr[i] == '>' && !(i > 0 && t.ptr[i - 1] == '-')) {
            if (--depth == 0) {
                close = i;
                break;
            }
        }
    }
    if (close == SV_NPOS) close = t.len;
    SVList parts = split_top(a, sv_sub(t, lt + 1, close - lt - 1));
    for (size_t k = 0; k < parts.len; k++) {
        const StrView arg = parts.items[k];
        if (arg.len && arg.ptr[0] == '\'') continue;  // lifetime
        if (sv_find_char(arg, '=', 0) != SV_NPOS && sv_find(arg, L("=="), 0) == SV_NPOS) continue;  // Item = T
        arena_push(a, &out, arg);
    }
    return out;
}

// A name -> type substitution map; a later set of a name replaces its value.
typedef struct {
    StrView key, value;
} SubstPair;
typedef LIST(SubstPair) Subst;

static void subst_set(Arena *a, Subst *m, StrView key, StrView value) {
    for (size_t i = 0; i < m->len; i++) {
        if (sv_eq(m->items[i].key, key)) {
            m->items[i].value = value;
            return;
        }
    }
    SubstPair pair = {key, value};
    arena_push(a, m, pair);
}

static const StrView *subst_get(const Subst *m, StrView key) {
    for (size_t i = 0; i < m->len; i++)
        if (sv_eq(m->items[i].key, key)) return &m->items[i].value;
    return NULL;
}

// Whole-identifier replacement of the names in `map` (path segments other than the first kept).
static StrView subst(Arena *a, StrView t, const Subst *map) {
    if (!map || map->len == 0) return t;
    Str out = STR_INIT;
    for (size_t i = 0; i < t.len;) {
        if (is_word_char(t.ptr[i]) && (i == 0 || (!is_word_char(t.ptr[i - 1]) && t.ptr[i - 1] != '\''))) {
            size_t j = i;
            while (j < t.len && is_word_char(t.ptr[j])) j++;
            const StrView w = sv_sub(t, i, j - i);
            const bool after_sep = i >= 2 && t.ptr[i - 1] == ':' && t.ptr[i - 2] == ':';
            const StrView *to = subst_get(map, w);
            str_append(&out, (to && !after_sep) ? *to : w);
            i = j;
        } else {
            str_push(&out, t.ptr[i++]);
        }
    }
    return take_str(a, &out);
}

// The generic parameter names in a declaration's signature ("pub struct Vec<T, A: Allocator = Global>").
static SVList signature_generics(Arena *a, StrView sig, StrView name) {
    SVList out = {0};
    size_t at = sv_find(sig, name, 0);
    while (at != SV_NPOS) {
        const size_t after = at + name.len;
        const bool word = (at == 0 || !is_word_char(sig.ptr[at - 1])) &&
                          (after >= sig.len || !is_word_char(sig.ptr[after]));
        if (word) break;
        at = sv_find(sig, name, at + 1);
    }
    if (at == SV_NPOS) return out;
    const size_t i = at + name.len;
    if (i >= sig.len || sig.ptr[i] != '<') return out;
    int depth = 0;
    size_t close = i;
    for (; close < sig.len; close++) {
        if (sig.ptr[close] == '<') {
            depth++;
        } else if (sig.ptr[close] == '>' && sig.ptr[close - 1] != '-' && --depth == 0) {
            break;
        }
    }
    SVList params = split_top(a, sv_sub(sig, i + 1, close - i - 1));
    for (size_t k = 0; k < params.len; k++) {
        StrView q = params.items[k];
        if (starts(q, "const ")) q = sv_tail(q, 6);
        if (q.len && q.ptr[0] == '\'') continue;
        size_t e = 0;
        while (e < q.len && is_word_char(q.ptr[e])) e++;
        if (e) arena_push(a, &out, sv_sub(q, 0, e));
    }
    return out;
}

// The parameter list's closing paren in a fn signature, or SV_NPOS.
static size_t params_close(StrView sig, size_t *open_out) {
    const size_t fn = sv_find(sig, L("fn "), 0);
    const size_t open = sv_find_char(sig, '(', fn == SV_NPOS ? 0 : fn);
    if (open == SV_NPOS) return SV_NPOS;
    if (open_out) *open_out = open;
    int depth = 0;
    for (size_t i = open; i < sig.len; i++) {
        if (sig.ptr[i] == '(') {
            depth++;
        } else if (sig.ptr[i] == ')' && --depth == 0) {
            return i;
        }
    }
    return SV_NPOS;
}

// The return type in a fn signature ("" for none), `where` clause dropped.
static StrView signature_return(StrView sig) {
    const size_t close = params_close(sig, NULL);
    if (close == SV_NPOS) return L("");
    const size_t arrow = sv_find(sig, L("->"), close);
    if (arrow == SV_NPOS) return L("");
    StrView ret = sv_tail(sig, arrow + 2);
    const size_t where = sv_find(ret, L(" where "), 0);
    if (where != SV_NPOS) ret = sv_sub(ret, 0, where);
    return sv_trim(ret);
}

// The parameter texts of a fn signature, self dropped.
static SVList signature_params(Arena *a, StrView sig) {
    SVList out = {0};
    size_t open = 0;
    const size_t close = params_close(sig, &open);
    if (close == SV_NPOS) return out;
    SVList parts = split_top(a, sv_sub(sig, open + 1, close - open - 1));
    for (size_t k = 0; k < parts.len; k++) {
        const StrView n = norm_type(parts.items[k]);
        if (eq(n, "self") || starts(n, "self:") || starts(n, "self :")) continue;
        arena_push(a, &out, parts.items[k]);
    }
    return out;
}

// --- Lookup tables over the index ----------------------------------------------------------------------

typedef struct {
    const RustIndexedItem *item;
    const RustIndexedFile *file;
} Ref;
typedef LIST(Ref) RefList;  // in a query's arena, except the tables' (malloc'd)

typedef struct {
    bool ready;
    unsigned gen;
    RustWorkspaceIndexedFiles files;
    StrMap by_name;         // free items (owner "") by name -> RefList
    StrMap members;         // owner -> members
    StrMap impls;           // self type -> impl blocks
    StrMap by_module;       // module path -> free items
    StrMap member_by_name;  // member name -> members
    StrMap crates;          // set
    size_t count;
} Tables;

static Tables g_tables;

static void table_free(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) {
        RefList *list = strmap_value_at(m, i);
        array_free(list);
    }
    strmap_free(m);
    strmap_init(m, sizeof(RefList));
}

static void table_add(StrMap *m, StrView key, Ref r) {
    RefList *list = strmap_put(m, key, NULL);
    array_push(list, r);
}

static const RefList *table_get(const StrMap *m, StrView key) { return strmap_get(m, key); }

static const Tables *index_tables(void) {
    Tables *t = &g_tables;
    if (!t->ready) {
        t->ready = true;
        strmap_init(&t->by_name, sizeof(RefList));
        strmap_init(&t->members, sizeof(RefList));
        strmap_init(&t->impls, sizeof(RefList));
        strmap_init(&t->by_module, sizeof(RefList));
        strmap_init(&t->member_by_name, sizeof(RefList));
        strmap_init(&t->crates, sizeof(bool));
    }
    if (t->gen == rust_lsp_index_generation()) return t;
    table_free(&t->by_name);
    table_free(&t->members);
    table_free(&t->impls);
    table_free(&t->by_module);
    table_free(&t->member_by_name);
    strmap_clear(&t->crates);
    array_free(&t->files);
    t->count = 0;
    t->gen = rust_lsp_index_generation();
    t->files = rust_lsp_indexed_files();
    for (size_t fi = 0; fi < t->files.len; fi++) {
        const RustIndexedFile *f = t->files.items[fi];
        if (f->crate.len) strmap_put(&t->crates, sv_of(&f->crate), NULL);
        for (size_t ii = 0; ii < f->items.len; ii++) {
            const RustIndexedItem *it = &f->items.items[ii];
            t->count++;
            const Ref r = {it, f};
            if (it->kind == RUST_INDEX_Impl) {
                table_add(&t->impls, sv_of(&it->name), r);
            } else if (it->owner.len == 0) {
                table_add(&t->by_name, sv_of(&it->name), r);
                table_add(&t->by_module, sv_of(&it->module), r);
            } else {
                table_add(&t->members, sv_of(&it->owner), r);
                table_add(&t->member_by_name, sv_of(&it->name), r);
            }
        }
    }
    return t;
}

static bool is_type_kind(unsigned k) {
    return k == RUST_INDEX_Struct || k == RUST_INDEX_Enum || k == RUST_INDEX_Union || k == RUST_INDEX_Trait ||
           k == RUST_INDEX_TypeAlias;
}

static bool is_fn_kind(unsigned k) { return k == RUST_INDEX_Fn || k == RUST_INDEX_Method || k == RUST_INDEX_AssocFn; }

static bool is_module_name(StrView s) {
    return eq(s, "crate") || eq(s, "self") || eq(s, "super") || eq(s, "std") || eq(s, "core") || eq(s, "alloc");
}

// A member found for a type: an index item or a std vocabulary entry, with the type
// substitutions (Self, generics) for its signature types.
typedef struct {
    Ref ref;
    const RustVocabEntry *vocab;
    StrView owner;  // the type it was found on
    const Subst *subst;
} Member;
typedef LIST(Member) MemberList;

typedef struct {
    StrView name;
    size_t tok;              // the name's token
    StrView type;            // declared type, if any
    size_t expr_lo, expr_hi; // initializer tokens [lo, hi)
    int unwrap;              // 1: inner of a Some/Ok pattern, 2: of Err
    bool iter;               // for x in EXPR: the element type
} Binding;
typedef LIST(Binding) BindingList;

typedef LIST(const RustVocabEntry *) EntryList;

// --- The document's geometry ----------------------------------------------------------------------------

static int doc_line_of(const RustLspDocument *doc, uint32_t off) {
    size_t lo = 0, hi = doc->line_starts.len;  // upper_bound
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (off < doc->line_starts.items[mid]) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return (int)lo - 1;
}

static int doc_col_of(const RustLspDocument *doc, uint32_t off) {
    return (int)(off - doc->line_starts.items[(size_t)doc_line_of(doc, off)]);
}

static uint32_t doc_offset(const RustLspDocument *doc, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->line_starts.len) return (uint32_t)doc->text.len;
    const uint32_t start = doc->line_starts.items[(size_t)line];
    const size_t len = doc->lines.items[(size_t)line].len;
    size_t c = (size_t)(col > 0 ? col : 0);
    if (c > len) c = len;
    return start + (uint32_t)c;
}

static const Token *doc_tok(const RustLspDocument *doc, size_t i) {
    const size_t last = doc->lex.tokens.len - 1;
    return &doc->lex.tokens.items[i < last ? i : last];
}

static RustLspRange doc_range_of_tok(const RustLspDocument *doc, size_t i) {
    RustLspRange r;
    r.line = doc_line_of(doc, doc_tok(doc, i)->span.lo);
    r.col = doc_col_of(doc, doc_tok(doc, i)->span.lo);
    r.end_line = doc_line_of(doc, doc_tok(doc, i)->span.hi);
    r.end_col = doc_col_of(doc, doc_tok(doc, i)->span.hi);
    return r;
}

// --- The analysis context (document + index) -------------------------------------------------------------

typedef struct {
    const RustLspDocument *doc;
    const Tables *tables;
    Arena *a;
} Ctx;

static Ctx ctx_make(const RustLspDocument *doc, Arena *a) {
    Ctx c = {doc, index_tables(), a};
    return c;
}

#define ITEMS(c) (&(c)->doc->items)

// -- Items, document first, then the index (the document's own file skipped) --
static bool from_doc(const Ctx *c, Ref r) { return r.file == ITEMS(c); }
static bool shadowed(const Ctx *c, Ref r) {
    return c->doc->path.len && sv_eq(sv_of(&r.file->path), sv_of(&c->doc->path)) && !from_doc(c, r);
}

static RefList free_by_name(const Ctx *c, StrView name) {
    RefList out = {0};
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t i = 0; i < items->len; i++) {
        const RustIndexedItem *it = &items->items[i];
        if (it->owner.len == 0 && it->kind != RUST_INDEX_Impl && sv_eq(sv_of(&it->name), name)) {
            Ref r = {it, ITEMS(c)};
            arena_push(c->a, &out, r);
        }
    }
    const RefList *f = table_get(&c->tables->by_name, name);
    if (f)
        for (size_t i = 0; i < f->len; i++)
            if (!shadowed(c, f->items[i])) arena_push(c->a, &out, f->items[i]);
    return out;
}

static RefList members_of_owner(const Ctx *c, StrView owner) {
    RefList out = {0};
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t i = 0; i < items->len; i++) {
        const RustIndexedItem *it = &items->items[i];
        if (it->kind != RUST_INDEX_Impl && sv_eq(sv_of(&it->owner), owner)) {
            Ref r = {it, ITEMS(c)};
            arena_push(c->a, &out, r);
        }
    }
    const RefList *f = table_get(&c->tables->members, owner);
    if (f)
        for (size_t i = 0; i < f->len; i++)
            if (!shadowed(c, f->items[i])) arena_push(c->a, &out, f->items[i]);
    return out;
}

static RefList impls_of(const Ctx *c, StrView self) {
    RefList out = {0};
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t i = 0; i < items->len; i++) {
        const RustIndexedItem *it = &items->items[i];
        if (it->kind == RUST_INDEX_Impl && sv_eq(sv_of(&it->name), self)) {
            Ref r = {it, ITEMS(c)};
            arena_push(c->a, &out, r);
        }
    }
    const RefList *f = table_get(&c->tables->impls, self);
    if (f)
        for (size_t i = 0; i < f->len; i++)
            if (!shadowed(c, f->items[i])) arena_push(c->a, &out, f->items[i]);
    return out;
}

static const RustIndexedItem *type_item(const Ctx *c, StrView name) {
    RefList refs = free_by_name(c, name);
    for (size_t i = 0; i < refs.len; i++)
        if (is_type_kind(refs.items[i].item->kind)) return refs.items[i].item;
    return NULL;
}

static StrView canonical_path(const Ctx *c, StrView path) {
    Str s = rust_vocab_canonical_path(path);
    return take_str(c->a, &s);
}

static const Str *doc_use(const Ctx *c, StrView name) { return strmap_get(&ITEMS(c)->imports.aliases, name); }

// The vocabulary path a type name means here: a `use` of the document, the prelude, a primitive.
static StrView vocab_path(const Ctx *c, StrView name) {
    if (name.len == 0) return L("");
    if (eq(name, "slice") || eq(name, "array") || eq(name, "str") || eq(name, "tuple") || eq(name, "unit"))
        return name;
    const Str *u = doc_use(c, name);
    if (u) return canonical_path(c, sv_of(u));
    if (sv_find(name, L("::"), 0) != SV_NPOS) return canonical_path(c, name);
    RustPrelude prelude = rust_vocab_prelude_find(name, 2021);
    for (size_t i = 0; i < prelude.len; i++) {
        const RustVocabPreludeName *p = prelude.items[i];
        if (p->kind != RUST_VOCAB_DERIVE && p->kind != RUST_VOCAB_MACRO) {
            const StrView path = CS(p->path);
            array_free(&prelude);
            return path;
        }
    }
    array_free(&prelude);
    const RustVocabEntry *e = rust_vocab_find(name);
    if (e && e->kind == RUST_VOCAB_PRIMITIVE) return CS(e->path);
    const StrList *globs = &ITEMS(c)->imports.globs;
    for (size_t i = 0; i < globs->len; i++) {  // `use std::collections::*`
        const StrView path = canonical_path(c, CAT(c->a, sv_of(&globs->items[i]), L("::"), name));
        if (path.len) return path;
    }
    return L("");
}

static StrView resolve_alias(const Ctx *c, StrView t, int depth) {
    if (depth > 4) return t;
    const StrView head = type_head(t);
    if (head.len == 0) return t;
    RefList refs = free_by_name(c, head);
    for (size_t i = 0; i < refs.len; i++) {
        const RustIndexedItem *it = refs.items[i].item;
        if (it->kind != RUST_INDEX_TypeAlias || it->type.len == 0) continue;
        Subst m = {0};
        const SVList args = type_args(c->a, t);
        for (size_t k = 0; k < it->generics.len && k < args.len; k++)
            subst_set(c->a, &m, sv_of(&it->generics.items[k]), args.items[k]);
        const StrView target = subst(c->a, sv_of(&it->type), &m);
        if (sv_eq(type_head(target), head)) return target;  // `type Result<T> = std::result::Result<T, Error>`
        return resolve_alias(c, target, depth + 1);
    }
    return t;
}

// A set of names for one members walk.
static bool set_insert(StrMap *set, StrView key) {
    bool added = false;
    strmap_put(set, key, &added);
    return added;
}

typedef struct {
    StrView name;
    MemberList *out;
    StrMap *seen_types, *seen_names;
} MembersWalk;

static bool walk_take(MembersWalk *w, StrView n) {
    return w->name.len == 0 ? set_insert(w->seen_names, n) : sv_eq(n, w->name);
}

// -- Members of a type --
static void collect_members(const Ctx *c, StrView type_in, MembersWalk *w, int depth) {
    if (depth > 6) return;
    const StrView type = resolve_alias(c, type_in, 0);
    const StrView head = type_head(type);
    if (head.len == 0 || eq(head, "_")) return;
    if (!set_insert(w->seen_types, head)) return;
    const SVList args = type_args(c->a, type);
    Subst *sub = arena_calloc(c->a, 1, sizeof *sub);
    subst_set(c->a, sub, L("Self"), norm_type(type));
    const RustIndexedItem *ti = type_item(c, head);
    if (ti)
        for (size_t i = 0; i < ti->generics.len && i < args.len; i++)
            subst_set(c->a, sub, sv_of(&ti->generics.items[i]), args.items[i]);
    StrView deref_target = L("");
    RefList own = members_of_owner(c, head);
    for (size_t i = 0; i < own.len; i++) {
        const RustIndexedItem *it = own.items[i].item;
        if (it->kind == RUST_INDEX_AssocType && eq(sv_of(&it->name), "Target") && eq(sv_of(&it->trait), "Deref"))
            deref_target = sv_of(&it->type);
        if (it->kind == RUST_INDEX_AssocType) continue;
        if (!walk_take(w, sv_of(&it->name))) continue;
        Member m = {own.items[i], NULL, head, sub};
        arena_push(c->a, w->out, m);
    }
    // Provided methods of the traits it implements (declared in the index).
    RefList impls = impls_of(c, head);
    for (size_t k = 0; k < impls.len; k++) {
        const RustIndexedItem *impl = impls.items[k].item;
        if (impl->trait.len == 0) continue;
        RefList trait_members = members_of_owner(c, sv_of(&impl->trait));
        for (size_t i = 0; i < trait_members.len; i++) {
            const RustIndexedItem *it = trait_members.items[i].item;
            if (!is_fn_kind(it->kind) && it->kind != RUST_INDEX_AssocConst) continue;
            if (!sv_eq(sv_of(&it->trait), sv_of(&it->owner))) continue;  // the trait's own declarations
            if (!walk_take(w, sv_of(&it->name))) continue;
            Member m = {trait_members.items[i], NULL, head, sub};
            arena_push(c->a, w->out, m);
        }
    }
    // The standard library.
    const StrView vpath = vocab_path(c, head);
    if (vpath.len) {
        Subst *vsub = arena_calloc(c->a, 1, sizeof *vsub);
        subst_set(c->a, vsub, L("Self"), norm_type(type));
        SVList gen = {0};
        if (eq(vpath, "slice") || eq(vpath, "array")) {
            arena_push(c->a, &gen, L("T"));
        } else {
            const RustVocabEntry *te = rust_vocab_find(vpath);
            if (te) gen = signature_generics(c->a, CS(te->signature), head);
        }
        for (size_t i = 0; i < gen.len && i < args.len; i++) subst_set(c->a, vsub, gen.items[i], args.items[i]);
        RustMemberRefs refs = rust_vocab_type_members(vpath, false);
        for (size_t i = 0; i < refs.len; i++) {
            const RustVocabEntry *e = refs.items[i].entry;
            if (e->kind == RUST_VOCAB_ASSOC_TYPE) continue;
            if (!walk_take(w, CS(e->name))) continue;
            Member m = {{NULL, NULL}, e, vpath, vsub};
            arena_push(c->a, w->out, m);
        }
        array_free(&refs);
        const StrView dt = rust_vocab_deref_target(vpath);
        if (deref_target.len == 0 && dt.len) {
            if (eq(dt, "slice")) {
                deref_target = CAT(c->a, L("["), args.len == 0 ? L("T") : args.items[0], L("]"));  // Vec<T> -> [T]
            } else {
                deref_target = dt;
            }
        }
        if ((eq(head, "Box") || eq(head, "Rc") || eq(head, "Arc") || eq(head, "RefMut") || eq(head, "Ref") ||
             eq(head, "MutexGuard")) &&
            args.len)
            deref_target = args.items[0];
    }
    if (deref_target.len) collect_members(c, subst(c->a, deref_target, sub), w, depth + 1);
}

static MemberList members(const Ctx *c, StrView type, StrView name) {
    MemberList out = {0};
    StrMap seen_types, seen_names;
    strmap_init(&seen_types, sizeof(bool));
    strmap_init(&seen_names, sizeof(bool));
    MembersWalk w = {name, &out, &seen_types, &seen_names};
    collect_members(c, type, &w, 0);
    strmap_free(&seen_types);
    strmap_free(&seen_names);
    return out;
}

// The type a member's use produces: a field's type, a fn's return type, substituted.
static StrView member_type(const Ctx *c, const Member *m) {
    StrView t = L("");
    if (m->ref.item) {
        const RustIndexedItem *it = m->ref.item;
        if (is_fn_kind(it->kind)) {
            t = it->type.len == 0 ? L("()") : sv_of(&it->type);
        } else if (it->kind == RUST_INDEX_Variant) {
            t = sv_of(&it->owner);
        } else {
            t = sv_of(&it->type);
        }
    } else if (m->vocab) {
        const StrView sig = CS(m->vocab->signature);
        if (m->vocab->kind == RUST_VOCAB_METHOD || m->vocab->kind == RUST_VOCAB_ASSOC_FN) {
            t = signature_return(sig);
            if (t.len == 0) t = L("()");
        } else if (m->vocab->kind == RUST_VOCAB_FIELD || m->vocab->kind == RUST_VOCAB_ASSOC_CONST) {
            const size_t colon = sv_find_char(sig, ':', 0);
            if (colon != SV_NPOS) {
                t = sv_tail(sig, colon + 1);
                const size_t eqs = sv_find_char(t, '=', 0);
                if (eqs != SV_NPOS) t = sv_sub(t, 0, eqs);
                t = sv_trim(t);
            }
        } else if (m->vocab->kind == RUST_VOCAB_VARIANT) {
            t = L("Self");
        }
    }
    return subst(c->a, t, m->subst);
}

// -- Tokens --
static size_t tok_at_offset(const Ctx *c, uint32_t off) {  // the first token with span.lo >= off
    size_t lo = 0, hi = c->doc->ntok;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (c->doc->lex.tokens.items[mid].span.lo < off) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static size_t partner(const Ctx *c, size_t i) {
    if (i >= c->doc->lex.partner.len) return i;
    const uint32_t p = c->doc->lex.partner.items[i];
    return p == UINT32_MAX ? i : (size_t)p;
}

static const Token *tok(const Ctx *c, size_t i) { return doc_tok(c->doc, i); }
static bool is(const Ctx *c, size_t i, Tok k) { return i < c->doc->ntok && tok(c, i)->kind == k; }
static bool is_kw(const Ctx *c, size_t i, Kw k) {
    return i < c->doc->ntok && tok(c, i)->kind == RUST_TOK_Ident && tok(c, i)->kw == k;
}
static bool is_ident(const Ctx *c, size_t i) { return i < c->doc->ntok && tok(c, i)->kind == RUST_TOK_Ident; }
static bool is_name(const Ctx *c, size_t i) {  // an identifier usable as a name (weak keywords included)
    if (!is_ident(c, i)) return false;
    const Kw k = tok(c, i)->kw;
    return k == RUST_KW_None || tok(c, i)->raw || k == RUST_KW_Default || k == RUST_KW_Union || k == RUST_KW_Auto ||
           k == RUST_KW_MacroRules || k == RUST_KW_Raw || k == RUST_KW_Safe || k >= RUST_KW_SymIs;
}
static StrView sym(const Ctx *c, size_t i) { return tok(c, i)->sym; }
static StrView text_of(const Ctx *c, size_t a, size_t b) {
    if (a >= b || a >= c->doc->ntok) return L("");
    if (b > c->doc->ntok) b = c->doc->ntok;
    const uint32_t lo = tok(c, a)->span.lo;
    return sv_sub(sv_of(&c->doc->text), lo, tok(c, b - 1)->span.hi - lo);
}
static bool upper_first(StrView n) { return n.len && isupper((unsigned char)n.ptr[0]); }

// -- Locals --
static const RustIndexedItem *enclosing_fn(const Ctx *c, size_t t) {  // the innermost fn holding token `t`
    const int line = doc_line_of(c->doc, tok(c, t)->span.lo);
    const RustIndexedItem *best = NULL;
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t i = 0; i < items->len; i++) {
        const RustIndexedItem *it = &items->items[i];
        if (!is_fn_kind(it->kind)) continue;
        if (it->start_line <= line && line <= it->end_line && (!best || it->start_line >= best->start_line)) best = it;
    }
    return best;
}

// In `if let P = EXPR {`, whether this `{` opens the body (not a struct literal).
static bool is_body_brace(const Ctx *c, size_t brace) {
    if (brace == 0 || !is_ident(c, brace - 1)) return true;
    const StrView n = sym(c, brace - 1);
    return n.len == 0 || !isupper((unsigned char)n.ptr[0]);
}

static void push_binding(const Ctx *c, BindingList *out, Binding b) { arena_push(c->a, out, b); }

// After `let` (also `if let` / `while let`): the pattern, `: T`, `= EXPR`.
static void parse_let(const Ctx *c, size_t k, size_t end, BindingList *out) {
    const size_t ntok = c->doc->ntok;
    size_t p = k;  // the pattern ends at a top-level `:`, `=` or `;`
    while (p < end && !is(c, p, RUST_TOK_Colon) && !is(c, p, RUST_TOK_Eq) && !is(c, p, RUST_TOK_Semi)) {
        if (is(c, p, RUST_TOK_OpenParen) || is(c, p, RUST_TOK_OpenBracket) || is(c, p, RUST_TOK_OpenBrace))
            p = partner(c, p);
        p++;
    }
    StrView type = L("");
    size_t q = p;
    if (is(c, p, RUST_TOK_Colon)) {
        q = p + 1;
        int angle = 0;
        while (q < ntok && !(angle <= 0 && (is(c, q, RUST_TOK_Eq) || is(c, q, RUST_TOK_Semi)))) {
            if (is(c, q, RUST_TOK_Lt)) {
                angle++;
            } else if (is(c, q, RUST_TOK_Gt)) {
                angle--;
            } else if (is(c, q, RUST_TOK_Shr)) {
                angle -= 2;
            } else if (is(c, q, RUST_TOK_OpenParen) || is(c, q, RUST_TOK_OpenBracket)) {
                q = partner(c, q);
            }
            q++;
        }
        type = text_of(c, p + 1, q);
    }
    size_t expr_lo = 0, expr_hi = 0;
    if (is(c, q, RUST_TOK_Eq)) {
        expr_lo = q + 1;
        size_t e = expr_lo;
        while (e < ntok && !is(c, e, RUST_TOK_Semi) && !is_kw(c, e, RUST_KW_Else) &&
               !(is(c, e, RUST_TOK_OpenBrace) && e > expr_lo && is_body_brace(c, e))) {
            if (is(c, e, RUST_TOK_OpenParen) || is(c, e, RUST_TOK_OpenBracket) || is(c, e, RUST_TOK_OpenBrace))
                e = partner(c, e);
            e++;
        }
        expr_hi = e;
    }
    // Simple patterns: `x`, `mut x`, `ref x`, `Some(x)`, `Ok(x)`, `Err(e)`; others bind untyped names.
    size_t s = k;
    while (s < p && (is_kw(c, s, RUST_KW_Mut) || is_kw(c, s, RUST_KW_Ref))) s++;
    if (s + 1 == p && is_name(c, s)) {
        Binding b = {sym(c, s), s, type, expr_lo, expr_hi, 0, false};
        push_binding(c, out, b);
        return;
    }
    if (is_ident(c, s) && is(c, s + 1, RUST_TOK_OpenParen) && partner(c, s + 1) + 1 == p) {
        const StrView ctor = sym(c, s);
        size_t inner = s + 2;
        while (inner < p && (is_kw(c, inner, RUST_KW_Mut) || is_kw(c, inner, RUST_KW_Ref))) inner++;
        if (is_name(c, inner) && inner + 1 == partner(c, s + 1)) {
            Binding b = {sym(c, inner), inner, L(""), expr_lo, expr_hi, eq(ctor, "Err") ? 2 : 1, false};
            push_binding(c, out, b);
            return;
        }
    }
    for (size_t i = k; i < p; i++) {
        if (is_name(c, i) && !is(c, i + 1, RUST_TOK_OpenParen) && !is(c, i + 1, RUST_TOK_PathSep) &&
            !is(c, i + 1, RUST_TOK_OpenBrace) && !(i > k && is(c, i - 1, RUST_TOK_PathSep))) {
            const StrView n = sym(c, i);
            if (upper_first(n)) continue;  // a const / variant
            Binding b = {n, i, L(""), 0, 0, 0, false};
            push_binding(c, out, b);
        }
    }
}

// Bindings visible at token `at` (params, lets, for / if-let / closure patterns), in order.
static BindingList locals_at(const Ctx *c, size_t at, const RustIndexedItem **fn_out) {
    BindingList out = {0};
    const size_t ntok = c->doc->ntok;
    const RustIndexedItem *fn = ntok ? enclosing_fn(c, at < ntok - 1 ? at : ntok - 1) : NULL;
    if (fn_out) *fn_out = fn;
    if (!fn) return out;
    const size_t name = tok_at_offset(c, doc_offset(c->doc, fn->line, fn->col));
    if (!is_ident(c, name)) return out;
    size_t j = name + 1;
    while (j < ntok && !is(c, j, RUST_TOK_OpenParen)) {
        if (is(c, j, RUST_TOK_OpenBrace) || is(c, j, RUST_TOK_Semi)) return out;
        j++;
    }
    if (j >= ntok) return out;
    const size_t pclose = partner(c, j);
    if (fn->params.has_self && fn->owner.len) {
        Binding b = {L("self"), j, sv_of(&fn->owner), 0, 0, 0, false};
        push_binding(c, &out, b);
    }
    for (size_t pi = 0; pi < fn->params.entries.len; pi++) {
        const RustIndexParameter *p = &fn->params.entries.items[pi];
        StrView n = sv_of(&p->name);
        if (starts(n, "mut ")) n = sv_tail(n, 4);
        if (n.len == 0 || !is_word_char(n.ptr[0])) continue;
        for (size_t k = j + 1; k < pclose; k++) {
            if (is_ident(c, k) && sv_eq(sym(c, k), n)) {
                Binding b = {n, k, sv_of(&p->type), 0, 0, 0, false};
                push_binding(c, &out, b);
                break;
            }
        }
    }
    size_t body = pclose + 1;
    while (body < ntok && !is(c, body, RUST_TOK_OpenBrace) && !is(c, body, RUST_TOK_Semi)) {
        if (is(c, body, RUST_TOK_OpenParen) || is(c, body, RUST_TOK_OpenBracket)) body = partner(c, body);
        body++;
    }
    if (!is(c, body, RUST_TOK_OpenBrace)) return out;
    LIST(size_t) scopes = {0};
    // A `for` / `if let` / `while let` binding belongs to the body that follows: its scope
    // starts before the binding, at the body's `{`.
    size_t pending_brace = SIZE_MAX, pending_start = 0;
    const size_t body_end = partner(c, body);
    const size_t end = at < body_end ? at : body_end;
    for (size_t k = body + 1; k < end; k++) {
        const Token *t = tok(c, k);
        if (t->kind == RUST_TOK_OpenBrace) {
            if (k == pending_brace) {
                arena_push(c->a, &scopes, pending_start < out.len ? pending_start : out.len);
                pending_brace = SIZE_MAX;
            } else {
                arena_push(c->a, &scopes, out.len);
            }
            continue;
        }
        if (t->kind == RUST_TOK_CloseBrace) {
            if (scopes.len) {
                const size_t keep = scopes.items[scopes.len - 1];
                if (keep < out.len) out.len = keep;
                scopes.len--;
            }
            continue;
        }
        if (is_kw(c, k, RUST_KW_Let)) {
            if (k > 0 && (is_kw(c, k - 1, RUST_KW_If) || is_kw(c, k - 1, RUST_KW_While))) {
                size_t open = k + 1;  // the body's `{`, not a struct literal's
                while (open < ntok && !(is(c, open, RUST_TOK_OpenBrace) && is_body_brace(c, open))) {
                    if (is(c, open, RUST_TOK_OpenParen) || is(c, open, RUST_TOK_OpenBracket) ||
                        is(c, open, RUST_TOK_OpenBrace))
                        open = partner(c, open);
                    open++;
                }
                pending_brace = open;
                pending_start = out.len;
            }
            parse_let(c, k + 1, end, &out);
            continue;
        }
        if (is_kw(c, k, RUST_KW_For)) {  // for PAT in EXPR {
            size_t in = k + 1;
            while (in < end && !is_kw(c, in, RUST_KW_In) && !is(c, in, RUST_TOK_OpenBrace)) in++;
            if (!is_kw(c, in, RUST_KW_In)) continue;
            size_t open = in + 1;
            while (open < ntok && !is(c, open, RUST_TOK_OpenBrace)) {
                if (is(c, open, RUST_TOK_OpenParen) || is(c, open, RUST_TOK_OpenBracket)) open = partner(c, open);
                open++;
            }
            pending_brace = open;
            pending_start = out.len;
            if (is_name(c, k + 1) && in == k + 2) {
                Binding b = {sym(c, k + 1), k + 1, L(""), in + 1, open, 0, true};
                push_binding(c, &out, b);
            } else {
                for (size_t q = k + 1; q < in; q++)
                    if (is_name(c, q) && !is(c, q + 1, RUST_TOK_OpenParen) && !is(c, q + 1, RUST_TOK_PathSep)) {
                        Binding b = {sym(c, q), q, L(""), 0, 0, 0, false};
                        push_binding(c, &out, b);
                    }
            }
            continue;
        }
        // Closure parameters: `|a, b: T|` after `(`, `,`, `=`, `move`, `return`, `=>`, `{` or `;`.
        if (t->kind == RUST_TOK_Or && k > 0 &&
            (is(c, k - 1, RUST_TOK_OpenParen) || is(c, k - 1, RUST_TOK_Comma) || is(c, k - 1, RUST_TOK_Eq) ||
             is_kw(c, k - 1, RUST_KW_Move) || is_kw(c, k - 1, RUST_KW_Return) || is(c, k - 1, RUST_TOK_FatArrow) ||
             is(c, k - 1, RUST_TOK_OpenBrace) || is(c, k - 1, RUST_TOK_Semi))) {
            size_t close = k + 1;
            while (close < end && !is(c, close, RUST_TOK_Or)) {
                if (is(c, close, RUST_TOK_OpenParen) || is(c, close, RUST_TOK_OpenBracket)) close = partner(c, close);
                close++;
            }
            for (size_t q = k + 1; q < close; q++) {
                if (is_name(c, q) && (q == k + 1 || is(c, q - 1, RUST_TOK_Comma) || is_kw(c, q - 1, RUST_KW_Mut) ||
                                      is(c, q - 1, RUST_TOK_And) || is(c, q - 1, RUST_TOK_OpenParen))) {
                    Binding b = {sym(c, q), q, L(""), 0, 0, 0, false};
                    if (is(c, q + 1, RUST_TOK_Colon)) {
                        size_t e = q + 2;
                        while (e < close && !is(c, e, RUST_TOK_Comma)) e++;
                        b.type = text_of(c, q + 2, e);
                    }
                    push_binding(c, &out, b);
                }
            }
            k = close;
            continue;
        }
    }
    return out;
}

static const Binding *find_local(const BindingList *locals, StrView name, size_t before) {
    for (size_t i = locals->len; i-- > 0;)
        if (sv_eq(locals->items[i].name, name) && locals->items[i].tok < before) return &locals->items[i];
    return NULL;
}

// -- Expression types --
static StrView element_type(const Ctx *c, StrView t_in) {
    const StrView t = resolve_alias(c, t_in, 0);
    const StrView head = type_head(t);
    const SVList args = type_args(c->a, t);
    if (eq(head, "HashMap") || eq(head, "BTreeMap"))
        return args.len >= 2 ? CAT(c->a, L("("), args.items[0], L(", "), args.items[1], L(")")) : L("");
    if (eq(head, "Range") || eq(head, "RangeInclusive")) return args.len == 0 ? L("i32") : args.items[0];
    if (eq(head, "str") || eq(head, "Chars")) return L("char");
    if (args.len) return args.items[0];
    return L("");
}

static StrView unwrap_type(const Ctx *c, StrView t_in, int which) {
    const StrView t = resolve_alias(c, t_in, 0);
    const StrView head = type_head(t);
    const SVList args = type_args(c->a, t);
    if (eq(head, "Option") || eq(head, "Result") || eq(head, "Poll")) {
        const size_t i = (size_t)(which - 1);
        return i < args.len ? args.items[i] : L("");
    }
    return L("");
}

static StrView type_ending_at(const Ctx *c, size_t i, size_t lo, int depth);

static StrView binding_type(const Ctx *c, const Binding *b, int depth) {
    StrView t = b->type;
    if (t.len == 0 && b->expr_hi > b->expr_lo && depth < 20) t = type_ending_at(c, b->expr_hi - 1, b->expr_lo, depth + 1);
    if (b->unwrap) t = unwrap_type(c, t, b->unwrap);
    if (b->iter) t = element_type(c, t);  // `for x in v` / `v.iter()`: the element of v
    return t;
}

static StrView self_type(const Ctx *c, size_t t) {
    const RustIndexedItem *fn = enclosing_fn(c, t);
    if (fn && fn->owner.len) return sv_of(&fn->owner);
    const int line = doc_line_of(c->doc, tok(c, t)->span.lo);  // in an impl block outside a fn
    const RustIndexedItem *best = NULL;
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t i = 0; i < items->len; i++) {
        const RustIndexedItem *it = &items->items[i];
        if (it->kind == RUST_INDEX_Impl && it->start_line <= line && line <= it->end_line) best = it;
    }
    return best ? sv_of(&best->name) : L("");
}

// The path segments ending at identifier token j (`a::b::c` -> {a, b, c}); generic args skipped.
static SVList path_before(const Ctx *c, size_t j, size_t lo) {
    SVList rev = {0};
    arena_push(c->a, &rev, sym(c, j));
    size_t k = j;
    while (k >= lo + 2 && is(c, k - 1, RUST_TOK_PathSep)) {
        size_t p = k - 2;
        if (is(c, p, RUST_TOK_Gt) || is(c, p, RUST_TOK_Shr)) {  // Vec::<T>::new
            int d = 0;
            for (;; p--) {
                if (is(c, p, RUST_TOK_Gt)) {
                    d++;
                } else if (is(c, p, RUST_TOK_Shr)) {
                    d += 2;
                } else if (is(c, p, RUST_TOK_Lt)) {
                    d--;
                }
                if (d <= 0 || p <= lo) break;
            }
            if (p >= lo + 2 && is(c, p - 1, RUST_TOK_PathSep)) {
                p -= 2;
            } else {
                break;
            }
        }
        if (!is_ident(c, p)) break;
        arena_push(c->a, &rev, sym(c, p));
        k = p;
    }
    SVList segs = {0};
    for (size_t i = rev.len; i-- > 0;) arena_push(c->a, &segs, rev.items[i]);
    return segs;
}

static StrView type_of_parenthesized(const Ctx *c, size_t open, size_t close, int depth) {
    if (close <= open + 1) return L("()");
    for (size_t k = open + 1; k < close; k++) {  // a tuple when there is a top-level comma
        if (is(c, k, RUST_TOK_OpenParen) || is(c, k, RUST_TOK_OpenBracket) || is(c, k, RUST_TOK_OpenBrace)) {
            k = partner(c, k);
            continue;
        }
        if (is(c, k, RUST_TOK_Comma)) return L("");
    }
    return type_ending_at(c, close - 1, open + 1, depth + 1);
}

static StrView first_elem_type(const Ctx *c, size_t open, size_t close, int depth) {
    size_t e = open + 1;
    while (e < close && !is(c, e, RUST_TOK_Comma) && !is(c, e, RUST_TOK_Semi)) {
        if (is(c, e, RUST_TOK_OpenParen) || is(c, e, RUST_TOK_OpenBracket) || is(c, e, RUST_TOK_OpenBrace))
            e = partner(c, e);
        e++;
    }
    if (e <= open + 1) return L("");
    return type_ending_at(c, e - 1, open + 1, depth + 1);
}

static StrView vec_of(const Ctx *c, StrView elem) { return CAT(c->a, L("Vec<"), elem.len == 0 ? L("_") : elem, L(">")); }

static StrView macro_type(const Ctx *c, StrView name, size_t open, size_t close, int depth) {
    if (eq(name, "format")) return L("String");
    if (eq(name, "vec")) return vec_of(c, first_elem_type(c, open, close, depth));
    if (eq(name, "matches") || eq(name, "cfg")) return L("bool");
    if (eq(name, "line") || eq(name, "column")) return L("u32");
    if (eq(name, "file") || eq(name, "stringify") || eq(name, "concat") || eq(name, "env") || eq(name, "include_str"))
        return L("&str");
    return L("");
}

static StrView method_type(const Ctx *c, StrView recv, StrView name) {
    if (recv.len == 0) return L("");
    MemberList ms = members(c, recv, name);
    for (size_t i = 0; i < ms.len; i++) {
        const Member *m = &ms.items[i];
        if (m->ref.item && !is_fn_kind(m->ref.item->kind)) continue;
        if (m->vocab && m->vocab->kind != RUST_VOCAB_METHOD && m->vocab->kind != RUST_VOCAB_ASSOC_FN) continue;
        const StrView t = member_type(c, m);
        if (t.len) return t;
    }
    if (eq(name, "clone") || eq(name, "to_owned") || eq(name, "as_ref") || eq(name, "borrow")) return norm_type(recv);
    if (eq(name, "to_string")) return L("String");
    return L("");
}

static StrView path_call_type(const Ctx *c, const SVList *segs, size_t close) {
    if (segs->len < 2) return L("");
    const StrView fn = segs->items[segs->len - 1];
    StrView owner = segs->items[segs->len - 2];
    if (eq(owner, "Self")) owner = self_type(c, close);
    MemberList ms = members(c, owner, fn);
    for (size_t i = 0; i < ms.len; i++) {
        const Member *m = &ms.items[i];
        if (m->ref.item && m->ref.item->kind == RUST_INDEX_Variant) return owner;
        if (m->vocab && m->vocab->kind == RUST_VOCAB_VARIANT) return owner;
        const StrView t = member_type(c, m);
        if (t.len) return t;
    }
    const RustIndexedItem *ti = type_item(c, owner);
    if (ti && ti->kind == RUST_INDEX_Enum) return owner;  // a tuple variant
    RefList refs = free_by_name(c, fn);
    for (size_t i = 0; i < refs.len; i++)  // a module path: a free fn
        if (is_fn_kind(refs.items[i].item->kind))
            return refs.items[i].item->type.len == 0 ? L("()") : sv_of(&refs.items[i].item->type);
    const RustVocabEntry *e = rust_vocab_find(join_path(c->a, segs, 0, segs->len));  // std::fs::read_to_string
    if (!e) {
        const StrView base = vocab_path(c, segs->items[0]);
        if (base.len) e = rust_vocab_find(CAT(c->a, base, L("::"), join_path(c->a, segs, 1, segs->len)));
    }
    if (e && (e->kind == RUST_VOCAB_FN || e->kind == RUST_VOCAB_ASSOC_FN)) {
        const StrView t = signature_return(CS(e->signature));
        Subst m = {0};
        subst_set(c->a, &m, L("Self"), owner);
        return subst(c->a, t.len == 0 ? L("()") : t, &m);
    }
    return L("");
}

static StrView bare_call_type(const Ctx *c, StrView name, size_t open, size_t close, int depth) {
    if (eq(name, "Some")) {
        const StrView inner = type_of_parenthesized(c, open, close, depth);
        return CAT(c->a, L("Option<"), inner.len == 0 ? L("_") : inner, L(">"));
    }
    if (eq(name, "Ok")) {
        const StrView inner = type_of_parenthesized(c, open, close, depth);
        return CAT(c->a, L("Result<"), inner.len == 0 ? L("_") : inner, L(", _>"));
    }
    if (eq(name, "Err")) return L("Result<_, _>");
    RefList refs = free_by_name(c, name);
    for (size_t i = 0; i < refs.len; i++) {
        const RustIndexedItem *it = refs.items[i].item;
        if (is_fn_kind(it->kind)) return it->type.len == 0 ? L("()") : sv_of(&it->type);
        if (it->kind == RUST_INDEX_Struct) return sv_of(&it->name);  // a tuple struct
    }
    const Str *u = doc_use(c, name);  // a use-imported std fn
    if (u) {
        const RustVocabEntry *e = rust_vocab_find(sv_of(u));
        if (e && e->kind == RUST_VOCAB_FN) return signature_return(CS(e->signature));
    }
    if (upper_first(name)) return name;
    return L("");
}

// The type of the expression ending at token `i` (tokens before `lo` are not part of it).
static StrView type_ending_at(const Ctx *c, size_t i, size_t lo, int depth) {
    if (depth > 24 || i >= c->doc->ntok || i < lo) return L("");
    const Token *t = tok(c, i);
    switch (t->kind) {
    case RUST_TOK_Question: return i > lo ? unwrap_type(c, type_ending_at(c, i - 1, lo, depth + 1), 1) : L("");
    case RUST_TOK_CloseParen: {
        const size_t open = partner(c, i);
        if (open == i || open < lo) return L("");
        if (open == lo || open == 0) return type_of_parenthesized(c, open, i, depth);
        size_t j = open - 1;
        StrView turbofish = L("");
        if (is(c, j, RUST_TOK_Gt) || is(c, j, RUST_TOK_Shr)) {  // name::<T>(...)
            int d = 0;
            size_t k = j;
            for (;; k--) {
                if (is(c, k, RUST_TOK_Gt)) {
                    d++;
                } else if (is(c, k, RUST_TOK_Shr)) {
                    d += 2;
                } else if (is(c, k, RUST_TOK_Lt)) {
                    d--;
                } else if (is(c, k, RUST_TOK_Shl)) {
                    d -= 2;
                }
                if (d <= 0 || k == lo) break;
            }
            if (k >= lo + 2 && is(c, k - 1, RUST_TOK_PathSep)) {
                turbofish = text_of(c, k + 1, j);
                j = k - 2;
            } else {
                return L("");
            }
        }
        if (is(c, j, RUST_TOK_Bang) && j > lo && is_ident(c, j - 1)) return macro_type(c, sym(c, j - 1), open, i, depth);
        if (!is_ident(c, j)) return type_of_parenthesized(c, open, i, depth);
        const StrView name = sym(c, j);
        if (j >= lo + 2 && is(c, j - 1, RUST_TOK_Dot)) {
            if (turbofish.len && (eq(name, "collect") || eq(name, "parse") || eq(name, "into") || eq(name, "sum") ||
                                  eq(name, "product")))
                return eq(name, "parse") ? CAT(c->a, L("Result<"), turbofish, L(", _>")) : turbofish;
            return method_type(c, type_ending_at(c, j - 2, lo, depth + 1), name);
        }
        if (j >= lo + 2 && is(c, j - 1, RUST_TOK_PathSep)) {
            const SVList segs = path_before(c, j, lo);
            return path_call_type(c, &segs, i);
        }
        if (is_kw(c, j, RUST_KW_SelfUpper)) return self_type(c, j);
        if (!is_name(c, j)) return L("");
        return bare_call_type(c, name, open, i, depth);
    }
    case RUST_TOK_CloseBracket: {
        const size_t open = partner(c, i);
        if (open >= lo + 2 && is(c, open - 1, RUST_TOK_Bang) && is_ident(c, open - 2) && eq(sym(c, open - 2), "vec"))
            return vec_of(c, first_elem_type(c, open, i, depth));
        if (open > lo && open > 0) {  // indexing
            const StrView base = resolve_alias(c, type_ending_at(c, open - 1, lo, depth + 1), 0);
            if (base.len) {
                const StrView head = type_head(base);
                if (eq(head, "HashMap") || eq(head, "BTreeMap")) {
                    const SVList a = type_args(c->a, base);
                    return a.len >= 2 ? a.items[1] : L("");
                }
                if (eq(head, "String") || eq(head, "str")) return L("str");
                return element_type(c, base);
            }
            return L("");
        }
        if (open >= lo) {
            const StrView elem = first_elem_type(c, open, i, depth);
            return elem.len == 0 ? L("") : CAT(c->a, L("["), elem, L("]"));
        }
        return L("");
    }
    case RUST_TOK_CloseBrace: {  // a struct literal
        const size_t open = partner(c, i);
        if (open > lo && is_ident(c, open - 1)) {
            const StrView n = sym(c, open - 1);
            if (eq(n, "Self")) return self_type(c, open - 1);
            if (upper_first(n)) return n;
        }
        return L("");
    }
    case RUST_TOK_Literal: {
        switch (t->lit) {
        case RUST_LIT_Str:
        case RUST_LIT_StrRaw: return L("&str");
        case RUST_LIT_Integer: return t->suffix.len == 0 ? L("i32") : t->suffix;
        case RUST_LIT_Float: return t->suffix.len == 0 ? L("f64") : t->suffix;
        case RUST_LIT_Char: return L("char");
        case RUST_LIT_Bool: return L("bool");
        case RUST_LIT_Byte: return L("u8");
        case RUST_LIT_ByteStr:
        case RUST_LIT_ByteStrRaw: return L("&[u8]");
        default: return L("");
        }
    }
    case RUST_TOK_Ident: {
        if (t->kw == RUST_KW_True || t->kw == RUST_KW_False) return L("bool");
        if (i > lo && is_kw(c, i - 1, RUST_KW_As)) return sym(c, i);
        if (i >= lo + 2 && is(c, i - 1, RUST_TOK_Dot)) {  // field access
            if (t->kw == RUST_KW_Await) return L("");
            const StrView recv = type_ending_at(c, i - 2, lo, depth + 1);
            if (recv.len == 0) return L("");
            MemberList ms = members(c, recv, sym(c, i));
            for (size_t k = 0; k < ms.len; k++) {
                const Member *m = &ms.items[k];
                if (m->ref.item && m->ref.item->kind == RUST_INDEX_Field) return member_type(c, m);
                if (m->vocab && m->vocab->kind == RUST_VOCAB_FIELD) return member_type(c, m);
            }
            return L("");
        }
        if (i >= lo + 2 && is(c, i - 1, RUST_TOK_PathSep)) {  // Type::CONST, Enum::Variant
            const SVList segs = path_before(c, i, lo);
            if (segs.len >= 2) {
                StrView owner = segs.items[segs.len - 2];
                if (eq(owner, "Self")) owner = self_type(c, i);
                MemberList ms = members(c, owner, segs.items[segs.len - 1]);
                for (size_t k = 0; k < ms.len; k++) {
                    const StrView mt = member_type(c, &ms.items[k]);
                    if (mt.len) return mt;
                }
                const RustIndexedItem *ti = type_item(c, owner);
                if (ti && ti->kind == RUST_INDEX_Enum) return owner;
            }
            return L("");
        }
        if (t->kw == RUST_KW_SelfLower) return self_type(c, i);
        if (!is_name(c, i)) return L("");
        const BindingList locals = locals_at(c, i, NULL);
        const Binding *b = find_local(&locals, sym(c, i), i);
        if (b) return binding_type(c, b, depth);
        RefList refs = free_by_name(c, sym(c, i));
        for (size_t k = 0; k < refs.len; k++) {
            const RustIndexedItem *it = refs.items[k].item;
            if (it->kind == RUST_INDEX_Const || it->kind == RUST_INDEX_Static) return sv_of(&it->type);
            if (it->kind == RUST_INDEX_Struct) return sv_of(&it->name);  // a unit struct
        }
        return L("");
    }
    default: return L("");
    }
}

// The first token of the expression holding token i (bounds the backwards scans).
static size_t statement_start(const Ctx *c, size_t i) {
    size_t k = i;
    while (k > 0) {
        const Token *t = tok(c, k - 1);
        if (t->kind == RUST_TOK_Semi || t->kind == RUST_TOK_OpenBrace || t->kind == RUST_TOK_CloseBrace) break;
        if (t->kind == RUST_TOK_CloseParen || t->kind == RUST_TOK_CloseBracket) {
            const size_t p = partner(c, k - 1);
            if (p < k - 1) {
                k = p;
                continue;
            }
        }
        if (t->kind == RUST_TOK_OpenParen || t->kind == RUST_TOK_OpenBracket || t->kind == RUST_TOK_Comma ||
            t->kind == RUST_TOK_Eq || t->kind == RUST_TOK_FatArrow)
            break;
        k--;
    }
    return k;
}

// -- Resolving the name under the cursor --
typedef struct {
    MemberList members;  // members of a type (or found by name)
    RefList items;       // free items
    EntryList vocab;     // std items, keywords, macros
    BindingList locals;
    int local;  // index into locals
    StrView local_type;
    bool guessed;  // members found by name only (the receiver's type unknown)
} Resolved;

static Resolved resolved_init(void) {
    Resolved r;
    memset(&r, 0, sizeof r);
    r.local = -1;
    return r;
}

static bool resolved_empty(const Resolved *r) {
    return r->members.len == 0 && r->items.len == 0 && r->vocab.len == 0 && r->local < 0;
}

static void members_by_name(const Ctx *c, StrView name, Resolved *r, size_t limit) {
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t i = 0; i < items->len; i++) {
        const RustIndexedItem *it = &items->items[i];
        if (it->owner.len && sv_eq(sv_of(&it->name), name) && it->kind != RUST_INDEX_AssocType &&
            r->members.len < limit) {
            Member m = {{it, ITEMS(c)}, NULL, sv_of(&it->owner), NULL};
            arena_push(c->a, &r->members, m);
        }
    }
    const RefList *f = table_get(&c->tables->member_by_name, name);
    if (f)
        for (size_t i = 0; i < f->len; i++) {
            const Ref ref = f->items[i];
            if (!shadowed(c, ref) && ref.item->kind != RUST_INDEX_AssocType && r->members.len < limit) {
                Member m = {ref, NULL, sv_of(&ref.item->owner), NULL};
                arena_push(c->a, &r->members, m);
            }
        }
    r->guessed = true;
}

// Lower is better: the document, items its globs/uses import, other public items, private ones.
static int rank(const Ctx *c, Ref r) {
    if (from_doc(c, r)) return 0;
    const StrList *globs = &ITEMS(c)->imports.globs;
    for (size_t i = 0; i < globs->len; i++) {
        const StrView g = sv_of(&globs->items[i]);
        if (sv_eq(sv_of(&r.item->module), g) || sv_eq(sv_of(&r.file->crate), g)) return 1;
    }
    const StrMap *uses = &ITEMS(c)->imports.aliases;
    for (size_t i = 0; i < strmap_len(uses); i++) {
        const StrView key = strmap_key_at(uses, i);
        const Str *value = strmap_value_at(uses, i);
        if (sv_eq(key, sv_of(&r.item->name)) && sv_eq(type_head(sv_of(value)), sv_of(&r.item->name))) return 1;
    }
    if (!r.item->is_pub) return 3;
    return 2;
}

static int cmp_rank(const void *a, const void *b, void *ctx) {
    const Ctx *c = ctx;
    return rank(c, *(const Ref *)a) - rank(c, *(const Ref *)b);
}

static void sort_by_rank(const Ctx *c, RefList *items) {
    sort_stable(items->items, items->len, sizeof(Ref), cmp_rank, (void *)c);
}

// A bare name: the document's items, the workspace's, then std (uses, prelude, primitives).
static void resolve_name(const Ctx *c, StrView name, Resolved *r) {
    RefList refs = free_by_name(c, name);
    for (size_t i = 0; i < refs.len; i++) arena_push(c->a, &r->items, refs.items[i]);
    sort_by_rank(c, &r->items);
    if (r->items.len > 6) r->items.len = 6;
    if (r->items.len) return;
    const StrView vp = vocab_path(c, name);
    if (vp.len) {
        RustEntries all = rust_vocab_find_all(vp);
        for (size_t i = 0; i < all.len; i++) arena_push(c->a, &r->vocab, all.items[i]);
        array_free(&all);
        if (r->vocab.len) return;
    }
    RustPrelude prelude = rust_vocab_prelude_find(name, 2021);
    for (size_t i = 0; i < prelude.len; i++) {
        const RustVocabEntry *e = rust_vocab_find(CS(prelude.items[i]->path));
        if (e) {
            arena_push(c->a, &r->vocab, e);
            break;
        }
    }
    array_free(&prelude);
}

static void resolve_path(const Ctx *c, const SVList *segs, size_t t, Resolved *r) {
    if (segs->len == 0) return;
    const StrView last = segs->items[segs->len - 1];
    if (segs->len < 2) {
        resolve_name(c, last, r);
        return;
    }
    StrView owner = segs->items[segs->len - 2];
    if (eq(owner, "Self")) owner = self_type(c, t);
    const bool owner_is_module = strmap_has(&c->tables->crates, owner) || is_module_name(owner);
    if (!owner_is_module) {  // a type's member
        r->members = members(c, owner, last);
        if (r->members.len) return;
    }
    const StrView want = join_path(c->a, segs, 0, segs->len - 1);  // a module's item
    RefList refs = free_by_name(c, last);
    for (size_t i = 0; i < refs.len; i++) {
        const Ref f = refs.items[i];
        const StrView mod = sv_of(&f.item->module);
        const bool suffix = sv_ends_with(mod, want);
        if (suffix || is_module_name(segs->items[0]) || sv_eq(sv_of(&f.file->crate), segs->items[0]))
            arena_push(c->a, &r->items, f);
    }
    if (r->items.len) return;
    RustEntries v = rust_vocab_find_all(join_path(c->a, segs, 0, segs->len));  // std
    if (v.len == 0) {
        array_free(&v);
        const StrView base = vocab_path(c, segs->items[0]);
        if (base.len) v = rust_vocab_find_all(CAT(c->a, base, L("::"), join_path(c->a, segs, 1, segs->len)));
    }
    for (size_t i = 0; i < v.len; i++) arena_push(c->a, &r->vocab, v.items[i]);
    array_free(&v);
}

static Resolved resolve_at(const Ctx *c, size_t i) {
    Resolved r = resolved_init();
    if (!is_ident(c, i)) return r;
    const Token *t = tok(c, i);
    const StrView name = sym(c, i);
    if (!is_name(c, i) && t->kw != RUST_KW_SelfLower && t->kw != RUST_KW_SelfUpper && t->kw != RUST_KW_Crate &&
        t->kw != RUST_KW_Super) {
        const RustVocabEntry *k = rust_vocab_keyword(name);
        if (k) arena_push(c->a, &r.vocab, k);
        return r;
    }
    if (is(c, i + 1, RUST_TOK_Bang) && !(i > 0 && is(c, i - 1, RUST_TOK_Dot))) {  // a macro call
        RefList refs = free_by_name(c, name);
        for (size_t k = 0; k < refs.len; k++)
            if (refs.items[k].item->kind == RUST_INDEX_Macro) arena_push(c->a, &r.items, refs.items[k]);
        if (r.items.len == 0) {
            const RustVocabEntry *m = rust_vocab_macro(name);
            if (m) arena_push(c->a, &r.vocab, m);
        }
        return r;
    }
    if (i >= 2 && is(c, i - 1, RUST_TOK_Dot)) {
        const StrView recv = type_ending_at(c, i - 2, statement_start(c, i - 1), 0);
        if (recv.len) r.members = members(c, recv, name);
        if (r.members.len == 0) members_by_name(c, name, &r, 8);
        return r;
    }
    if (i >= 2 && is(c, i - 1, RUST_TOK_PathSep)) {
        const SVList segs = path_before(c, i, 0);
        resolve_path(c, &segs, i, &r);
        return r;
    }
    // A declaration's own name.
    const int line = doc_line_of(c->doc, t->span.lo), col = doc_col_of(c->doc, t->span.lo);
    const RustIndexedItems *items = &ITEMS(c)->items;
    for (size_t k = 0; k < items->len; k++) {
        const RustIndexedItem *it = &items->items[k];
        if (it->line == line && it->col == col && it->kind != RUST_INDEX_Impl) {
            if (it->owner.len == 0) {
                Ref ref = {it, ITEMS(c)};
                arena_push(c->a, &r.items, ref);
            } else {
                Member m = {{it, ITEMS(c)}, NULL, sv_of(&it->owner), NULL};
                arena_push(c->a, &r.members, m);
            }
            return r;
        }
    }
    if (t->kw == RUST_KW_SelfUpper) {
        const StrView st = self_type(c, i);
        RefList refs = free_by_name(c, st);
        for (size_t k = 0; k < refs.len; k++)
            if (is_type_kind(refs.items[k].item->kind)) arena_push(c->a, &r.items, refs.items[k]);
        return r;
    }
    r.locals = locals_at(c, i + 1, NULL);
    const Binding *b = find_local(&r.locals, name, i + 1);
    if (b) {
        r.local = (int)(b - r.locals.items);
        r.local_type = binding_type(c, b, 0);
        return r;
    }
    if (t->kw == RUST_KW_SelfLower || t->kw == RUST_KW_Crate || t->kw == RUST_KW_Super) return r;
    resolve_name(c, name, &r);
    return r;
}

// -- Rendering --
static StrView hover_ref(const Ctx *c, Ref r) {
    const RustIndexedItem *it = r.item;
    Str out = STR_INIT;
    str_append_cstr(&out, "```rust\n");
    // Context: module, owner, (impl Trait).
    Str ctx = STR_INIT;
    str_append(&ctx, sv_of(&it->module));
    if (it->owner.len) {
        if (ctx.len) str_append_cstr(&ctx, "::");
        str_append(&ctx, sv_of(&it->owner));
    }
    if (it->trait.len && !sv_eq(sv_of(&it->trait), sv_of(&it->owner))) {
        str_append_cstr(&ctx, " (impl ");
        str_append(&ctx, sv_of(&it->trait));
        str_append_cstr(&ctx, ")");
    }
    if (ctx.len) {
        str_append(&out, str_view(&ctx));
        str_push(&out, '\n');
    }
    str_free(&ctx);
    str_append(&out, sv_of(&it->signature));
    str_append_cstr(&out, "\n```");
    if (it->doc.len) {
        str_append_cstr(&out, "\n\n");
        str_append(&out, sv_of(&it->doc));
    }
    return take_str(c->a, &out);
}

static StrView hover_member(const Ctx *c, const Member *m) {
    if (m->ref.item) return hover_ref(c, m->ref);
    if (!m->vocab) return L("");
    StrView out = CAT(c->a, L("```rust\n"), CS(m->vocab->path), L("\n"), CS(m->vocab->signature), L("\n```"));
    if (m->vocab->doc[0]) out = CAT(c->a, out, L("\n\n"), CS(m->vocab->doc));
    return out;
}

static StrView hover_entry(const Ctx *c, const RustVocabEntry *e) {
    StrView out = L("```rust\n");
    if (e->kind != RUST_VOCAB_KEYWORD) out = CAT(c->a, out, CS(e->path), L("\n"));
    out = CAT(c->a, out, CS(e->signature), L("\n```"));
    if (e->doc[0]) out = CAT(c->a, out, L("\n\n"), CS(e->doc));
    return out;
}

static RustLspKind completion_kind_item(unsigned k) {
    switch (k) {
    case RUST_INDEX_Module: return RUST_LSP_KIND_MODULE;
    case RUST_INDEX_Struct:
    case RUST_INDEX_Union: return RUST_LSP_KIND_STRUCT;
    case RUST_INDEX_Enum: return RUST_LSP_KIND_ENUM;
    case RUST_INDEX_Trait: return RUST_LSP_KIND_INTERFACE;
    case RUST_INDEX_Fn:
    case RUST_INDEX_AssocFn:
    case RUST_INDEX_Macro: return RUST_LSP_KIND_FUNCTION;
    case RUST_INDEX_Method: return RUST_LSP_KIND_METHOD;
    case RUST_INDEX_Const:
    case RUST_INDEX_Static:
    case RUST_INDEX_AssocConst: return RUST_LSP_KIND_CONSTANT;
    case RUST_INDEX_TypeAlias:
    case RUST_INDEX_AssocType: return RUST_LSP_KIND_TYPE_PARAMETER;
    case RUST_INDEX_Field: return RUST_LSP_KIND_FIELD;
    case RUST_INDEX_Variant: return RUST_LSP_KIND_ENUM_MEMBER;
    case RUST_INDEX_Impl: return RUST_LSP_KIND_CLASS;
    default: return RUST_LSP_KIND_TEXT;
    }
}

static RustLspKind completion_kind_vocab(RustVocabKind k) {
    switch (k) {
    case RUST_VOCAB_MODULE: return RUST_LSP_KIND_MODULE;
    case RUST_VOCAB_STRUCT:
    case RUST_VOCAB_UNION:
    case RUST_VOCAB_PRIMITIVE: return RUST_LSP_KIND_STRUCT;
    case RUST_VOCAB_ENUM: return RUST_LSP_KIND_ENUM;
    case RUST_VOCAB_VARIANT: return RUST_LSP_KIND_ENUM_MEMBER;
    case RUST_VOCAB_TRAIT: return RUST_LSP_KIND_INTERFACE;
    case RUST_VOCAB_FN:
    case RUST_VOCAB_ASSOC_FN:
    case RUST_VOCAB_MACRO: return RUST_LSP_KIND_FUNCTION;
    case RUST_VOCAB_METHOD: return RUST_LSP_KIND_METHOD;
    case RUST_VOCAB_ASSOC_CONST:
    case RUST_VOCAB_CONST:
    case RUST_VOCAB_STATIC: return RUST_LSP_KIND_CONSTANT;
    case RUST_VOCAB_KEYWORD: return RUST_LSP_KIND_KEYWORD;
    case RUST_VOCAB_FIELD: return RUST_LSP_KIND_FIELD;
    default: return RUST_LSP_KIND_TEXT;
    }
}

static RustLspSymbolKind symbol_kind(unsigned k) {
    switch (k) {
    case RUST_INDEX_Module: return RUST_LSP_SYMBOL_MODULE;
    case RUST_INDEX_Struct:
    case RUST_INDEX_Union: return RUST_LSP_SYMBOL_STRUCT;
    case RUST_INDEX_Enum: return RUST_LSP_SYMBOL_ENUM;
    case RUST_INDEX_Trait: return RUST_LSP_SYMBOL_INTERFACE;
    case RUST_INDEX_Impl: return RUST_LSP_SYMBOL_OBJECT;
    case RUST_INDEX_Fn:
    case RUST_INDEX_AssocFn:
    case RUST_INDEX_Macro: return RUST_LSP_SYMBOL_FUNCTION;
    case RUST_INDEX_Method: return RUST_LSP_SYMBOL_METHOD;
    case RUST_INDEX_Const:
    case RUST_INDEX_Static:
    case RUST_INDEX_AssocConst: return RUST_LSP_SYMBOL_CONSTANT;
    case RUST_INDEX_TypeAlias:
    case RUST_INDEX_AssocType: return RUST_LSP_SYMBOL_TYPE_PARAMETER;
    case RUST_INDEX_Field: return RUST_LSP_SYMBOL_FIELD;
    case RUST_INDEX_Variant: return RUST_LSP_SYMBOL_ENUM_MEMBER;
    default: return RUST_LSP_SYMBOL_VARIABLE;
    }
}

// The identifier token under (or ending at) the cursor, or doc->ntok.
static size_t ident_at(const RustLspDocument *doc, int line, int col) {
    const uint32_t off = doc_offset(doc, line, col);
    size_t lo = 0, hi = doc->ntok;  // upper_bound: the first token with span.lo > off
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (off < doc->lex.tokens.items[mid].span.lo) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    if (lo == 0) return doc->ntok;
    const size_t i = lo - 1;
    if (doc_tok(doc, i)->kind == RUST_TOK_Ident && off <= doc_tok(doc, i)->span.hi) return i;
    return doc->ntok;
}

static StrView impl_label(Arena *a, const RustIndexedItem *it) {
    if (it->trait.len) return CAT(a, L("impl "), sv_of(&it->trait), L(" for "), sv_of(&it->name));
    return CAT(a, L("impl "), sv_of(&it->name));
}

static int cmp_views(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(*(const StrView *)a, *(const StrView *)b);
}

// Sorted, duplicates dropped (a std::set's iteration).
static void sort_unique(SVList *list) {
    sort_stable(list->items, list->len, sizeof(StrView), cmp_views, NULL);
    size_t n = 0;
    for (size_t i = 0; i < list->len; i++)
        if (n == 0 || !sv_eq(list->items[n - 1], list->items[i])) list->items[n++] = list->items[i];
    list->len = n;
}

static SVList words(Arena *a, const RustLspDocument *doc, StrView prefix, int line, int start) {
    SVList out = {0};
    for (size_t li = 0; li < doc->lines.len; li++) {
        const StrView l = sv_of(&doc->lines.items[li]);
        for (size_t i = 0; i < l.len;) {
            if (!is_word_char(l.ptr[i]) || isdigit((unsigned char)l.ptr[i])) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < l.len && is_word_char(l.ptr[j])) j++;
            const bool at_cursor = li == (size_t)line && (int)i == start;
            if (!at_cursor && sv_starts_with(sv_tail(l, i), prefix)) arena_push(a, &out, sv_sub(l, i, j - i));
            i = j;
        }
    }
    sort_unique(&out);
    return out;
}

static StrList split_lines_text(StrView text) {
    StrList lines = STRLIST_INIT;
    Str cur = STR_INIT;
    for (size_t i = 0; i < text.len; i++) {
        const char ch = text.ptr[i];
        if (ch == '\n') {
            if (cur.len && cur.ptr[cur.len - 1] == '\r') str_truncate(&cur, cur.len - 1);
            strlist_push(&lines, str_view(&cur));
            str_clear(&cur);
        } else {
            str_push(&cur, ch);
        }
    }
    if (cur.len && cur.ptr[cur.len - 1] == '\r') str_truncate(&cur, cur.len - 1);
    strlist_push(&lines, str_view(&cur));
    str_free(&cur);
    return lines;
}

// --- Analysis ----------------------------------------------------------------------------------------

RustLspDocument *rust_lsp_analyze(const StrList *lines, StrView path) {
    RustLspDocument *doc = calloc(1, sizeof *doc);
    if (!doc) abort();
    arena_init(&doc->arena);
    if (!lines || lines->len == 0) {
        strlist_push(&doc->lines, L(""));
    } else {
        for (size_t i = 0; i < lines->len; i++) strlist_push(&doc->lines, str_view(&lines->items[i]));
    }
    if (path.len) doc->path = rust_lsp_canonical(path);
    for (size_t i = 0; i < doc->lines.len; i++) {
        array_push(&doc->line_starts, (uint32_t)doc->text.len);
        str_append(&doc->text, str_view(&doc->lines.items[i]));
        if (i + 1 < doc->lines.len) str_push(&doc->text, '\n');
    }
    LexOptions lo = INIT_LexOptions;
    doc->lex = rust_lex(&doc->arena, str_view(&doc->text), lo);
    doc->ntok = doc->lex.tokens.len == 0 ? 0 : doc->lex.tokens.len - 1;
    Str crate = STR_INIT, module = STR_INIT;
    if (doc->path.len) rust_lsp_crate_and_module(str_view(&doc->path), &crate, &module);
    rust_lsp_extract_file(str_view(&doc->text), str_view(&doc->path), str_view(&crate), str_view(&module),
                          &doc->items);
    str_free(&crate);
    str_free(&module);
    // Diagnostics: the parser's (rustc's messages) -- the first, and those rustc would also report.
    ParseOptions po = INIT_ParseOptions;
    ParseResult *parsed = rust_parse_file(str_view(&doc->text), po);
    for (size_t i = 0; i < parsed->diagnostics.len; i++) {
        const Diagnostic *d = &parsed->diagnostics.items[i];
        if (d->after_fatal && doc->diagnostics.len) continue;
        RustLspDiagnostic out;
        memset(&out, 0, sizeof out);
        out.range.line = doc_line_of(doc, d->span.lo);
        out.range.col = doc_col_of(doc, d->span.lo);
        out.range.end_line = doc_line_of(doc, d->span.hi);
        out.range.end_col = doc_col_of(doc, d->span.hi);
        out.severity = RUST_LSP_SEVERITY_ERROR;
        out.code = L("syntax-error");
        out.message = acopy(&doc->arena, d->message);
        array_push(&doc->diagnostics, out);
        if (doc->diagnostics.len >= 20) break;
    }
    rust_parse_free(parsed);
    return doc;
}

void rust_lsp_document_free(RustLspDocument *doc) {
    if (!doc) return;
    rust_index_file_free(&doc->items);
    array_free(&doc->diagnostics);
    arena_free(&doc->arena);
    array_free(&doc->line_starts);
    str_free(&doc->path);
    str_free(&doc->text);
    strlist_free(&doc->lines);
    free(doc);
}

const StrList *rust_lsp_document_lines(const RustLspDocument *doc) { return &doc->lines; }

void rust_lsp_set_workspace(const StrView *roots, size_t count) { rust_lsp_index_set_workspace(roots, count); }
void rust_lsp_ensure_indexed(StrView file) { rust_lsp_index_ensure_for(file); }
void rust_lsp_index_file(StrView path) { rust_lsp_index_add_file(path); }
size_t rust_lsp_index_size(void) { return index_tables()->count; }
Str rust_lsp_cargo_command(StrView file, StrView verb) { return rust_lsp_index_cargo_command(file, verb); }

const RustLspDiagnostic *rust_lsp_diagnostics(const RustLspDocument *doc, size_t *count) {
    *count = doc->diagnostics.len;
    return doc->diagnostics.items;
}

void rust_lsp_format_diagnostic(Str *out, StrView path, const RustLspDiagnostic *d) {
    const char *sev = d->severity == RUST_LSP_SEVERITY_ERROR         ? "error"
                      : d->severity == RUST_LSP_SEVERITY_WARNING     ? "warning"
                      : d->severity == RUST_LSP_SEVERITY_INFORMATION ? "info"
                                                                     : "hint";
    str_append(out, path);
    str_appendf(out, ":%d:%d: %s: ", d->range.line + 1, d->range.col + 1, sev);
    str_append(out, d->message);
    str_append_cstr(out, " [");
    str_append(out, d->code);
    str_append_cstr(out, "]");
}

bool rust_lsp_diagnostic_fails(const RustLspDiagnostic *d) {
    return d->severity == RUST_LSP_SEVERITY_ERROR || d->severity == RUST_LSP_SEVERITY_WARNING;
}

// --- Completion ------------------------------------------------------------------------------------------

typedef struct {
    const Ctx *c;
    const RustLspDocument *doc;
    RustLspCompletionItems out;
    StrMap seen;
    StrView prefix;
    int start, col;
} Completion;

static void complete_add(Completion *k, StrView label, RustLspKind kind, StrView detail, StrView docs) {
    if (label.len == 0 || !starts_with_i(label, k->prefix) || k->out.len >= 800) return;
    if (!set_insert(&k->seen, label)) return;
    RustLspCompletionItem it;
    it.label = label;
    it.insert_text = label;
    it.kind = kind;
    it.detail = detail;
    it.documentation = docs;
    it.replace_start = k->start;
    it.replace_end = k->col;
    arena_push(k->c->a, &k->out, it);
}

// `after_dot`: methods and fields; else (after `Type::`) the associated items, fields excluded.
// Private items of another crate are left out.
static void complete_add_member(Completion *k, const Member *m, bool after_dot) {
    if (m->ref.item) {
        const RustIndexedItem *it = m->ref.item;
        if (after_dot && it->kind != RUST_INDEX_Method && it->kind != RUST_INDEX_Field) return;
        if (!after_dot && it->kind == RUST_INDEX_Field) return;
        if (!it->is_pub && !from_doc(k->c, m->ref) && !sv_eq(sv_of(&m->ref.file->crate), sv_of(&k->doc->items.crate)))
            return;
        complete_add(k, sv_of(&it->name), completion_kind_item(it->kind), sv_of(&it->signature), sv_of(&it->doc));
    } else if (m->vocab) {
        const RustVocabEntry *e = m->vocab;
        if (after_dot && e->kind != RUST_VOCAB_METHOD && e->kind != RUST_VOCAB_FIELD) return;
        if (e->deprecated) return;
        complete_add(k, CS(e->name), completion_kind_vocab(e->kind), CS(e->signature), CS(e->doc));
    }
}

static void complete_members_two_passes(Completion *k, const MemberList *ms, bool after_dot) {
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < ms->len; i++) {
            const Member *m = &ms->items[i];
            const bool via_trait = m->ref.item ? m->ref.item->trait.len != 0 : false;
            if (via_trait == (pass == 1)) complete_add_member(k, m, after_dot);
        }
}

static void completions_into(Completion *k, int line) {
    const Ctx *c = k->c;
    const RustLspDocument *doc = k->doc;
    const StrView cur = sv_of(&doc->lines.items[(size_t)line]);
    const int start = k->start;
    const char before = start > 0 ? cur.ptr[(size_t)(start - 1)] : '\0';
    const uint32_t word_off = doc_offset(doc, line, start);
    // After `.`: the receiver's methods and fields.
    if (before == '.' && !(start >= 2 && cur.ptr[(size_t)(start - 2)] == '.')) {
        const size_t dot = tok_at_offset(c, word_off - 1);
        if (dot < doc->ntok && doc_tok(doc, dot)->kind == RUST_TOK_Dot && dot > 0) {
            const StrView recv = type_ending_at(c, dot - 1, statement_start(c, dot), 0);
            if (recv.len) {
                const MemberList ms = members(c, recv, L(""));
                // The type's own methods and fields first, then its traits'.
                complete_members_two_passes(k, &ms, true);
                if (k->out.len) return;
            }
        }
        const SVList ws = words(c->a, doc, k->prefix, line, start);
        for (size_t i = 0; i < ws.len; i++) complete_add(k, ws.items[i], RUST_LSP_KIND_TEXT, L(""), L(""));
        return;
    }
    // After `::`: a type's associated items, a module's items.
    if (before == ':' && start >= 2 && cur.ptr[(size_t)(start - 2)] == ':') {
        const size_t sep = tok_at_offset(c, word_off - 2);
        if (sep < doc->ntok && doc_tok(doc, sep)->kind == RUST_TOK_PathSep && sep > 0 && is_ident(c, sep - 1)) {
            const SVList segs = path_before(c, sep - 1, 0);
            StrView owner = segs.items[segs.len - 1];
            if (eq(owner, "Self")) owner = self_type(c, sep);
            if (!strmap_has(&c->tables->crates, owner) && !is_module_name(owner)) {
                const MemberList ms = members(c, owner, L(""));
                complete_members_two_passes(k, &ms, false);  // the type's own items first, then its traits'
            }
            if (k->out.len == 0) {  // a module path: the workspace's items in it, else std's
                StrView want = join_path(c->a, &segs, 0, segs.len);
                const StrView s0 = segs.items[0];
                if (is_module_name(s0) && !eq(s0, "std") && !eq(s0, "core") && !eq(s0, "alloc"))
                    want = segs.len > 1 ? CAT(c->a, sv_of(&doc->items.crate), L("::"), join_path(c->a, &segs, 1, segs.len))
                                        : sv_of(&doc->items.crate);
                const RefList *f = table_get(&c->tables->by_module, want);
                if (f)
                    for (size_t i = 0; i < f->len; i++) {
                        const Ref r = f->items[i];
                        if ((r.item->is_pub || sv_eq(sv_of(&r.file->crate), sv_of(&doc->items.crate))) && !shadowed(c, r))
                            complete_add(k, sv_of(&r.item->name), completion_kind_item(r.item->kind),
                                         sv_of(&r.item->signature), sv_of(&r.item->doc));
                    }
                for (size_t i = 0; i < doc->items.items.len; i++) {
                    const RustIndexedItem *it = &doc->items.items.items[i];
                    if (it->owner.len == 0 && it->kind != RUST_INDEX_Impl && sv_eq(sv_of(&it->module), want))
                        complete_add(k, sv_of(&it->name), completion_kind_item(it->kind), sv_of(&it->signature),
                                     sv_of(&it->doc));
                }
                StrView vp = canonical_path(c, join_path(c->a, &segs, 0, segs.len));
                if (vp.len == 0) vp = join_path(c->a, &segs, 0, segs.len);
                RustModuleMembers mms = rust_vocab_module_members(vp);
                for (size_t i = 0; i < mms.len; i++)
                    if (!mms.items[i].entry->deprecated)
                        complete_add(k, mms.items[i].name, completion_kind_vocab(mms.items[i].entry->kind),
                                     CS(mms.items[i].entry->signature), CS(mms.items[i].entry->doc));
                array_free(&mms);
            }
            return;
        }
    }
    if (before == '\'') return;  // lifetimes
    // A bare name: locals, the document's items, imported items, the prelude, keywords, macros.
    const BindingList locals = locals_at(c, tok_at_offset(c, word_off), NULL);
    for (size_t i = locals.len; i-- > 0;)
        complete_add(k, locals.items[i].name, RUST_LSP_KIND_VARIABLE, locals.items[i].type, L(""));
    for (size_t i = 0; i < doc->items.items.len; i++) {
        const RustIndexedItem *it = &doc->items.items.items[i];
        if (it->owner.len == 0 && it->kind != RUST_INDEX_Impl)
            complete_add(k, sv_of(&it->name), completion_kind_item(it->kind), sv_of(&it->signature), sv_of(&it->doc));
    }
    const StrMap *uses = &doc->items.imports.aliases;
    const size_t nuses = strmap_len(uses);
    if (nuses) {
        size_t *order = strmap_sorted_order(uses);
        for (size_t oi = 0; oi < nuses; oi++) {
            const StrView key = strmap_key_at(uses, order[oi]);
            const StrView value = sv_of((const Str *)strmap_value_at(uses, order[oi]));
            const RefList refs = free_by_name(c, type_head(value));
            if (refs.len) {
                const RustIndexedItem *it = refs.items[0].item;
                complete_add(k, key, completion_kind_item(it->kind), sv_of(&it->signature), sv_of(&it->doc));
            } else {
                const RustVocabEntry *e = rust_vocab_find(value);
                if (e) complete_add(k, key, completion_kind_vocab(e->kind), CS(e->signature), CS(e->doc));
            }
        }
        free(order);
    }
    if (k->prefix.len) {
        const StrList *globs = &doc->items.imports.globs;
        for (size_t gi = 0; gi < globs->len; gi++) {
            const StrView g = sv_of(&globs->items[gi]);
            const RefList *f = table_get(&c->tables->by_module, g);
            if (f)
                for (size_t i = 0; i < f->len; i++) {
                    const Ref r = f->items[i];
                    if (r.item->is_pub && !shadowed(c, r))
                        complete_add(k, sv_of(&r.item->name), completion_kind_item(r.item->kind),
                                     sv_of(&r.item->signature), sv_of(&r.item->doc));
                }
            const StrView vp = canonical_path(c, g);
            if (vp.len) {
                RustModuleMembers mms = rust_vocab_module_members(vp);
                for (size_t i = 0; i < mms.len; i++)
                    complete_add(k, mms.items[i].name, completion_kind_vocab(mms.items[i].entry->kind),
                                 CS(mms.items[i].entry->signature), CS(mms.items[i].entry->doc));
                array_free(&mms);
            }
        }
        RustPrelude prelude = rust_vocab_prelude_all(2021);
        for (size_t i = 0; i < prelude.len; i++) {
            const RustVocabPreludeName *p = prelude.items[i];
            if (p->kind == RUST_VOCAB_DERIVE) continue;
            const RustVocabEntry *e = rust_vocab_find(CS(p->path));
            complete_add(k, CS(p->name), completion_kind_vocab(p->kind), e ? CS(e->signature) : L(""),
                         e ? CS(e->doc) : L(""));
        }
        array_free(&prelude);
        RustEntries kws = rust_vocab_keywords();
        for (size_t i = 0; i < kws.len; i++) {
            const RustVocabEntry *e = kws.items[i];
            const StrView kw = CS(e->name);  // a keyword's word is its name (its path is "")
            const Kw kk = rust_lex_kw_lookup(kw.ptr, kw.len);
            if (kk != RUST_KW_None && rust_lex_kw_is_used_keyword(kk, RUST_EDITION_E2021))
                complete_add(k, kw, RUST_LSP_KIND_KEYWORD, L(""), CS(e->doc));
        }
        array_free(&kws);
        RustEntries macros = rust_vocab_macros();
        for (size_t i = 0; i < macros.len; i++) {
            const RustVocabEntry *e = macros.items[i];
            if (!e->in_prelude) continue;
            const StrView p = CS(e->path);
            const size_t colon = sv_rfind_char(p, ':');
            complete_add(k, colon == SV_NPOS ? p : sv_tail(p, colon + 1), RUST_LSP_KIND_FUNCTION, CS(e->signature),
                         CS(e->doc));
        }
        array_free(&macros);
    }
}

RustLspCompletionItems rust_lsp_completions(Arena *arena, const RustLspDocument *doc, int line, int col) {
    RustLspCompletionItems none = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return none;
    const StrView cur = sv_of(&doc->lines.items[(size_t)line]);
    if (col > (int)cur.len) col = (int)cur.len;
    if (col < 0) col = 0;
    int start = col;
    while (start > 0 && is_word_char(cur.ptr[(size_t)(start - 1)])) start--;
    const Ctx c = ctx_make(doc, arena);
    Completion k;
    memset(&k, 0, sizeof k);
    k.c = &c;
    k.doc = doc;
    k.prefix = sv_sub(cur, (size_t)start, (size_t)(col - start));
    k.start = start;
    k.col = col;
    strmap_init(&k.seen, sizeof(bool));
    completions_into(&k, line);
    strmap_free(&k.seen);
    return k.out;
}

// --- Hover / signature help --------------------------------------------------------------------------------

static StrView local_text(Arena *a, const Resolved *r, const char *tail) {
    const Binding *b = &r->locals.items[(size_t)r->local];
    if (r->local_type.len == 0) return CAT(a, L("```rust\nlet "), b->name, CS(tail));
    return CAT(a, L("```rust\nlet "), b->name, L(": "), r->local_type, CS(tail));
}

RustLspHoverInfo rust_lsp_hover(Arena *arena, const RustLspDocument *doc, int line, int col) {
    RustLspHoverInfo info;
    memset(&info, 0, sizeof info);
    const size_t i = ident_at(doc, line, col);
    if (i >= doc->ntok) return info;
    const Ctx c = ctx_make(doc, arena);
    const Resolved r = resolve_at(&c, i);
    StrView text = L("");
    if (r.local >= 0) {
        text = local_text(arena, &r, "\n```");
    } else if (r.members.len) {
        const size_t n = r.guessed ? (r.members.len < 4 ? r.members.len : 4) : 1;
        for (size_t k = 0; k < n; k++)
            text = CAT(arena, text, k ? L("\n\n---\n\n") : L(""), hover_member(&c, &r.members.items[k]));
    } else if (r.items.len) {
        text = hover_ref(&c, r.items.items[0]);
    } else if (r.vocab.len) {
        text = hover_entry(&c, r.vocab.items[0]);
    }
    if (text.len == 0) return info;
    info.found = true;
    info.text = text;
    info.range = doc_range_of_tok(doc, i);
    return info;
}

RustLspSignatureHelp rust_lsp_signature_at(Arena *arena, const RustLspDocument *doc, int line, int col) {
    RustLspSignatureHelp sh;
    memset(&sh, 0, sizeof sh);
    const Ctx c = ctx_make(doc, arena);
    const size_t first = tok_at_offset(&c, doc_offset(doc, line, col));  // the first token at/after the cursor
    int commas = 0;
    size_t open = doc->ntok;
    for (size_t k = first; k-- > 0;) {
        const Token *t = doc_tok(doc, k);
        if (t->kind == RUST_TOK_CloseParen || t->kind == RUST_TOK_CloseBracket || t->kind == RUST_TOK_CloseBrace) {
            const size_t p = partner(&c, k);
            if (p < k) {
                k = p;
                continue;
            }
        }
        if (t->kind == RUST_TOK_OpenParen) {
            open = k;
            break;
        }
        if (t->kind == RUST_TOK_Comma) commas++;
        if (t->kind == RUST_TOK_OpenBrace || t->kind == RUST_TOK_Semi || t->kind == RUST_TOK_OpenBracket) return sh;
    }
    if (open >= doc->ntok || open == 0) return sh;
    size_t callee = open - 1;
    if (is(&c, callee, RUST_TOK_Gt) || is(&c, callee, RUST_TOK_Shr)) {  // a turbofish
        int d = 0;
        for (size_t k = callee;; k--) {
            if (is(&c, k, RUST_TOK_Gt)) {
                d++;
            } else if (is(&c, k, RUST_TOK_Shr)) {
                d += 2;
            } else if (is(&c, k, RUST_TOK_Lt)) {
                d--;
            }
            if (d <= 0 || k == 0) {
                callee = k >= 2 ? k - 2 : 0;
                break;
            }
        }
    }
    if (!is_ident(&c, callee)) return sh;
    const Resolved r = resolve_at(&c, callee);
    StrView sig = L(""), docs = L("");
    RustLspStrings params = {0};
    const RustIndexedItem *from = NULL;
    if (r.members.len && r.members.items[0].ref.item) {
        from = r.members.items[0].ref.item;
    } else if (r.members.len && r.members.items[0].vocab) {
        sig = CS(r.members.items[0].vocab->signature);
        docs = CS(r.members.items[0].vocab->doc);
        const SVList p = signature_params(arena, sig);
        params.items = p.items, params.len = p.len, params.cap = p.cap;
    } else if (r.items.len) {
        from = r.items.items[0].item;
    } else if (r.vocab.len) {
        sig = CS(r.vocab.items[0]->signature);
        docs = CS(r.vocab.items[0]->doc);
        const SVList p = signature_params(arena, sig);
        params.items = p.items, params.len = p.len, params.cap = p.cap;
    }
    if (from) {
        sig = sv_of(&from->signature);
        docs = sv_of(&from->doc);
        for (size_t k = 0; k < from->params.entries.len; k++)
            arena_push(arena, &params, sv_of(&from->params.entries.items[k].text));
    }
    if (sig.len == 0 || sv_find_char(sig, '(', 0) == SV_NPOS) return sh;
    sh.found = true;
    sh.label = sig;
    sh.params = params;
    sh.documentation = docs;
    sh.active_param = params.len == 0 ? 0 : (commas < (int)params.len - 1 ? commas : (int)params.len - 1);
    return sh;
}

// --- Navigation -------------------------------------------------------------------------------------------

static void push_item_location(const Ctx *c, RustLspLocations *out, Ref ref) {
    RustLspLocation loc;
    loc.path = from_doc(c, ref) ? L("") : sv_of(&ref.file->path);
    loc.range.line = loc.range.end_line = ref.item->line;
    loc.range.col = ref.item->col;
    loc.range.end_col = ref.item->col + (int)ref.item->name.len;
    arena_push(c->a, out, loc);
}

RustLspLocations rust_lsp_definition(Arena *arena, const RustLspDocument *doc, int line, int col) {
    RustLspLocations out = {0};
    const size_t i = ident_at(doc, line, col);
    if (i >= doc->ntok) return out;
    const Ctx c = ctx_make(doc, arena);
    const Resolved r = resolve_at(&c, i);
    if (r.local >= 0) {
        RustLspLocation loc;
        loc.path = L("");
        loc.range = doc_range_of_tok(doc, r.locals.items[(size_t)r.local].tok);
        arena_push(arena, &out, loc);
        return out;
    }
    for (size_t k = 0; k < r.members.len; k++) {
        const Member *m = &r.members.items[k];
        if (m->ref.item) push_item_location(&c, &out, m->ref);
        if (!r.guessed && out.len) break;
    }
    if (out.len == 0 && r.items.len) push_item_location(&c, &out, r.items.items[0]);
    return out;
}

static uint64_t line_col_key(int line, int col) { return (uint64_t)(uint32_t)line << 32 | (uint32_t)col; }

RustLspReferences rust_lsp_references(Arena *arena, const RustLspDocument *doc, int line, int col) {
    RustLspReferences out = {0};
    const size_t i = ident_at(doc, line, col);
    if (i >= doc->ntok) return out;
    const Ctx c = ctx_make(doc, arena);
    if (!is_name(&c, i) && doc_tok(doc, i)->kw != RUST_KW_SelfLower) return out;
    const StrView name = sym(&c, i);
    size_t lo = 0, hi = doc->ntok;  // a local: only within its fn
    const RustIndexedItem *fn = NULL;
    const BindingList locals = locals_at(&c, i + 1, &fn);
    const Binding *b = find_local(&locals, name, i + 1);
    if (b && fn) {
        lo = tok_at_offset(&c, doc_offset(doc, fn->start_line, 0));
        hi = tok_at_offset(&c, doc_offset(doc, fn->end_line + 1, 0));
        if ((size_t)(fn->end_line + 1) >= doc->lines.len) hi = doc->ntok;
    }
    IntMap defs;  // (line, col) of every item's name
    intmap_init(&defs, sizeof(bool));
    for (size_t d = 0; d < doc->items.items.len; d++)
        intmap_put(&defs, line_col_key(doc->items.items.items[d].line, doc->items.items.items[d].col), NULL);
    for (size_t k = lo; k < hi && k < doc->ntok; k++) {
        if (doc_tok(doc, k)->kind != RUST_TOK_Ident || !sv_eq(doc_tok(doc, k)->sym, name)) continue;
        RustLspReference ref;
        ref.range = doc_range_of_tok(doc, k);
        ref.is_definition = intmap_has(&defs, line_col_key(ref.range.line, ref.range.col)) || (b && b->tok == k);
        arena_push(arena, &out, ref);
    }
    intmap_free(&defs);
    return out;
}

RustLspRenameTarget rust_lsp_prepare_rename(Arena *arena, const RustLspDocument *doc, int line, int col) {
    RustLspRenameTarget t;
    memset(&t, 0, sizeof t);
    const size_t i = ident_at(doc, line, col);
    if (i >= doc->ntok) return t;
    const Ctx c = ctx_make(doc, arena);
    if (!is_name(&c, i)) return t;
    t.found = true;
    t.range = doc_range_of_tok(doc, i);
    t.placeholder = sym(&c, i);
    return t;
}

RustLspTextEdits rust_lsp_rename(Arena *arena, const RustLspDocument *doc, int line, int col, StrView new_name,
                                 Str *error) {
    RustLspTextEdits edits = {0};
    if (!rust_lsp_prepare_rename(arena, doc, line, col).found) {
        str_clear(error);
        str_append_cstr(error, "no name to rename here");
        return edits;
    }
    bool ok = new_name.len && (isalpha((unsigned char)new_name.ptr[0]) || new_name.ptr[0] == '_');
    for (size_t i = 0; i < new_name.len; i++) ok = ok && is_word_char(new_name.ptr[i]);
    const Kw kw = rust_lex_kw_lookup(new_name.ptr, new_name.len);
    if (!ok || eq(new_name, "_") || (kw != RUST_KW_None && rust_lex_kw_is_reserved(kw, RUST_EDITION_E2021))) {
        str_clear(error);
        str_append_cstr(error, "'");
        str_append(error, new_name);
        str_append_cstr(error, "' is not a valid Rust name");
        return edits;
    }
    const RustLspReferences refs = rust_lsp_references(arena, doc, line, col);
    const StrView text = acopy(arena, new_name);
    for (size_t i = 0; i < refs.len; i++) {
        RustLspTextEdit e = {refs.items[i].range, text};
        arena_push(arena, &edits, e);
    }
    return edits;
}

// --- Outline / folding -------------------------------------------------------------------------------------

RustLspSymbols rust_lsp_symbols(Arena *arena, const RustLspDocument *doc) {
    RustLspSymbols out = {0};
    LIST(int) stack_depth = {0};
    LIST(int) stack_index = {0};  // (depth, index in out)
    for (size_t k = 0; k < doc->items.items.len; k++) {
        const RustIndexedItem *it = &doc->items.items.items[k];
        RustLspSymbol s;
        memset(&s, 0, sizeof s);
        s.name = it->kind == RUST_INDEX_Impl ? impl_label(arena, it) : sv_of(&it->name);
        if (it->name.len == 0) continue;
        s.detail = it->kind == RUST_INDEX_Impl ? L("") : sv_of(&it->signature);
        if (s.detail.len > 120) s.detail = CAT(arena, sv_sub(s.detail, 0, 117), L("..."));
        s.kind = symbol_kind(it->kind);
        s.range.line = it->start_line;
        s.range.end_line = it->end_line;
        s.range.end_col = (size_t)it->end_line < doc->lines.len ? (int)doc->lines.items[(size_t)it->end_line].len : 0;
        s.sel_range.line = s.sel_range.end_line = it->line;
        s.sel_range.col = it->col;
        s.sel_range.end_col = it->col + (it->kind == RUST_INDEX_Impl ? 4 : (int)it->name.len);
        while (stack_depth.len && stack_depth.items[stack_depth.len - 1] >= it->depth) {
            stack_depth.len--;
            stack_index.len--;
        }
        s.parent = stack_depth.len == 0 ? -1 : stack_index.items[stack_index.len - 1];
        arena_push(arena, &stack_depth, it->depth);
        arena_push(arena, &stack_index, (int)out.len);
        arena_push(arena, &out, s);
    }
    return out;
}

static bool line_is_comment(StrView t) { return starts(t, "//"); }
static bool line_is_import(StrView t) { return starts(t, "use ") || starts(t, "pub use "); }

static int cmp_folds(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const RustLspFold *x = a, *y = b;
    if (x->start_line != y->start_line) return x->start_line < y->start_line ? -1 : 1;
    if (x->end_line != y->end_line) return x->end_line > y->end_line ? -1 : 1;
    return 0;
}

RustLspFolds rust_lsp_folds(Arena *arena, const RustLspDocument *doc) {
    RustLspFolds out = {0};
    for (size_t i = 0; i < doc->ntok; i++) {
        const Tok k = doc_tok(doc, i)->kind;
        if (k != RUST_TOK_OpenBrace && k != RUST_TOK_OpenParen && k != RUST_TOK_OpenBracket) continue;
        const uint32_t p = doc->lex.partner.items[i];
        if (p == UINT32_MAX || p <= i) continue;
        const int a = doc_line_of(doc, doc_tok(doc, i)->span.lo);
        const int b = doc_line_of(doc, doc_tok(doc, p)->span.lo);
        if (b - 1 > a) {
            RustLspFold f = {a, b - 1, ""};
            arena_push(arena, &out, f);
        }
    }
    bool (*const preds[2])(StrView) = {line_is_comment, line_is_import};
    const char *const kinds[2] = {"comment", "imports"};
    for (int r = 0; r < 2; r++) {  // runs of comment / use lines
        int start = -1;
        for (size_t li = 0; li <= doc->lines.len; li++) {
            const bool hit = li < doc->lines.len && preds[r](sv_trim(sv_of(&doc->lines.items[li])));
            if (hit && start < 0) start = (int)li;
            if (!hit && start >= 0) {
                if ((int)li - 1 > start) {
                    RustLspFold f = {start, (int)li - 1, kinds[r]};
                    arena_push(arena, &out, f);
                }
                start = -1;
            }
        }
    }
    sort_like_std(out.items, out.len, sizeof(RustLspFold), cmp_folds, NULL);
    return out;
}

RustLspOutlineRows rust_lsp_outline(Arena *arena, const RustLspDocument *doc) {
    RustLspOutlineRows out = {0};
    for (size_t k = 0; k < doc->items.items.len; k++) {
        const RustIndexedItem *it = &doc->items.items.items[k];
        if (it->name.len == 0) continue;
        RustLspOutlineRow r;
        r.kind = CS(rust_lsp_item_kind_name(it->kind));
        r.name = sv_of(&it->name);
        r.signature = sv_of(&it->signature);
        r.summary = summary(arena, sv_of(&it->doc));
        r.line = it->line;
        r.depth = it->depth;
        arena_push(arena, &out, r);
    }
    return out;
}

// --- Documentation by name -------------------------------------------------------------------------------------

static StrView render_item_doc(const Ctx *c, Ref ref, bool with_members) {
    const RustIndexedItem *it = ref.item;
    Str out = STR_INIT;
    Str title = STR_INIT;
    str_append(&title, sv_of(&it->module));
    if (it->owner.len) {
        if (title.len) str_append_cstr(&title, "::");
        str_append(&title, sv_of(&it->owner));
    }
    if (title.len) str_append_cstr(&title, "::");
    str_append(&title, sv_of(&it->name));
    str_append_cstr(&out, "### ");
    str_append(&out, str_view(&title));
    str_free(&title);
    str_append_cstr(&out, "\n\n```rust\n");
    str_append(&out, sv_of(&it->signature));
    str_append_cstr(&out, "\n```\n");
    if (it->trait.len && !sv_eq(sv_of(&it->trait), sv_of(&it->owner)) && it->owner.len) {
        str_append_cstr(&out, "\n(in `impl ");
        str_append(&out, sv_of(&it->trait));
        str_append_cstr(&out, "`)\n");
    }
    if (it->doc.len) {
        str_push(&out, '\n');
        str_append(&out, sv_of(&it->doc));
        str_push(&out, '\n');
    }
    if (with_members && is_type_kind(it->kind) && it->kind != RUST_INDEX_TypeAlias) {
        Str list = STR_INIT;
        SVList traits = {0};
        size_t n = 0;
        const RefList ms = members_of_owner(c, sv_of(&it->name));
        for (size_t k = 0; k < ms.len; k++) {
            const RustIndexedItem *m = ms.items[k].item;
            if (m->kind == RUST_INDEX_AssocType) continue;
            if (m->trait.len && !sv_eq(sv_of(&m->trait), sv_of(&it->name))) {
                arena_push(c->a, &traits, sv_of(&m->trait));
                continue;
            }
            if (n++ >= 500) break;
            const StrView s = summary(c->a, sv_of(&m->doc));
            str_append_cstr(&list, "- `");
            str_append(&list, sv_of(&m->signature));
            str_append_cstr(&list, "`");
            if (s.len) {
                str_append_cstr(&list, " -- ");
                str_append(&list, s);
            }
            str_push(&list, '\n');
        }
        const RefList impls = impls_of(c, sv_of(&it->name));
        for (size_t k = 0; k < impls.len; k++)
            if (impls.items[k].item->trait.len) arena_push(c->a, &traits, sv_of(&impls.items[k].item->trait));
        sort_unique(&traits);
        if (list.len) {
            str_append_cstr(&out, "\n**Members**\n\n");
            str_append(&out, str_view(&list));
        }
        str_free(&list);
        if (traits.len) {
            str_append_cstr(&out, "\n**Implements:** ");
            for (size_t k = 0; k < traits.len; k++) {
                str_append_cstr(&out, k == 0 ? "`" : ", `");
                str_append(&out, traits.items[k]);
                str_append_cstr(&out, "`");
            }
            str_push(&out, '\n');
        }
    }
    return take_str(c->a, &out);
}

static StrView render_vocab_doc(const Ctx *c, const RustVocabEntry *e) {
    const StrView title = e->name[0] ? CAT(c->a, CS(e->path), L("::"), CS(e->name)) : CS(e->path);
    StrView out = CAT(c->a, L("### "), title, L("\n\n```rust\n"), CS(e->signature), L("\n```\n"));
    if (e->doc[0]) out = CAT(c->a, out, L("\n"), CS(e->doc), L("\n"));
    return out;
}

static StrView render_resolved(const Ctx *c, const Resolved *r) {
    if (r->local >= 0) {
        StrView out = local_text(c->a, r, "\n```\n");
        const StrView head = type_head(resolve_alias(c, r->local_type, 0));  // the type's own docs follow
        const RefList refs = free_by_name(c, head);
        for (size_t k = 0; k < refs.len; k++)
            if (is_type_kind(refs.items[k].item->kind)) {
                out = CAT(c->a, out, L("\n"), render_item_doc(c, refs.items[k], true));
                break;
            }
        return out;
    }
    StrView out = L("");
    const size_t n = r->guessed ? (r->members.len < 8 ? r->members.len : 8) : (r->members.len < 1 ? r->members.len : 1);
    for (size_t k = 0; k < n; k++) {
        const Member *m = &r->members.items[k];
        StrView part = L("");
        if (m->ref.item) {
            part = render_item_doc(c, m->ref, false);
        } else if (m->vocab) {
            part = render_vocab_doc(c, m->vocab);
        }
        out = CAT(c->a, out, out.len == 0 ? L("") : L("\n"), part);
    }
    for (size_t k = 0; k < r->items.len && k < 6; k++)
        out = CAT(c->a, out, out.len == 0 ? L("") : L("\n"), render_item_doc(c, r->items.items[k], true));
    for (size_t k = 0; k < r->vocab.len && k < 3; k++)
        out = CAT(c->a, out, out.len == 0 ? L("") : L("\n"), render_vocab_doc(c, r->vocab.items[k]));
    return out;
}

static StrView doc_for(const Ctx *c, StrView name, const RustLspDocument *doc_in, int line) {
    const RustLspDocument *doc = c->doc;
    const SVList segs = split_path(c->a, name);
    // The occurrence on `line` first: it knows its receiver's type.
    if (doc_in && line >= 0 && (size_t)line < doc->lines.len) {
        const StrView last = segs.items[segs.len - 1];
        for (size_t i = tok_at_offset(c, doc_offset(doc, line, 0)); i < doc->ntok; i++) {
            if (doc_line_of(doc, doc_tok(doc, i)->span.lo) != line) break;
            if (doc_tok(doc, i)->kind != RUST_TOK_Ident || !sv_eq(doc_tok(doc, i)->sym, last)) continue;
            const Resolved r = resolve_at(c, i);
            if (resolved_empty(&r) || r.guessed) continue;
            const StrView out = render_resolved(c, &r);
            if (out.len) return out;
        }
    }
    Resolved r = resolved_init();
    if (segs.len >= 2) {
        resolve_path(c, &segs, 0, &r);
    } else {
        const RefList refs = free_by_name(c, name);  // free items, then members
        for (size_t i = 0; i < refs.len; i++) arena_push(c->a, &r.items, refs.items[i]);
        sort_by_rank(c, &r.items);
        if (r.items.len == 0) members_by_name(c, name, &r, 64);
        if (r.items.len == 0 && r.members.len == 0) {
            r.guessed = false;
            const RustVocabEntry *m = rust_vocab_macro(name);
            if (m) arena_push(c->a, &r.vocab, m);
            const RustVocabEntry *k = rust_vocab_keyword(name);
            if (k) arena_push(c->a, &r.vocab, k);
            if (r.vocab.len == 0) resolve_name(c, name, &r);
        }
    }
    return render_resolved(c, &r);
}

StrView rust_lsp_doc_for(Arena *arena, StrView name_in, const RustLspDocument *doc_in, int line) {
    StrView name = sv_trim(name_in);
    while (name.len && (name.ptr[name.len - 1] == '(' || name.ptr[name.len - 1] == ')' ||
                        name.ptr[name.len - 1] == '!' || name.ptr[name.len - 1] == ':' ||
                        name.ptr[name.len - 1] == '.'))
        name.len--;
    while (name.len && (name.ptr[0] == ':' || name.ptr[0] == '.' || name.ptr[0] == '&')) name = sv_tail(name, 1);
    // `recv.method` -> the method (a receiver variable is not a path); `Type.member` -> `Type::member`.
    const size_t dot = sv_rfind_char(name, '.');
    if (dot != SV_NPOS) {
        const StrView head = sv_sub(name, 0, dot);
        const size_t hs = sv_rfind_char(head, ':');
        const StrView last_head = hs == SV_NPOS ? head : sv_tail(head, hs + 1);
        if (last_head.len && islower((unsigned char)last_head.ptr[0])) {
            name = sv_tail(name, dot + 1);
        } else {
            Str replaced = str_from(name);
            str_replace_all(&replaced, L("."), L("::"));
            name = take_str(arena, &replaced);
        }
    }
    if (name.len == 0) return L("");
    RustLspDocument *empty = NULL;
    if (!doc_in) empty = rust_lsp_analyze(NULL, L(""));
    const Ctx c = ctx_make(doc_in ? doc_in : empty, arena);
    const StrView out = doc_for(&c, name, doc_in, line);
    rust_lsp_document_free(empty);
    return out;
}

// --- Formatting ------------------------------------------------------------------------------------------------

RustLspTextEdits rust_lsp_format(Arena *arena, const StrList *lines_in, int width, Str *error, StrView path) {
    RustLspTextEdits edits = {0};
    StrList one = STRLIST_INIT;
    const StrList *lines = lines_in;
    if (!lines || lines->len == 0) {
        strlist_push(&one, L(""));
        lines = &one;
    }
    Str text = STR_INIT;
    for (size_t i = 0; i < lines->len; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, str_view(&lines->items[i]));
    }
    RustFormatOptions o = RUST_FORMAT_OPTIONS_DEFAULT;
    if (width > 0) o.width = width;
    if (path.len) o = rust_format_options_for(path, sv_sub(str_view(&text), 0, 4096), o);
    RustFormatResult r = rust_format(str_view(&text), &o);
    if (!r.ok) {
        str_clear(error);
        if (r.error_line > 0) str_appendf(error, "line %d: ", r.error_line);
        str_append(error, str_view(&r.error));
    } else if (!sv_eq(str_view(&r.text), str_view(&text))) {
        // One edit over the changed lines: the common leading and trailing lines are kept.
        StrList out = split_lines_text(str_view(&r.text));
        const size_t n = lines->len, m = out.len;
#define LINE(k) str_view(&lines->items[(k)])
#define OUT(k) str_view(&out.items[(k)])
        size_t a = 0;
        while (a < n && a < m && sv_eq(LINE(a), OUT(a))) a++;
        size_t b = 0;
        while (b < n - a && b < m - a && sv_eq(LINE(n - 1 - b), OUT(m - 1 - b))) b++;
        RustLspTextEdit e;
        memset(&e, 0, sizeof e);
        Str repl = STR_INIT;
        if (a + b == n) {  // lines inserted before line a (or after the last line)
            for (size_t k = a; k < m - b; k++) {
                str_append(&repl, OUT(k));
                str_push(&repl, '\n');
            }
            if (a < n) {
                e.range.line = e.range.end_line = (int)a;
                e.range.col = e.range.end_col = 0;
            } else {
                e.range.line = e.range.end_line = (int)(n - 1);
                e.range.col = e.range.end_col = (int)LINE(n - 1).len;
                Str shifted = STR_INIT;
                str_push(&shifted, '\n');
                if (repl.len) str_append(&shifted, sv_sub(str_view(&repl), 0, repl.len - 1));
                str_free(&repl);
                repl = shifted;
            }
        } else if (a + b == m) {  // lines deleted
            if (b > 0) {
                e.range.line = (int)a;
                e.range.end_line = (int)(n - b);
                e.range.col = e.range.end_col = 0;
            } else {
                e.range.line = (int)(a - 1);
                e.range.col = (int)LINE(a - 1).len;
                e.range.end_line = (int)(n - 1);
                e.range.end_col = (int)LINE(n - 1).len;
            }
        } else {
            e.range.line = (int)a;
            e.range.col = 0;
            e.range.end_line = (int)(n - 1 - b);
            e.range.end_col = (int)LINE(n - 1 - b).len;
            for (size_t k = a; k < m - b; k++) {
                if (k > a) str_push(&repl, '\n');
                str_append(&repl, OUT(k));
            }
        }
#undef LINE
#undef OUT
        e.new_text = take_str(arena, &repl);
        arena_push(arena, &edits, e);
        strlist_free(&out);
    }
    rust_format_result_free(&r);
    str_free(&text);
    strlist_free(&one);
    return edits;
}
