// Prettier 3.6.2's document builders, utilities and printer, ported from
// src/document/{builders,utils,printer}.js and src/utils/get-string-width.js.
// See js_format_doc.h.

#include "js_format_doc.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

// ---------------------------------------------------------------- arena

static JsfDoc *new_doc(JsfDocArena *a, JsfDocKind k) {
    // Prettier's port threw BudgetExceeded here; the flag is checked by
    // the printer (MainPrint) and by jdoc_print_doc_to_string.
    if (a->count >= a->max_docs) a->exceeded = true;
    a->count++;
    JsfDoc *d = (JsfDoc *)arena_calloc(&a->mem, 1, sizeof *d);
    d->kind = (uint8_t)k;
    return d;
}

static JsfDoc **alloc_parts(JsfDocArena *a, size_t n) {
    if (n == 0) return NULL;
    return (JsfDoc **)arena_alloc(&a->mem, xmul(n, sizeof(JsfDoc *)));
}

void jdoc_arena_init(JsfDocArena *a) {
    arena_init(&a->mem);
    a->count = 0;
    a->max_docs = SIZE_MAX;
    a->exceeded = false;
    a->next_id = 0;
    a->line = new_doc(a, JSF_DOC_LINE);
    a->softline = new_doc(a, JSF_DOC_LINE);
    a->softline->soft = true;
    a->hardline_nobreak = new_doc(a, JSF_DOC_LINE);
    a->hardline_nobreak->hard = true;
    a->literalline_nobreak = new_doc(a, JSF_DOC_LINE);
    a->literalline_nobreak->hard = true;
    a->literalline_nobreak->literal = true;
    a->break_parent = new_doc(a, JSF_DOC_BREAK_PARENT);
    a->line_suffix_boundary = new_doc(a, JSF_DOC_LINE_SUFFIX_BOUNDARY);
    a->trim = new_doc(a, JSF_DOC_TRIM);
    a->hardline = jdoc_cat(a, 2, a->hardline_nobreak, a->break_parent);
    a->literalline = jdoc_cat(a, 2, a->literalline_nobreak, a->break_parent);
}

void jdoc_arena_free(JsfDocArena *a) {
    arena_free(&a->mem);
    a->count = 0;
}

JsfGroupId jdoc_new_id(JsfDocArena *a) { return ++a->next_id; }

// ---------------------------------------------------------------- parts lists

void jdoc_push(JsfDocArena *a, JsfParts *p, JsfDoc *d) {
    if (p->len == p->cap) {
        const size_t cap = p->cap ? p->cap * 2 : 8;
        JsfDoc **items = (JsfDoc **)arena_alloc(&a->mem, xmul(cap, sizeof(JsfDoc *)));
        if (p->len) memcpy(items, p->items, p->len * sizeof(JsfDoc *));
        p->items = items;
        p->cap = cap;
    }
    p->items[p->len++] = d;
}

void jdoc_push_all(JsfDocArena *a, JsfParts *p, const JsfParts *more) {
    const size_t n = more->len;  // `more` may be `p`
    for (size_t i = 0; i < n; i++) jdoc_push(a, p, more->items[i]);
}

JsfParts jdoc_parts_of(JsfDocArena *a, JsfDoc *const *docs, size_t n) {
    JsfParts p = {NULL, 0, 0};
    if (n) {
        p.items = alloc_parts(a, n);
        memcpy(p.items, docs, n * sizeof(JsfDoc *));
        p.len = p.cap = n;
    }
    return p;
}

// ---------------------------------------------------------------- builders

JsfDoc *jdoc_str(JsfDocArena *a, StrView s) {
    if (s.len == 0) return NULL;
    JsfDoc *d = new_doc(a, JSF_DOC_STRING);
    d->str = s;
    return d;
}

JsfDoc *jdoc_own(JsfDocArena *a, StrView s) {
    if (s.len == 0) return NULL;
    const char *copy = arena_strndup(&a->mem, s.ptr, s.len);
    return jdoc_str(a, sv_make(copy, s.len));
}

JsfDoc *jdoc_cstr(JsfDocArena *a, const char *s) { return jdoc_str(a, sv_from_cstr(s)); }

static JsfDoc *make_list(JsfDocArena *a, JsfDocKind k, JsfDoc *const *items, size_t n) {
    JsfDoc *d = new_doc(a, k);
    d->n = (uint32_t)n;
    d->parts = alloc_parts(a, n);
    if (n) memcpy(d->parts, items, n * sizeof(JsfDoc *));
    return d;
}

JsfDoc *jdoc_cat(JsfDocArena *a, int n, ...) {
    JsfDoc *d = new_doc(a, JSF_DOC_ARRAY);
    const size_t count = n > 0 ? (size_t)n : 0;
    d->n = (uint32_t)count;
    d->parts = alloc_parts(a, count);
    va_list ap;
    va_start(ap, n);
    for (size_t i = 0; i < count; i++) d->parts[i] = va_arg(ap, JsfDoc *);
    va_end(ap);
    return d;
}

JsfDoc *jdoc_cat_parts(JsfDocArena *a, const JsfParts *parts) {
    return make_list(a, JSF_DOC_ARRAY, parts->items, parts->len);
}

JsfDoc *jdoc_indent(JsfDocArena *a, JsfDoc *contents) {
    JsfDoc *d = new_doc(a, JSF_DOC_INDENT);
    d->contents = contents;
    return d;
}

JsfDoc *jdoc_align(JsfDocArena *a, int n, JsfDoc *contents) {
    JsfDoc *d = new_doc(a, JSF_DOC_ALIGN);
    d->align_kind = JSF_ALIGN_WIDTH;
    d->align_n = n;
    d->contents = contents;
    return d;
}

JsfDoc *jdoc_align_text(JsfDocArena *a, StrView s, JsfDoc *contents) {
    JsfDoc *d = new_doc(a, JSF_DOC_ALIGN);
    d->align_kind = JSF_ALIGN_TEXT;
    d->str = s;
    d->contents = contents;
    return d;
}

static JsfDoc *align_kind_doc(JsfDocArena *a, JsfAlignKind k, JsfDoc *contents) {
    JsfDoc *d = new_doc(a, JSF_DOC_ALIGN);
    d->align_kind = (uint8_t)k;
    d->contents = contents;
    return d;
}

JsfDoc *jdoc_dedent_to_root(JsfDocArena *a, JsfDoc *contents) {
    return align_kind_doc(a, JSF_ALIGN_DEDENT_TO_ROOT, contents);
}

JsfDoc *jdoc_mark_as_root(JsfDocArena *a, JsfDoc *contents) { return align_kind_doc(a, JSF_ALIGN_ROOT, contents); }

JsfDoc *jdoc_dedent(JsfDocArena *a, JsfDoc *contents) { return align_kind_doc(a, JSF_ALIGN_DEDENT, contents); }

JsfDoc *jdoc_group(JsfDocArena *a, JsfDoc *contents, bool should_break, JsfGroupId id) {
    JsfDoc *d = new_doc(a, JSF_DOC_GROUP);
    d->contents = contents;
    d->brk = should_break ? 1 : 0;
    d->id = id;
    return d;
}

JsfDoc *jdoc_conditional_group(JsfDocArena *a, const JsfParts *states, bool should_break) {
    JsfDoc *d = new_doc(a, JSF_DOC_GROUP);
    d->contents = states->len == 0 ? NULL : states->items[0];
    d->brk = should_break ? 1 : 0;
    d->expanded = true;
    d->n = (uint32_t)states->len;
    d->parts = alloc_parts(a, states->len);
    if (states->len) memcpy(d->parts, states->items, states->len * sizeof(JsfDoc *));
    return d;
}

JsfDoc *jdoc_fill(JsfDocArena *a, const JsfParts *parts) {
    return make_list(a, JSF_DOC_FILL, parts->items, parts->len);
}

JsfDoc *jdoc_if_break(JsfDocArena *a, JsfDoc *break_contents, JsfDoc *flat_contents, JsfGroupId group_id) {
    JsfDoc *d = new_doc(a, JSF_DOC_IF_BREAK);
    d->contents = break_contents;
    d->flat = flat_contents;
    d->id = group_id;
    return d;
}

JsfDoc *jdoc_indent_if_break(JsfDocArena *a, JsfDoc *contents, JsfGroupId group_id, bool negate) {
    JsfDoc *d = new_doc(a, JSF_DOC_INDENT_IF_BREAK);
    d->contents = contents;
    d->id = group_id;
    d->negate = negate;
    return d;
}

JsfDoc *jdoc_line_suffix(JsfDocArena *a, JsfDoc *contents) {
    JsfDoc *d = new_doc(a, JSF_DOC_LINE_SUFFIX);
    d->contents = contents;
    return d;
}

JsfDoc *jdoc_label(JsfDocArena *a, uint32_t label, JsfDoc *contents) {
    if (!label) return contents;
    JsfDoc *d = new_doc(a, JSF_DOC_LABEL);
    d->label = label;
    d->contents = contents;
    return d;
}

JsfParts jdoc_join_parts(JsfDocArena *a, JsfDoc *sep, const JsfParts *docs) {
    JsfParts parts = {NULL, 0, 0};
    const size_t n = docs->len;
    if (n) {
        parts.cap = n * 2;
        parts.items = alloc_parts(a, parts.cap);
    }
    for (size_t i = 0; i < n; i++) {
        if (i != 0) jdoc_push(a, &parts, sep);
        jdoc_push(a, &parts, docs->items[i]);
    }
    return parts;
}

JsfDoc *jdoc_join(JsfDocArena *a, JsfDoc *sep, const JsfParts *docs) {
    JsfParts parts = jdoc_join_parts(a, sep, docs);
    return jdoc_cat_parts(a, &parts);
}

JsfDoc *jdoc_add_alignment_to_doc(JsfDocArena *a, JsfDoc *doc, int size, int tab_width) {
    if (tab_width == 0) tab_width = 1;  // HEAD divided by zero (indent 0); a 0 tab width counts as 1
    JsfDoc *aligned = doc;
    if (size > 0) {
        for (int i = 0; i < size / tab_width; ++i) aligned = jdoc_indent(a, aligned);
        aligned = jdoc_align(a, size % tab_width, aligned);
        aligned = jdoc_dedent_to_root(a, aligned);
    }
    return aligned;
}

// ---------------------------------------------------------------- utils

typedef ARRAY(JsfDoc *) DocStack;

// on_enter: false skips the doc's children.
typedef bool (*TraverseFn)(JsfDoc *d, void *ctx);

// traverseDoc's child order (pushed reversed so they pop in order).
static void traverse(JsfDoc *root, TraverseFn on_enter, void *ctx) {
    DocStack stack = ARRAY_INIT;
    array_push(&stack, root);
    while (stack.len) {
        JsfDoc *doc = array_pop(&stack);
        if (!doc) continue;
        if (!on_enter(doc, ctx)) continue;
        switch ((JsfDocKind)doc->kind) {
            case JSF_DOC_ARRAY:
            case JSF_DOC_FILL:
                for (uint32_t i = doc->n; i-- > 0;) array_push(&stack, doc->parts[i]);
                break;
            case JSF_DOC_IF_BREAK:
                array_push(&stack, doc->flat);
                array_push(&stack, doc->contents);
                break;
            case JSF_DOC_GROUP:
            case JSF_DOC_ALIGN:
            case JSF_DOC_INDENT:
            case JSF_DOC_INDENT_IF_BREAK:
            case JSF_DOC_LABEL:
            case JSF_DOC_LINE_SUFFIX:
                array_push(&stack, doc->contents);
                break;
            default:
                break;
        }
    }
    array_free(&stack);
}

static bool will_break_enter(JsfDoc *d, void *ctx) {
    bool *found = (bool *)ctx;
    if (*found) return false;
    if ((d->kind == JSF_DOC_GROUP && d->brk) || (d->kind == JSF_DOC_LINE && d->hard) ||
        d->kind == JSF_DOC_BREAK_PARENT) {
        *found = true;
        return false;
    }
    return true;
}

bool jdoc_will_break(JsfDocArena *a, JsfDoc *doc) {
    (void)a;
    bool found = false;
    traverse(doc, will_break_enter, &found);
    return found;
}

static bool can_break_enter(JsfDoc *d, void *ctx) {
    bool *found = (bool *)ctx;
    if (*found) return false;
    if (d->kind == JSF_DOC_LINE) {
        *found = true;
        return false;
    }
    return true;
}

bool jdoc_can_break(JsfDocArena *a, JsfDoc *doc) {
    (void)a;
    bool found = false;
    traverse(doc, can_break_enter, &found);
    return found;
}

static bool is_empty_enter(JsfDoc *d, void *ctx) {
    bool *empty = (bool *)ctx;
    if (!*empty) return false;
    switch ((JsfDocKind)d->kind) {
        case JSF_DOC_STRING:
        case JSF_DOC_TRIM:
        case JSF_DOC_LINE_SUFFIX_BOUNDARY:
        case JSF_DOC_LINE:
        case JSF_DOC_BREAK_PARENT:
            *empty = false;
            return false;
        default:
            return true;
    }
}

bool jdoc_is_empty_doc(JsfDocArena *a, JsfDoc *doc) {
    (void)a;
    bool empty = true;
    traverse(doc, is_empty_enter, &empty);
    return empty;
}

typedef struct PropEntry {
    JsfDoc *doc;
    bool is_exit;
} PropEntry;

static void break_parent_group(DocStack *groups) {
    if (groups->len) {
        JsfDoc *parent = array_last(groups);
        if (!parent->expanded && !parent->brk) parent->brk = 2;
    }
}

void jdoc_propagate_breaks(JsfDocArena *a, JsfDoc *root) {
    (void)a;
    IntMap visited;
    intmap_init(&visited, sizeof(bool));
    DocStack groups = ARRAY_INIT;
    // (doc, exit?) pairs; exit entries are only pushed for groups (the only
    // kind propagateBreaks' onExit looks at).
    ARRAY(PropEntry) stack = ARRAY_INIT;
    array_push(&stack, ((PropEntry){root, false}));
    while (stack.len) {
        const PropEntry e = array_pop(&stack);
        JsfDoc *doc = e.doc;
        if (!doc) continue;
        if (e.is_exit) {
            JsfDoc *g = array_pop(&groups);
            if (g->brk) break_parent_group(&groups);
            continue;
        }
        if (doc->kind == JSF_DOC_BREAK_PARENT) break_parent_group(&groups);
        if (doc->kind == JSF_DOC_GROUP) {
            array_push(&stack, ((PropEntry){doc, true}));
            array_push(&groups, doc);
            bool added = false;
            *(bool *)intmap_put(&visited, (uint64_t)(uintptr_t)doc, &added) = true;
            if (!added) continue;
        }
        switch ((JsfDocKind)doc->kind) {
            case JSF_DOC_ARRAY:
            case JSF_DOC_FILL:
                for (uint32_t i = doc->n; i-- > 0;) array_push(&stack, ((PropEntry){doc->parts[i], false}));
                break;
            case JSF_DOC_IF_BREAK:
                array_push(&stack, ((PropEntry){doc->flat, false}));
                array_push(&stack, ((PropEntry){doc->contents, false}));
                break;
            case JSF_DOC_GROUP:
                if (doc->expanded) {
                    for (uint32_t i = doc->n; i-- > 0;) array_push(&stack, ((PropEntry){doc->parts[i], false}));
                } else {
                    array_push(&stack, ((PropEntry){doc->contents, false}));
                }
                break;
            case JSF_DOC_ALIGN:
            case JSF_DOC_INDENT:
            case JSF_DOC_INDENT_IF_BREAK:
            case JSF_DOC_LABEL:
            case JSF_DOC_LINE_SUFFIX:
                array_push(&stack, ((PropEntry){doc->contents, false}));
                break;
            default:
                break;
        }
    }
    array_free(&stack);
    array_free(&groups);
    intmap_free(&visited);
}

// mapDoc: fn maps each (already child-mapped) doc; NULL docs are mapped too.
typedef JsfDoc *(*MapFn)(JsfDocArena *a, JsfDoc *d, void *ctx);

typedef struct MapState {
    JsfDocArena *a;
    MapFn fn;
    void *ctx;
    IntMap mapped;  // doc -> JsfDoc *
} MapState;

static JsfDoc *copy_doc(JsfDocArena *a, const JsfDoc *doc) {
    JsfDoc *copy = new_doc(a, (JsfDocKind)doc->kind);
    *copy = *doc;
    return copy;
}

static JsfDoc *map_rec(MapState *st, JsfDoc *doc) {
    JsfDocArena *a = st->a;
    if (!doc) return st->fn(a, doc, st->ctx);
    JsfDoc **hit = (JsfDoc **)intmap_get(&st->mapped, (uint64_t)(uintptr_t)doc);
    if (hit) return *hit;
    JsfDoc *result = NULL;
    switch ((JsfDocKind)doc->kind) {
        case JSF_DOC_ARRAY:
        case JSF_DOC_FILL: {
            JsfParts parts = {NULL, 0, 0};
            if (doc->n) {
                parts.items = alloc_parts(a, doc->n);
                parts.len = parts.cap = doc->n;
            }
            for (uint32_t i = 0; i < doc->n; i++) parts.items[i] = map_rec(st, doc->parts[i]);
            JsfDoc *copy = doc->kind == JSF_DOC_ARRAY ? jdoc_cat_parts(a, &parts) : jdoc_fill(a, &parts);
            result = st->fn(a, copy, st->ctx);
            break;
        }
        case JSF_DOC_IF_BREAK: {
            JsfDoc *b = map_rec(st, doc->contents);
            JsfDoc *f = map_rec(st, doc->flat);
            JsfDoc *copy = copy_doc(a, doc);
            copy->contents = b;
            copy->flat = f;
            result = st->fn(a, copy, st->ctx);
            break;
        }
        case JSF_DOC_GROUP: {
            JsfDoc *copy = copy_doc(a, doc);
            if (doc->expanded) {
                copy->parts = alloc_parts(a, doc->n);
                for (uint32_t i = 0; i < doc->n; i++) copy->parts[i] = map_rec(st, doc->parts[i]);
                copy->contents = doc->n ? copy->parts[0] : NULL;
            } else {
                copy->contents = map_rec(st, doc->contents);
            }
            result = st->fn(a, copy, st->ctx);
            break;
        }
        case JSF_DOC_ALIGN:
        case JSF_DOC_INDENT:
        case JSF_DOC_INDENT_IF_BREAK:
        case JSF_DOC_LABEL:
        case JSF_DOC_LINE_SUFFIX: {
            JsfDoc *c = map_rec(st, doc->contents);
            JsfDoc *copy = copy_doc(a, doc);
            copy->contents = c;
            if (doc->kind == JSF_DOC_INDENT_IF_BREAK) copy->flat = NULL;  // cached indent()
            result = st->fn(a, copy, st->ctx);
            break;
        }
        default:
            result = st->fn(a, doc, st->ctx);
            break;
    }
    *(JsfDoc **)intmap_put(&st->mapped, (uint64_t)(uintptr_t)doc, NULL) = result;
    return result;
}

static JsfDoc *map_doc(JsfDocArena *a, JsfDoc *root, MapFn fn, void *ctx) {
    if (!root || root->kind == JSF_DOC_STRING) return fn(a, root, ctx);
    MapState st;
    st.a = a;
    st.fn = fn;
    st.ctx = ctx;
    intmap_init(&st.mapped, sizeof(JsfDoc *));
    JsfDoc *result = map_rec(&st, root);
    intmap_free(&st.mapped);
    return result;
}

static JsfDoc *remove_lines_fn(JsfDocArena *a, JsfDoc *d, void *ctx) {
    (void)ctx;
    if (!d) return d;
    if (d->kind == JSF_DOC_LINE && !d->hard) return d->soft ? NULL : jdoc_cstr(a, " ");
    if (d->kind == JSF_DOC_IF_BREAK) return d->flat;
    return d;
}

JsfDoc *jdoc_remove_lines(JsfDocArena *a, JsfDoc *doc) { return map_doc(a, doc, remove_lines_fn, NULL); }

static JsfDoc *clean_doc_fn(JsfDocArena *a, JsfDoc *d, void *ctx) {
    (void)ctx;
    if (!d) return d;
    switch ((JsfDocKind)d->kind) {
        case JSF_DOC_FILL: {
            bool all_empty = true;
            for (uint32_t i = 0; i < d->n; i++) {
                if (d->parts[i]) all_empty = false;
            }
            if (all_empty) return NULL;
            break;
        }
        case JSF_DOC_GROUP:
            if (!d->contents && !d->id && !d->brk && !d->expanded) return NULL;
            if (d->contents && d->contents->kind == JSF_DOC_GROUP && d->contents->id == d->id &&
                d->contents->brk == d->brk && !d->expanded && !d->contents->expanded) {
                return d->contents;
            }
            break;
        case JSF_DOC_ALIGN:
        case JSF_DOC_INDENT:
        case JSF_DOC_INDENT_IF_BREAK:
        case JSF_DOC_LINE_SUFFIX:
            if (!d->contents) return NULL;
            break;
        case JSF_DOC_IF_BREAK:
            if (!d->flat && !d->contents) return NULL;
            break;
        case JSF_DOC_ARRAY: {
            JsfParts parts = {NULL, 0, 0};
            for (uint32_t i = 0; i < d->n; i++) {
                JsfDoc *part = d->parts[i];
                if (!part) continue;
                JsfDoc *first = part;
                JsfDoc **rest = NULL;
                uint32_t nrest = 0;
                if (part->kind == JSF_DOC_ARRAY) {
                    if (part->n == 0) continue;  // [currentPart] = [] -> undefined, skipped below
                    first = part->parts[0];
                    rest = part->parts + 1;
                    nrest = part->n - 1;
                }
                JsfDoc *back = parts.len ? parts.items[parts.len - 1] : NULL;
                if (first && first->kind == JSF_DOC_STRING && parts.len && back && back->kind == JSF_DOC_STRING) {
                    const size_t len = back->str.len + first->str.len;
                    char *joined = (char *)arena_alloc(&a->mem, len + 1);
                    if (back->str.len) memcpy(joined, back->str.ptr, back->str.len);
                    if (first->str.len) memcpy(joined + back->str.len, first->str.ptr, first->str.len);
                    joined[len] = '\0';
                    parts.items[parts.len - 1] = jdoc_str(a, sv_make(joined, len));  // Own(a + b)
                } else {
                    jdoc_push(a, &parts, first);
                }
                for (uint32_t k = 0; k < nrest; k++) jdoc_push(a, &parts, rest[k]);
            }
            if (parts.len == 0) return NULL;
            if (parts.len == 1) return parts.items[0];
            return jdoc_cat_parts(a, &parts);
        }
        default:
            break;
    }
    return d;
}

JsfDoc *jdoc_clean_doc(JsfDocArena *a, JsfDoc *doc) { return map_doc(a, doc, clean_doc_fn, NULL); }

static JsfDoc *strip_trailing_hardline_from_doc(JsfDocArena *a, JsfDoc *doc);

static JsfParts strip_trailing_hardline_from_parts(JsfDocArena *a, JsfDoc **src, uint32_t count) {
    JsfParts parts = jdoc_parts_of(a, src, count);
    while (parts.len >= 2 && parts.items[parts.len - 2] && parts.items[parts.len - 2]->kind == JSF_DOC_LINE &&
           parts.items[parts.len - 1] && parts.items[parts.len - 1]->kind == JSF_DOC_BREAK_PARENT) {
        parts.len -= 2;
    }
    if (parts.len) parts.items[parts.len - 1] = strip_trailing_hardline_from_doc(a, parts.items[parts.len - 1]);
    return parts;
}

static JsfDoc *strip_trailing_hardline_from_doc(JsfDocArena *a, JsfDoc *doc) {
    if (!doc) return doc;
    switch ((JsfDocKind)doc->kind) {
        case JSF_DOC_INDENT:
        case JSF_DOC_INDENT_IF_BREAK:
        case JSF_DOC_GROUP:
        case JSF_DOC_LINE_SUFFIX:
        case JSF_DOC_LABEL: {
            JsfDoc *copy = copy_doc(a, doc);
            copy->contents = strip_trailing_hardline_from_doc(a, doc->contents);
            if (doc->kind == JSF_DOC_INDENT_IF_BREAK) copy->flat = NULL;
            return copy;
        }
        case JSF_DOC_IF_BREAK: {
            JsfDoc *copy = copy_doc(a, doc);
            copy->contents = strip_trailing_hardline_from_doc(a, doc->contents);
            copy->flat = strip_trailing_hardline_from_doc(a, doc->flat);
            return copy;
        }
        case JSF_DOC_FILL: {
            JsfParts parts = strip_trailing_hardline_from_parts(a, doc->parts, doc->n);
            return jdoc_fill(a, &parts);
        }
        case JSF_DOC_ARRAY: {
            JsfParts parts = strip_trailing_hardline_from_parts(a, doc->parts, doc->n);
            return jdoc_cat_parts(a, &parts);
        }
        case JSF_DOC_STRING: {
            StrView s = doc->str;
            while (s.len && (s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\r')) s.len--;
            return s.len == doc->str.len ? doc : jdoc_str(a, s);
        }
        default:
            return doc;
    }
}

JsfDoc *jdoc_strip_trailing_hardline(JsfDocArena *a, JsfDoc *doc) {
    return strip_trailing_hardline_from_doc(a, jdoc_clean_doc(a, doc));
}

JsfDoc *jdoc_replace_end_of_line(JsfDocArena *a, StrView text) {
    JsfParts pieces = {NULL, 0, 0};
    size_t start = 0;
    while (true) {
        const size_t nl = sv_find_char(text, '\n', start);
        if (nl == SV_NPOS) {
            jdoc_push(a, &pieces, jdoc_str(a, sv_tail(text, start)));
            break;
        }
        jdoc_push(a, &pieces, jdoc_str(a, sv_make(text.ptr + start, nl - start)));
        start = nl + 1;
    }
    return jdoc_join(a, a->literalline, &pieces);
}

static JsfDoc *replace_eol_fn(JsfDocArena *a, JsfDoc *d, void *ctx) {
    (void)ctx;
    if (!d) return jdoc_replace_end_of_line(a, sv_make("", 0));
    if (d->kind == JSF_DOC_STRING) return jdoc_replace_end_of_line(a, d->str);
    return d;
}

JsfDoc *jdoc_replace_end_of_line_doc(JsfDocArena *a, JsfDoc *doc) {
    return map_doc(a, doc, replace_eol_fn, NULL);
}

// ---------------------------------------------------------------- string width

typedef struct WideRange {
    uint32_t lo, hi;
} WideRange;

// get-east-asian-width's isWide || isFullWidth, as code point ranges
// (generated from the copy bundled in prettier 3.6.2's doc.mjs).
static const WideRange kWide[] = {
    {0x1100,0x115f}, {0x231a,0x231b}, {0x2329,0x232a}, {0x23e9,0x23ec}, {0x23f0,0x23f0}, {0x23f3,0x23f3},
    {0x25fd,0x25fe}, {0x2614,0x2615}, {0x2630,0x2637}, {0x2648,0x2653}, {0x267f,0x267f}, {0x268a,0x268f},
    {0x2693,0x2693}, {0x26a1,0x26a1}, {0x26aa,0x26ab}, {0x26bd,0x26be}, {0x26c4,0x26c5}, {0x26ce,0x26ce},
    {0x26d4,0x26d4}, {0x26ea,0x26ea}, {0x26f2,0x26f3}, {0x26f5,0x26f5}, {0x26fa,0x26fa}, {0x26fd,0x26fd},
    {0x2705,0x2705}, {0x270a,0x270b}, {0x2728,0x2728}, {0x274c,0x274c}, {0x274e,0x274e}, {0x2753,0x2755},
    {0x2757,0x2757}, {0x2795,0x2797}, {0x27b0,0x27b0}, {0x27bf,0x27bf}, {0x2b1b,0x2b1c}, {0x2b50,0x2b50},
    {0x2b55,0x2b55}, {0x2e80,0x2e99}, {0x2e9b,0x2ef3}, {0x2f00,0x2fd5}, {0x2ff0,0x303e}, {0x3041,0x3096},
    {0x3099,0x30ff}, {0x3105,0x312f}, {0x3131,0x318e}, {0x3190,0x31e5}, {0x31ef,0x321e}, {0x3220,0x3247},
    {0x3250,0xa48c}, {0xa490,0xa4c6}, {0xa960,0xa97c}, {0xac00,0xd7a3}, {0xf900,0xfaff}, {0xfe10,0xfe19},
    {0xfe30,0xfe52}, {0xfe54,0xfe66}, {0xfe68,0xfe6b}, {0xff01,0xff60}, {0xffe0,0xffe6}, {0x16fe0,0x16fe4},
    {0x16ff0,0x16ff1}, {0x17000,0x187f7}, {0x18800,0x18cd5}, {0x18cff,0x18d08}, {0x1aff0,0x1aff3}, {0x1aff5,0x1affb},
    {0x1affd,0x1affe}, {0x1b000,0x1b122}, {0x1b132,0x1b132}, {0x1b150,0x1b152}, {0x1b155,0x1b155}, {0x1b164,0x1b167},
    {0x1b170,0x1b2fb}, {0x1d300,0x1d356}, {0x1d360,0x1d376}, {0x1f004,0x1f004}, {0x1f0cf,0x1f0cf}, {0x1f18e,0x1f18e},
    {0x1f191,0x1f19a}, {0x1f200,0x1f202}, {0x1f210,0x1f23b}, {0x1f240,0x1f248}, {0x1f250,0x1f251}, {0x1f260,0x1f265},
    {0x1f300,0x1f320}, {0x1f32d,0x1f335}, {0x1f337,0x1f37c}, {0x1f37e,0x1f393}, {0x1f3a0,0x1f3ca}, {0x1f3cf,0x1f3d3},
    {0x1f3e0,0x1f3f0}, {0x1f3f4,0x1f3f4}, {0x1f3f8,0x1f43e}, {0x1f440,0x1f440}, {0x1f442,0x1f4fc}, {0x1f4ff,0x1f53d},
    {0x1f54b,0x1f54e}, {0x1f550,0x1f567}, {0x1f57a,0x1f57a}, {0x1f595,0x1f596}, {0x1f5a4,0x1f5a4}, {0x1f5fb,0x1f64f},
    {0x1f680,0x1f6c5}, {0x1f6cc,0x1f6cc}, {0x1f6d0,0x1f6d2}, {0x1f6d5,0x1f6d7}, {0x1f6dc,0x1f6df}, {0x1f6eb,0x1f6ec},
    {0x1f6f4,0x1f6fc}, {0x1f7e0,0x1f7eb}, {0x1f7f0,0x1f7f0}, {0x1f90c,0x1f93a}, {0x1f93c,0x1f945}, {0x1f947,0x1f9ff},
    {0x1fa70,0x1fa7c}, {0x1fa80,0x1fa89}, {0x1fa8f,0x1fac6}, {0x1face,0x1fadc}, {0x1fadf,0x1fae9}, {0x1faf0,0x1faf8},
    {0x20000,0x2fffd}, {0x30000,0x3fffd},
};

static bool is_wide(uint32_t cp) {
    size_t lo = 0, hi = sizeof(kWide) / sizeof(kWide[0]);
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (cp < kWide[mid].lo) {
            hi = mid;
        } else if (cp > kWide[mid].hi) {
            lo = mid + 1;
        } else {
            return true;
        }
    }
    return false;
}

static uint32_t utf8_cont(StrView s, size_t i, size_t k) {
    return i + k < s.len ? ((uint32_t)(unsigned char)s.ptr[i + k] & 0x3Fu) : 0u;
}

static uint32_t decode_utf8(StrView s, size_t *pi) {
    const size_t i = *pi;
    const uint32_t b0 = (unsigned char)s.ptr[i];
    if (b0 < 0x80) {
        *pi = i + 1;
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0) {
        const uint32_t cp = ((b0 & 0x1Fu) << 6) | utf8_cont(s, i, 1);
        *pi = i + 2;
        return cp;
    }
    if ((b0 & 0xF0) == 0xE0) {
        const uint32_t cp = ((b0 & 0x0Fu) << 12) | (utf8_cont(s, i, 1) << 6) | utf8_cont(s, i, 2);
        *pi = i + 3;
        return cp;
    }
    const uint32_t cp =
        ((b0 & 0x07u) << 18) | (utf8_cont(s, i, 1) << 12) | (utf8_cont(s, i, 2) << 6) | utf8_cont(s, i, 3);
    *pi = i + 4;
    return cp;
}

static bool is_emoji_base(uint32_t cp) {
    return (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0x2B00 && cp <= 0x2BFF);
}

int jdoc_string_width(StrView s) {
    bool ascii = true;
    for (size_t k = 0; k < s.len; k++) {
        const unsigned char u = (unsigned char)s.ptr[k];
        if (u < 0x20 || u > 0x7F) {
            ascii = false;
            break;
        }
    }
    if (ascii) return (int)s.len;
    int width = 0;
    size_t i = 0;
    bool in_emoji = false;  // emoji-regex: a ZWJ sequence or modified emoji counts as one 2-wide unit
    while (i < s.len) {
        const uint32_t cp = decode_utf8(s, &i);
        if (cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F)) continue;
        if (cp >= 0x300 && cp <= 0x36F) continue;
        if (in_emoji && (cp == 0x200D || cp == 0xFE0F || (cp >= 0x1F3FB && cp <= 0x1F3FF))) {
            if (cp == 0x200D && i < s.len) {
                size_t j = i;
                const uint32_t next = decode_utf8(s, &j);
                if (is_emoji_base(next)) i = j;
            }
            continue;
        }
        if (is_emoji_base(cp) && (is_wide(cp) || (i < s.len && (unsigned char)s.ptr[i] == 0xEF))) {
            // a wide pictograph, or a text-default one followed by U+FE0F
            width += 2;
            in_emoji = true;
            continue;
        }
        in_emoji = false;
        width += is_wide(cp) ? 2 : 1;
    }
    return width;
}

size_t jdoc_utf16_length(StrView s) {
    size_t n = 0;
    for (size_t k = 0; k < s.len; k++) {
        const unsigned char u = (unsigned char)s.ptr[k];
        if ((u & 0xC0) != 0x80) n += (u >= 0xF0) ? 2 : 1;
    }
    return n;
}

// ---------------------------------------------------------------- printer

void jdoc_print_options_init(JsfPrintOptions *o) {
    o->width = 80;
    o->tab_width = 2;
    o->use_tabs = false;
    o->work = NULL;
    o->work_limit = UINT64_MAX;
}

enum { kModeNone = 0, kModeBreak = 1, kModeFlat = 2 };

typedef struct IndPart {
    uint8_t type;  // 0 indent, 1 stringAlign, 2 numberAlign
    int n;
    StrView s;
} IndPart;

typedef struct Ind Ind;
struct Ind {
    StrView value;
    int length;
    const IndPart *queue;
    size_t qlen;
    const Ind *root;
    const Ind *indent_child;  // MakeIndent's cache (C++: mutable)
};

typedef struct Cmd {
    const Ind *ind;
    uint8_t mode;
    JsfDoc *doc;
    uint32_t fill_off;
} Cmd;

typedef ARRAY(Cmd) CmdArray;

typedef struct LinePrinter {
    JsfDocArena *arena;
    const JsfPrintOptions *opts;
    Arena mem;  // Inds, their queues and values
    const Ind *root_ind;
    ARRAY(uint8_t) group_mode;  // indexed by JsfGroupId
    Str scratch;                // GenerateInd's value being built
    CmdArray fits_cmds;         // Fits' stack
    Str fits_out;               // Fits' text (only Trim reads it)
    bool failed;                // the work budget ran out (BudgetExceeded)
} LinePrinter;

static Cmd make_cmd(const Ind *ind, uint8_t mode, JsfDoc *doc, uint32_t fill_off) {
    Cmd c;
    c.ind = ind;
    c.mode = mode;
    c.doc = doc;
    c.fill_off = fill_off;
    return c;
}

static Ind *new_ind(LinePrinter *p) { return (Ind *)arena_calloc(&p->mem, 1, sizeof(Ind)); }

static void ind_add_tabs(LinePrinter *p, Ind *out, int count) {
    for (int i = 0; i < count; i++) str_push(&p->scratch, '\t');
    out->length += p->opts->tab_width * count;
}

static void ind_add_spaces(LinePrinter *p, Ind *out, int count) {
    for (int i = 0; i < count; i++) str_push(&p->scratch, ' ');
    out->length += count;
}

static const Ind *generate_ind(LinePrinter *p, const Ind *ind, IndPart part, bool dedent) {
    Ind *out = new_ind(p);
    out->root = ind->root;
    size_t qlen = ind->qlen;
    IndPart *queue = (IndPart *)arena_alloc(&p->mem, xmul(qlen + 1, sizeof(IndPart)));
    if (qlen) memcpy(queue, ind->queue, qlen * sizeof(IndPart));
    if (dedent) {
        if (qlen) qlen--;
    } else {
        queue[qlen++] = part;
    }
    out->queue = queue;
    out->qlen = qlen;
    str_clear(&p->scratch);
    int last_tabs = 0, last_spaces = 0;
    for (size_t k = 0; k < qlen; k++) {
        const IndPart *q = &queue[k];
        switch (q->type) {
            case 0:
            case 1:
                // flush
                if (p->opts->use_tabs) {
                    if (last_tabs > 0) ind_add_tabs(p, out, last_tabs);
                } else {
                    if (last_spaces > 0) ind_add_spaces(p, out, last_spaces);
                }
                last_tabs = last_spaces = 0;
                if (q->type == 0) {
                    if (p->opts->use_tabs) {
                        ind_add_tabs(p, out, 1);
                    } else {
                        ind_add_spaces(p, out, p->opts->tab_width);
                    }
                } else {
                    str_append(&p->scratch, q->s);
                    out->length += (int)q->s.len;
                }
                break;
            default:
                last_tabs += 1;
                last_spaces += q->n;
                break;
        }
    }
    // flush_spaces
    if (last_spaces > 0) ind_add_spaces(p, out, last_spaces);
    out->value = sv_make(arena_strndup(&p->mem, p->scratch.ptr ? p->scratch.ptr : "", p->scratch.len), p->scratch.len);
    return out;
}

static const Ind *make_indent(LinePrinter *p, const Ind *ind) {
    if (!ind->indent_child) {
        const Ind *child = generate_ind(p, ind, (IndPart){0, 0, {NULL, 0}}, false);
        ((Ind *)ind)->indent_child = child;  // every Ind is allocated (non-const) by this printer
    }
    return ind->indent_child;
}

static const Ind *make_align(LinePrinter *p, const Ind *ind, const JsfDoc *doc) {
    switch ((JsfAlignKind)doc->align_kind) {
        case JSF_ALIGN_DEDENT_TO_ROOT:
            return ind->root ? ind->root : p->root_ind;
        case JSF_ALIGN_DEDENT:
            return generate_ind(p, ind, (IndPart){0, 0, {NULL, 0}}, true);
        case JSF_ALIGN_ROOT: {
            Ind *copy = new_ind(p);
            *copy = *ind;
            copy->root = ind;
            copy->indent_child = NULL;
            return copy;
        }
        case JSF_ALIGN_TEXT:
            if (doc->str.len == 0) return ind;
            return generate_ind(p, ind, (IndPart){1, 0, doc->str}, false);
        case JSF_ALIGN_WIDTH:
            if (doc->align_n == 0) return ind;
            if (doc->align_n < 0) return generate_ind(p, ind, (IndPart){0, 0, {NULL, 0}}, true);
            return generate_ind(p, ind, (IndPart){2, doc->align_n, {NULL, 0}}, false);
    }
    return ind;
}

// Trims trailing spaces and tabs from `out` (not below `base`); returns how many.
static int trim_out(Str *out, size_t base) {
    size_t k = out->len;
    while (k > base && (out->ptr[k - 1] == ' ' || out->ptr[k - 1] == '\t')) k--;
    const int count = (int)(out->len - k);
    str_truncate(out, k);
    return count;
}

// False once the work budget is spent (the C++ threw BudgetExceeded).
static bool step(LinePrinter *p) {
    if (p->opts->work && ++*p->opts->work > p->opts->work_limit) {
        p->failed = true;
        return false;
    }
    return true;
}

static JsfDoc *indent_of(LinePrinter *p, JsfDoc *iib) {
    // indent(doc.contents) for an indentIfBreak, created once.
    if (!iib->flat) iib->flat = jdoc_indent(p->arena, iib->contents);
    return iib->flat;
}

static uint8_t group_mode_of(const LinePrinter *p, JsfGroupId id) {
    return id < p->group_mode.len ? p->group_mode.items[id] : (uint8_t)kModeNone;
}

static bool fits(LinePrinter *p, Cmd next, const Cmd *rest, size_t rest_len, int64_t width, bool has_line_suffix,
                 bool must_be_flat) {
    if (p->opts->width < 0) return true;
    size_t rest_idx = rest_len;
    CmdArray *cmds = &p->fits_cmds;
    array_clear(cmds);
    array_push(cmds, next);
    Str *out = &p->fits_out;
    str_clear(out);
    while (width >= 0) {
        if (cmds->len == 0) {
            if (rest_idx == 0) return true;
            array_push(cmds, rest[--rest_idx]);
            continue;
        }
        if (!step(p)) return false;
        const Cmd cmd = array_pop(cmds);
        JsfDoc *doc = cmd.doc;
        if (!doc) continue;
        switch ((JsfDocKind)doc->kind) {
            case JSF_DOC_STRING:
                str_append(out, doc->str);
                width -= jdoc_string_width(doc->str);
                break;
            case JSF_DOC_ARRAY:
            case JSF_DOC_FILL: {
                const uint32_t end = doc->kind == JSF_DOC_FILL ? cmd.fill_off : 0;
                for (uint32_t i = doc->n; i-- > end;) array_push(cmds, make_cmd(cmd.ind, cmd.mode, doc->parts[i], 0));
                break;
            }
            case JSF_DOC_INDENT:
            case JSF_DOC_ALIGN:
            case JSF_DOC_INDENT_IF_BREAK:
            case JSF_DOC_LABEL:
                array_push(cmds, make_cmd(cmd.ind, cmd.mode, doc->contents, 0));
                break;
            case JSF_DOC_TRIM:
                width += trim_out(out, 0);
                break;
            case JSF_DOC_GROUP: {
                if (must_be_flat && doc->brk) return false;
                const uint8_t group_mode = doc->brk ? (uint8_t)kModeBreak : cmd.mode;
                JsfDoc *contents = doc->expanded && group_mode == kModeBreak
                                       ? (doc->n ? doc->parts[doc->n - 1] : NULL)
                                       : doc->contents;
                array_push(cmds, make_cmd(cmd.ind, group_mode, contents, 0));
                break;
            }
            case JSF_DOC_IF_BREAK: {
                uint8_t group_mode = cmd.mode;
                if (doc->id) {
                    group_mode = group_mode_of(p, doc->id);
                    if (group_mode == kModeNone) group_mode = kModeFlat;
                }
                JsfDoc *contents = group_mode == kModeBreak ? doc->contents : doc->flat;
                if (contents) array_push(cmds, make_cmd(cmd.ind, cmd.mode, contents, 0));
                break;
            }
            case JSF_DOC_LINE:
                if (cmd.mode == kModeBreak || doc->hard) return true;
                if (!doc->soft) {
                    str_push(out, ' ');
                    width--;
                }
                break;
            case JSF_DOC_LINE_SUFFIX:
                has_line_suffix = true;
                break;
            case JSF_DOC_LINE_SUFFIX_BOUNDARY:
                if (has_line_suffix) return false;
                break;
            case JSF_DOC_BREAK_PARENT:
                break;
        }
    }
    return false;
}

static void set_group_mode(LinePrinter *p, JsfGroupId id, uint8_t m) {
    if (id >= p->group_mode.len) array_resize(&p->group_mode, (size_t)id + 1);  // new entries kModeNone (0)
    p->group_mode.items[id] = m;
}

static bool line_print(LinePrinter *p, JsfDoc *root, Str *out) {
    const int64_t width = p->opts->width;
    const size_t base = out->len;
    int64_t pos = 0;
    CmdArray cmds = ARRAY_INIT;
    array_push(&cmds, make_cmd(p->root_ind, kModeBreak, root, 0));
    bool should_remeasure = false;
    CmdArray line_suffix = ARRAY_INIT;
    bool ok = true;

    jdoc_propagate_breaks(p->arena, root);

    while (cmds.len) {
        if (p->failed || p->arena->exceeded || !step(p)) {
            ok = false;
            break;
        }
        const Cmd cmd = array_pop(&cmds);
        JsfDoc *doc = cmd.doc;
        const Ind *ind = cmd.ind;
        const uint8_t mode = cmd.mode;
        if (doc) {
            switch ((JsfDocKind)doc->kind) {
                case JSF_DOC_STRING:
                    str_append(out, doc->str);
                    if (cmds.len) pos += jdoc_string_width(doc->str);
                    break;
                case JSF_DOC_ARRAY:
                    for (uint32_t i = doc->n; i-- > 0;) array_push(&cmds, make_cmd(ind, mode, doc->parts[i], 0));
                    break;
                case JSF_DOC_INDENT:
                    array_push(&cmds, make_cmd(make_indent(p, ind), mode, doc->contents, 0));
                    break;
                case JSF_DOC_ALIGN:
                    array_push(&cmds, make_cmd(make_align(p, ind, doc), mode, doc->contents, 0));
                    break;
                case JSF_DOC_TRIM:
                    pos -= trim_out(out, base);
                    break;
                case JSF_DOC_GROUP: {
                    bool handled = false;
                    if (mode == kModeFlat && !should_remeasure) {
                        array_push(&cmds, make_cmd(ind, doc->brk ? (uint8_t)kModeBreak : (uint8_t)kModeFlat,
                                                   doc->contents, 0));
                        handled = true;
                    }
                    if (!handled) {
                        should_remeasure = false;
                        const Cmd next = make_cmd(ind, kModeFlat, doc->contents, 0);
                        const int64_t rem = width - pos;
                        const bool has_line_suffix = line_suffix.len != 0;
                        if (!doc->brk && fits(p, next, cmds.items, cmds.len, rem, has_line_suffix, false)) {
                            array_push(&cmds, next);
                        } else if (doc->expanded) {
                            JsfDoc *most_expanded = doc->n ? doc->parts[doc->n - 1] : NULL;
                            if (doc->brk) {
                                array_push(&cmds, make_cmd(ind, kModeBreak, most_expanded, 0));
                            } else {
                                for (uint32_t i = 1; i < doc->n + 1; i++) {
                                    if (i >= doc->n) {
                                        array_push(&cmds, make_cmd(ind, kModeBreak, most_expanded, 0));
                                        break;
                                    }
                                    const Cmd state = make_cmd(ind, kModeFlat, doc->parts[i], 0);
                                    if (fits(p, state, cmds.items, cmds.len, rem, has_line_suffix, false)) {
                                        array_push(&cmds, state);
                                        break;
                                    }
                                }
                            }
                        } else {
                            array_push(&cmds, make_cmd(ind, kModeBreak, doc->contents, 0));
                        }
                    }
                    // (The C++ read cmds.back() here even when nothing was pushed: an
                    // expanded group with no states; with cmds empty that was UB.)
                    if (doc->id && cmds.len) set_group_mode(p, doc->id, cmds.items[cmds.len - 1].mode);
                    break;
                }
                case JSF_DOC_FILL: {
                    const int64_t rem = width - pos;
                    const uint32_t offset = cmd.fill_off;
                    if (doc->n <= offset) break;
                    const uint32_t length = doc->n - offset;
                    JsfDoc *content = doc->parts[offset];
                    const Cmd content_flat = make_cmd(ind, kModeFlat, content, 0);
                    const Cmd content_break = make_cmd(ind, kModeBreak, content, 0);
                    const bool content_fits = fits(p, content_flat, NULL, 0, rem, line_suffix.len != 0, true);
                    if (length == 1) {
                        array_push(&cmds, content_fits ? content_flat : content_break);
                        break;
                    }
                    JsfDoc *whitespace = doc->parts[offset + 1];
                    const Cmd ws_flat = make_cmd(ind, kModeFlat, whitespace, 0);
                    const Cmd ws_break = make_cmd(ind, kModeBreak, whitespace, 0);
                    if (length == 2) {
                        if (content_fits) {
                            array_push(&cmds, ws_flat);
                            array_push(&cmds, content_flat);
                        } else {
                            array_push(&cmds, ws_break);
                            array_push(&cmds, content_break);
                        }
                        break;
                    }
                    JsfDoc *second = doc->parts[offset + 2];
                    const Cmd remaining = make_cmd(ind, mode, doc, offset + 2);
                    JsfDoc *pair = jdoc_cat(p->arena, 3, content, whitespace, second);
                    const Cmd pair_flat = make_cmd(ind, kModeFlat, pair, 0);
                    const bool pair_fits = fits(p, pair_flat, NULL, 0, rem, line_suffix.len != 0, true);
                    array_push(&cmds, remaining);
                    if (pair_fits) {
                        array_push(&cmds, ws_flat);
                        array_push(&cmds, content_flat);
                    } else if (content_fits) {
                        array_push(&cmds, ws_break);
                        array_push(&cmds, content_flat);
                    } else {
                        array_push(&cmds, ws_break);
                        array_push(&cmds, content_break);
                    }
                    break;
                }
                case JSF_DOC_IF_BREAK:
                case JSF_DOC_INDENT_IF_BREAK: {
                    const uint8_t group_mode = doc->id ? group_mode_of(p, doc->id) : mode;
                    if (group_mode == kModeBreak) {
                        JsfDoc *bc = doc->kind == JSF_DOC_IF_BREAK ? doc->contents
                                     : doc->negate                 ? doc->contents
                                                                   : indent_of(p, doc);
                        if (bc) array_push(&cmds, make_cmd(ind, mode, bc, 0));
                    }
                    if (group_mode == kModeFlat) {
                        JsfDoc *fc = doc->kind == JSF_DOC_IF_BREAK ? doc->flat
                                     : doc->negate                 ? indent_of(p, doc)
                                                                   : doc->contents;
                        if (fc) array_push(&cmds, make_cmd(ind, mode, fc, 0));
                    }
                    break;
                }
                case JSF_DOC_LINE_SUFFIX:
                    array_push(&line_suffix, make_cmd(ind, mode, doc->contents, 0));
                    break;
                case JSF_DOC_LINE_SUFFIX_BOUNDARY:
                    if (line_suffix.len) array_push(&cmds, make_cmd(ind, mode, p->arena->hardline_nobreak, 0));
                    break;
                case JSF_DOC_LINE: {
                    bool do_break = mode == kModeBreak;
                    if (mode == kModeFlat) {
                        if (!doc->hard) {
                            if (!doc->soft) {
                                str_push(out, ' ');
                                pos += 1;
                            }
                        } else {
                            should_remeasure = true;
                            do_break = true;
                        }
                    }
                    if (do_break) {
                        if (line_suffix.len) {
                            array_push(&cmds, make_cmd(ind, mode, doc, 0));
                            for (size_t k = line_suffix.len; k-- > 0;) array_push(&cmds, line_suffix.items[k]);
                            array_clear(&line_suffix);
                            break;
                        }
                        if (doc->literal) {
                            if (ind->root) {
                                str_push(out, '\n');
                                str_append(out, ind->root->value);
                                pos = ind->root->length;
                            } else {
                                str_push(out, '\n');
                                pos = 0;
                            }
                        } else {
                            pos -= trim_out(out, base);
                            str_push(out, '\n');
                            str_append(out, ind->value);
                            pos = ind->length;
                        }
                    }
                    break;
                }
                case JSF_DOC_LABEL:
                    array_push(&cmds, make_cmd(ind, mode, doc->contents, 0));
                    break;
                case JSF_DOC_BREAK_PARENT:
                    break;
            }
        }
        if (cmds.len == 0 && line_suffix.len) {
            for (size_t k = line_suffix.len; k-- > 0;) array_push(&cmds, line_suffix.items[k]);
            array_clear(&line_suffix);
        }
    }
    if (p->failed || p->arena->exceeded) ok = false;
    array_free(&cmds);
    array_free(&line_suffix);
    return ok;
}

bool jdoc_print_doc_to_string(JsfDocArena *a, JsfDoc *doc, const JsfPrintOptions *opts, Str *out) {
    LinePrinter p;
    p.arena = a;
    p.opts = opts;
    arena_init(&p.mem);
    p.root_ind = new_ind(&p);
    p.group_mode.items = NULL;
    p.group_mode.len = p.group_mode.cap = 0;
    str_init(&p.scratch);
    p.fits_cmds.items = NULL;
    p.fits_cmds.len = p.fits_cmds.cap = 0;
    str_init(&p.fits_out);
    p.failed = false;
    const bool ok = line_print(&p, doc, out);
    arena_free(&p.mem);
    array_free(&p.group_mode);
    str_free(&p.scratch);
    array_free(&p.fits_cmds);
    str_free(&p.fits_out);
    return ok;
}
