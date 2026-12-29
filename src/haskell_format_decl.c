// The Haskell formatter's module, imports and declarations: ormolu's
// Printer/Meat/Module.hs, ImportExport.hs, Imports.hs (sorting and merging),
// Pragma.hs and Declaration*.hs over tree-sitter-haskell nodes.
#include "haskell_format_internal.h"

#include <stdlib.h>
#include <string.h>

typedef ARRAY(TSNode) Nodes;

static void nodes_named(TSNode n, Nodes *out) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!hf_is_extra(c)) array_push(out, c);
    }
}

static void field_all(TSNode n, const char *field, Nodes *out) {
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        const char *f = ts_node_field_name_for_named_child(n, i);
        if (f && !strcmp(f, field)) array_push(out, ts_node_named_child(n, i));
    }
}

static bool has_anon(TSNode n, const char *tok) {
    for (uint32_t i = 0; i < ts_node_child_count(n); ++i) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c) && !strcmp(ts_node_type(c), tok)) return true;
    }
    return false;
}

static HfSpan span_union(HfSpan a, HfSpan b) {
    HfSpan r = a;
    if (b.start < r.start) {
        r.start = b.start;
        r.start_row = b.start_row;
        r.start_col = b.start_col;
    }
    if (b.end > r.end) {
        r.end = b.end;
        r.end_row = b.end_row;
        r.end_col = b.end_col;
    }
    return r;
}

// --- declaration items --------------------------------------------------------

typedef enum ItemKind {
    K_OTHER,
    K_SIG,
    K_DEFSIG,
    K_FUN,
    K_PRAGMA,
    K_DATA,
    K_CLASS,
    K_KINDSIG,
    K_FAMILY,
    K_SYN,
    K_SPLICE,
    K_PATSIG,
    K_PATTERN,
} ItemKind;

typedef struct Item {
    ItemKind kind;
    Nodes eqs;          // the node, or a function's equations
    HfComment *pragma;  // K_PRAGMA
    StrList names;
    HfSpan span;
} Item;

typedef ARRAY(Item) Items;

static void items_free(Items *items) {
    for (size_t i = 0; i < items->len; ++i) {
        array_free(&items->items[i].eqs);
        strlist_free(&items->items[i].names);
    }
    array_free(items);
}

static void add_name(const Hf *h, StrList *names, TSNode n) {
    if (ts_node_is_null(n)) return;
    StrView t = hf_text(h, n);
    // (+) and `f` name the same thing as + and f
    Str s = STR_INIT;
    for (size_t i = 0; i < t.len; ++i)
        if (t.ptr[i] != '(' && t.ptr[i] != ')' && t.ptr[i] != '`' && t.ptr[i] != ' ') str_push(&s, t.ptr[i]);
    strlist_push(names, str_view(&s));
    str_free(&s);
}

static void collect_vars(const Hf *h, TSNode n, StrList *names) {
    if (hf_is(n, "variable")) {
        add_name(h, names, n);
        return;
    }
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) collect_vars(h, ts_node_named_child(n, i), names);
}

static StrView fun_name(const Hf *h, TSNode n) {
    TSNode name = hf_field(n, "name");
    if (!ts_node_is_null(name)) return hf_text(h, name);
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (hf_is(c, "infix")) {
            TSNode op = hf_field(c, "operator");
            if (!ts_node_is_null(op)) return hf_text(h, op);
        }
    }
    return SV_LIT("");
}

static void pragma_names(StrView text, StrList *names) {
    // {-# INLINE [~1] foo #-} / {-# SPECIALIZE foo :: ... #-} / {-# DEPRECATED foo, bar "..." #-}
    StrView b = sv_trim(sv_sub(text, 3, text.len >= 6 ? text.len - 6 : 0));
    size_t i = 0;
    while (i < b.len && b.ptr[i] != ' ' && b.ptr[i] != '\n') ++i; // the pragma's name
    StrView kw = sv_sub(b, 0, i);
    if (sv_eq_cstr(kw, "MINIMAL") || sv_eq_cstr(kw, "COMPLETE") || sv_eq_cstr(kw, "RULES") || sv_eq_cstr(kw, "ANN"))
        return;
    for (;;) {
        while (i < b.len && (b.ptr[i] == ' ' || b.ptr[i] == '\n' || b.ptr[i] == ',')) ++i;
        if (i >= b.len) return;
        if (b.ptr[i] == '[') { // activation
            while (i < b.len && b.ptr[i] != ']') ++i;
            ++i;
            continue;
        }
        if (b.ptr[i] == '"' || b.ptr[i] == ':') return;
        size_t s = i;
        if (b.ptr[i] == '(') {
            while (i < b.len && b.ptr[i] != ')') ++i;
            if (i < b.len) ++i;
        } else {
            while (i < b.len && b.ptr[i] != ' ' && b.ptr[i] != '\n' && b.ptr[i] != ',') ++i;
        }
        Str s2 = STR_INIT;
        for (size_t k = s; k < i; ++k)
            if (b.ptr[k] != '(' && b.ptr[k] != ')') str_push(&s2, b.ptr[k]);
        if (s2.len && !sv_eq_cstr(str_view(&s2), "CONLIKE")) strlist_push(names, str_view(&s2));
        str_free(&s2);
        if (!sv_eq_cstr(kw, "DEPRECATED") && !sv_eq_cstr(kw, "WARNING")) {
            if (names->len) return;
        }
    }
}

static Item item_for(const Hf *h, TSNode n) {
    Item it = {0};
    array_push(&it.eqs, n);
    it.span = hf_span(n);
    const char *t = ts_node_type(n);
    if (!strcmp(t, "signature")) {
        it.kind = K_SIG;
        TSNode name = hf_field(n, "name");
        if (!ts_node_is_null(name)) add_name(h, &it.names, name);
        TSNode names = hf_field(n, "names");
        if (!ts_node_is_null(names)) {
            Nodes ns = ARRAY_INIT;
            nodes_named(names, &ns);
            for (size_t i = 0; i < ns.len; ++i) add_name(h, &it.names, ns.items[i]);
            array_free(&ns);
        }
    } else if (!strcmp(t, "default_signature")) {
        it.kind = K_DEFSIG;
        TSNode sig = hf_field(n, "signature");
        if (!ts_node_is_null(sig)) add_name(h, &it.names, hf_field(sig, "name"));
    } else if (!strcmp(t, "function")) {
        it.kind = K_FUN;
        StrView name = fun_name(h, n);
        if (name.len) strlist_push(&it.names, name);
    } else if (!strcmp(t, "bind")) {
        it.kind = K_FUN;
        TSNode name = hf_field(n, "name");
        if (!ts_node_is_null(name)) add_name(h, &it.names, name);
        else {
            TSNode p = hf_field(n, "pattern");
            if (!ts_node_is_null(p)) collect_vars(h, p, &it.names);
        }
    } else if (!strcmp(t, "data_type") || !strcmp(t, "newtype")) {
        it.kind = K_DATA;
        add_name(h, &it.names, hf_field(n, "name"));
    } else if (!strcmp(t, "class")) {
        it.kind = K_CLASS;
        add_name(h, &it.names, hf_field(n, "name"));
    } else if (!strcmp(t, "kind_signature")) {
        it.kind = K_KINDSIG;
        add_name(h, &it.names, hf_field(n, "name"));
    } else if (!strcmp(t, "type_family") || !strcmp(t, "data_family")) {
        it.kind = K_FAMILY;
        add_name(h, &it.names, hf_field(n, "name"));
    } else if (!strcmp(t, "type_synomym")) {
        it.kind = K_SYN;
        add_name(h, &it.names, hf_field(n, "name"));
    } else if (!strcmp(t, "top_splice")) {
        it.kind = K_SPLICE;
    } else if (!strcmp(t, "pattern_synonym")) {
        TSNode sig = ts_node_named_child(n, 0);
        if (hf_is(sig, "signature")) {
            it.kind = K_PATSIG;
            TSNode name = hf_field(sig, "name");
            if (!ts_node_is_null(name)) add_name(h, &it.names, name);
            TSNode names = hf_field(sig, "names");
            if (!ts_node_is_null(names)) {
                Nodes ns = ARRAY_INIT;
                nodes_named(names, &ns);
                for (size_t i = 0; i < ns.len; ++i) add_name(h, &it.names, ns.items[i]);
                array_free(&ns);
            }
        } else {
            it.kind = K_PATTERN;
            TSNode eq = sig;
            TSNode name = ts_node_is_null(eq) ? eq : hf_field(eq, "name");
            if (!ts_node_is_null(name)) add_name(h, &it.names, name);
        }
    }
    return it;
}

static bool intersects(const StrList *a, const StrList *b) {
    for (size_t i = 0; i < a->len; ++i)
        for (size_t j = 0; j < b->len; ++j)
            if (sv_eq(str_view(&a->items[i]), str_view(&b->items[j]))) return true;
    return false;
}

static bool grouped(const Item *x, const Item *y) {
    const ItemKind a = x->kind, b = y->kind;
    if ((a == K_SIG && (b == K_FUN || b == K_DEFSIG)) || (a == K_DEFSIG && (b == K_SIG || b == K_FUN)))
        return intersects(&x->names, &y->names);
    if (a == K_PRAGMA && (b == K_FUN || b == K_DATA || b == K_PRAGMA || b == K_SIG)) return intersects(&x->names, &y->names);
    if ((a == K_FUN || a == K_DATA || a == K_SIG) && b == K_PRAGMA) return intersects(&x->names, &y->names);
    if (a == K_PATSIG && b == K_PATTERN) return intersects(&x->names, &y->names);
    if (a == K_KINDSIG && (b == K_DATA || b == K_CLASS || b == K_FAMILY || b == K_SYN))
        return intersects(&x->names, &y->names);
    if (a == K_SPLICE && b == K_SPLICE) return y->span.start_row <= x->span.end_row + 1;
    return false;
}

// Items of a declaration list, with the declaration pragmas found among them
// (INLINE and friends are extras in tree-sitter-haskell: they come from the
// comment stream, by position) and a function's equations merged.
static void build_items(Hf *h, TSNode *decls, size_t count, uint32_t from, uint32_t to, Items *out) {
    Items raw = ARRAY_INIT;
    size_t ci = h->next_comment;
    for (size_t d = 0; d <= count; ++d) {
        const uint32_t limit = d < count ? ts_node_start_byte(decls[d]) : to;
        for (; ci < h->comments.len; ++ci) {
            HfComment *c = &h->comments.items[ci];
            if (c->start >= limit) break;
            if (c->start < from || c->lines.len == 0 || c->atoms_before || c->block != 2) continue;
            Item it = {0};
            it.kind = K_PRAGMA;
            it.pragma = c;
            it.span = (HfSpan){c->start_row, c->start_col, c->end_row, 0, c->start, c->end};
            Str joined = STR_INIT;
            for (size_t k = 0; k < c->lines.len; ++k) {
                if (k) str_push(&joined, ' ');
                str_append(&joined, str_view(&c->lines.items[k]));
            }
            pragma_names(str_view(&joined), &it.names);
            str_free(&joined);
            array_push(&raw, it);
        }
        if (d < count) array_push(&raw, item_for(h, decls[d]));
    }
    // merge consecutive equations of one function
    for (size_t i = 0; i < raw.len; ++i) {
        Item *it = &raw.items[i];
        if (out->len && it->kind == K_FUN && it->names.len == 1 && hf_is(it->eqs.items[0], "function")) {
            Item *prev = &out->items[out->len - 1];
            if (prev->kind == K_FUN && prev->names.len == 1 && hf_is(prev->eqs.items[0], "function") &&
                sv_eq(str_view(&prev->names.items[0]), str_view(&it->names.items[0]))) {
                array_push(&prev->eqs, it->eqs.items[0]);
                prev->span = span_union(prev->span, it->span);
                array_free(&it->eqs);
                strlist_free(&it->names);
                continue;
            }
        }
        array_push(out, *it);
    }
    array_free(&raw);
}

// --- pragmas as declarations --------------------------------------------------------

static void print_decl_pragma(Hf *h, HfComment *c) {
    hf_spit_preceding(h, c->start, c->start_row);
    for (size_t i = 0; i < c->lines.len; ++i) {
        if (i) hf_newline(h);
        hf_txt(h, str_view(&c->lines.items[i]));
    }
    strlist_free(&c->lines);
    h->mark = HF_MARK_NONE;
}

// --- functions and bindings ----------------------------------------------------------

static void matches_of(TSNode n, Nodes *out) { field_all(n, "match", out); }

static void print_equation(Hf *h, TSNode n) {
    HfLoc loc = hf_enter(h, n);
    TSNode name = hf_field(n, "name"), pats = hf_field(n, "patterns"), binds = hf_field(n, "binds");
    TSNode pattern = hf_field(n, "pattern");
    Nodes ms = ARRAY_INIT;
    matches_of(n, &ms);
    if (ms.len == 0 || !ts_node_is_null(hf_field(n, "implicit"))) {
        hf_verbatim(h, n);
        array_free(&ms);
        hf_leave(h, loc);
        return;
    }
    TSNode head_last;
    bool indent_body = false;
    int style = HF_STYLE_FUNCTION;
    if (!ts_node_is_null(name)) {
        Nodes ps = ARRAY_INIT;
        if (!ts_node_is_null(pats)) nodes_named(pats, &ps);
        HfSpan combined = hf_span(name);
        if (ps.len) combined = span_union(combined, hf_span(pats));
        indent_body = ps.len && combined.start_row != combined.end_row;
        const HfCtx c = hf_save(h);
        h->multiline = combined.start_row != combined.end_row;
        hf_name(h, name);
        if (ps.len) {
            hf_breakpoint(h);
            if (indent_body) h->indent += 2;
            hf_sitcc_begin(h);
            for (size_t i = 0; i < ps.len; ++i) {
                if (i) hf_breakpoint(h);
                const HfCtx c2 = hf_save(h);
                hf_sitcc_begin(h);
                hf_pat(h, ps.items[i]);
                hf_restore(h, c2);
            }
        }
        hf_restore(h, c);
        head_last = ps.len ? ps.items[ps.len - 1] : name;
        array_free(&ps);
    } else if (!ts_node_is_null(pattern)) {
        style = HF_STYLE_PATBIND;
        indent_body = !hf_one_line(pattern);
        hf_pat(h, pattern);
        head_last = pattern;
    } else {
        // an operator definition (x <+> y = ...) or a parenthesized head
        TSNode head = {0};
        for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
            TSNode c = ts_node_named_child(n, i);
            if (hf_is(c, "infix") || hf_is(c, "function_head_parens")) head = c;
        }
        if (ts_node_is_null(head) || !hf_one_line(head)) {
            hf_verbatim(h, n);
            array_free(&ms);
            hf_leave(h, loc);
            return;
        }
        if (hf_is(head, "infix")) {
            TSNode l = hf_field(head, "left_operand"), op = hf_field(head, "operator"), r = hf_field(head, "right_operand");
            if (ts_node_is_null(l) || ts_node_is_null(op) || ts_node_is_null(r)) {
                hf_verbatim(h, n);
                array_free(&ms);
                hf_leave(h, loc);
                return;
            }
            HfLoc hl = hf_enter(h, head);
            hf_pat(h, l);
            hf_space(h);
            HfLoc ol = hf_enter(h, op);
            if (hf_is(op, "infix_id")) {
                hf_txt_c(h, "`");
                hf_atom(h, hf_text(h, ts_node_named_child(op, 0)));
                hf_txt_c(h, "`");
            } else {
                hf_atom(h, hf_text(h, op));
            }
            hf_leave(h, ol);
            hf_space(h);
            hf_pat(h, r);
            hf_leave(h, hl);
        } else {
            hf_verbatim(h, head);
        }
        head_last = head;
    }
    const int saved = h->indent;
    if (indent_body) h->indent += 2;
    hf_match_rhs(h, head_last, ms.items, ms.len, binds, style);
    h->indent = saved;
    array_free(&ms);
    hf_leave(h, loc);
}

// --- signatures -------------------------------------------------------------------

static bool has_haddock_in(const Hf *h, TSNode n) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    for (size_t i = h->next_comment; i < h->comments.len; ++i) {
        const HfComment *c = &h->comments.items[i];
        if (c->start >= e) break;
        if (c->lines.len && c->start >= s && c->lines.len &&
            (sv_starts_with(str_view(&c->lines.items[0]), SV_LIT("-- |")) ||
             sv_starts_with(str_view(&c->lines.items[0]), SV_LIT("-- ^"))))
            return true;
    }
    return false;
}

static void print_type_ascription(Hf *h, TSNode type) {
    const int saved = hf_inci_begin(h);
    hf_space(h);
    hf_txt_c(h, "::");
    hf_breakpoint(h);
    hf_type(h, type);
    h->indent = saved;
}

static void print_signature(Hf *h, TSNode n) {
    TSNode name = hf_field(n, "name"), names = hf_field(n, "names"), type = hf_field(n, "type");
    if (ts_node_is_null(type) || (ts_node_is_null(name) && ts_node_is_null(names)) || has_haddock_in(h, type)) {
        hf_verbatim(h, n);
        return;
    }
    if (!ts_node_is_null(name)) {
        hf_name(h, name);
        print_type_ascription(h, type);
        return;
    }
    Nodes ns = ARRAY_INIT;
    nodes_named(names, &ns);
    if (ns.len == 0) {
        hf_verbatim(h, n);
        array_free(&ns);
        return;
    }
    hf_name(h, ns.items[0]);
    const int saved = hf_inci_begin(h);
    for (size_t i = 1; i < ns.len; ++i) {
        hf_txt_c(h, ",");
        hf_breakpoint(h);
        hf_name(h, ns.items[i]);
    }
    print_type_ascription(h, type);
    h->indent = saved;
    array_free(&ns);
}

// --- data declarations ---------------------------------------------------------------

static void print_tyvars(Hf *h, TSNode params) {
    Nodes ps = ARRAY_INIT;
    if (!ts_node_is_null(params)) nodes_named(params, &ps);
    if (ps.len) {
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        for (size_t i = 0; i < ps.len; ++i) {
            if (i) hf_breakpoint(h);
            const HfCtx c2 = hf_save(h);
            hf_sitcc_begin(h);
            hf_type(h, ps.items[i]);
            hf_restore(h, c2);
        }
        hf_restore(h, c);
        h->indent = saved;
    }
    array_free(&ps);
}

// name and type variables, ormolu's p_infixDefHelper for a prefix head
static void print_decl_head(Hf *h, TSNode name, TSNode params) {
    HfSpan s = hf_span(name);
    if (!ts_node_is_null(params)) s = span_union(s, hf_span(params));
    const HfCtx c = hf_save(h);
    h->multiline = s.start_row != s.end_row;
    hf_name(h, name);
    print_tyvars(h, params);
    hf_restore(h, c);
}

static void print_field_decl(Hf *h, TSNode f) {
    HfLoc loc = hf_enter(h, f);
    Nodes names = ARRAY_INIT;
    field_all(f, "name", &names);
    TSNode type = hf_field(f, "type");
    if (names.len == 0 || ts_node_is_null(type)) {
        hf_verbatim(h, f);
    } else {
        {
            const HfCtx c = hf_save(h);
            hf_sitcc_begin(h);
            for (size_t i = 0; i < names.len; ++i) {
                if (i) {
                    hf_txt_c(h, ",");
                    hf_breakpoint(h);
                }
                hf_name(h, names.items[i]);
            }
            hf_restore(h, c);
        }
        hf_space(h);
        hf_txt_c(h, "::");
        hf_breakpoint(h);
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        h->indent += 2;
        hf_type(h, type);
        hf_restore(h, c);
    }
    array_free(&names);
    hf_leave(h, loc);
}

static void print_fields(Hf *h, TSNode fields) {
    HfLoc loc = hf_enter(h, fields);
    Nodes fs = ARRAY_INIT;
    nodes_named(fields, &fs);
    if (fs.len == 0) {
        hf_txt_c(h, "{}");
    } else {
        const HfCtx outer = hf_save(h);
        hf_sitcc_begin(h);
        hf_txt_c(h, "{");
        if (h->multiline) hf_space(h);
        const HfCtx in = hf_save(h);
        if (h->multiline) hf_sitcc_begin(h);
        for (size_t i = 0; i < fs.len; ++i) {
            if (i) {
                hf_txt_c(h, ",");
                hf_breakpoint(h);
            }
            const HfCtx c = hf_save(h);
            hf_sitcc_begin(h);
            print_field_decl(h, fs.items[i]);
            hf_restore(h, c);
        }
        hf_restore(h, in);
        if (h->multiline) hf_newline(h);
        hf_txt_c(h, "}");
        hf_restore(h, outer);
    }
    array_free(&fs);
    hf_leave(h, loc);
}

static bool print_constructor(Hf *h, TSNode dc, bool single_rec) {
    // dc: data_constructor (constructor field: prefix | record | infix), or newtype_constructor
    TSNode con = hf_is(dc, "newtype_constructor") ? dc : hf_field(dc, "constructor");
    if (ts_node_is_null(con)) return false;
    if (!hf_is(dc, "newtype_constructor") &&
        (!ts_node_is_null(hf_field(dc, "context")) || !ts_node_is_null(hf_field(dc, "forall"))))
        return false;
    TSNode name = hf_field(con, "name");
    if (ts_node_is_null(name)) return false;
    if (hf_is(con, "record") || (hf_is(con, "newtype_constructor") && hf_is(hf_field(con, "field"), "fields"))) {
        TSNode fields = hf_field(con, "fields");
        if (ts_node_is_null(fields)) fields = hf_field(con, "field");
        if (ts_node_is_null(fields)) return false;
        const HfCtx c = hf_save(h);
        h->multiline = !(hf_span(name).start_row == hf_span(fields).end_row);
        hf_name(h, name);
        hf_breakpoint(h);
        if (!single_rec) h->indent += 2;
        print_fields(h, fields);
        hf_restore(h, c);
        return true;
    }
    if (hf_is(con, "prefix") || hf_is(con, "newtype_constructor")) {
        Nodes args = ARRAY_INIT;
        field_all(con, "field", &args);
        HfSpan s = hf_span(name);
        for (size_t i = 0; i < args.len; ++i) s = span_union(s, hf_span(args.items[i]));
        const HfCtx c = hf_save(h);
        h->multiline = s.start_row != s.end_row;
        hf_name(h, name);
        if (args.len) {
            hf_breakpoint(h);
            h->indent += 2;
            hf_sitcc_begin(h);
            for (size_t i = 0; i < args.len; ++i) {
                if (i) hf_breakpoint(h);
                const HfCtx c2 = hf_save(h);
                hf_sitcc_begin(h);
                TSNode a = args.items[i];
                if (hf_is(a, "field")) a = ts_node_named_child(a, 0);
                hf_type(h, a);
                hf_restore(h, c2);
            }
        }
        hf_restore(h, c);
        array_free(&args);
        return true;
    }
    return false;
}

static void print_deriving(Hf *h, TSNode d) {
    HfLoc loc = hf_enter(h, d);
    TSNode classes = hf_field(d, "classes"), strategy = hf_field(d, "strategy"), via = hf_field(d, "via");
    if (ts_node_is_null(classes)) {
        hf_verbatim(h, d);
        hf_leave(h, loc);
        return;
    }
    hf_txt_c(h, "deriving");
    hf_space(h);
    if (!ts_node_is_null(strategy)) {
        hf_atom(h, hf_text(h, strategy));
    }
    hf_breakpoint(h);
    const int saved = hf_inci_begin(h);
    HfLoc cl = hf_enter(h, classes);
    if (hf_is(classes, "tuple")) {
        Nodes kids = ARRAY_INIT;
        nodes_named(classes, &kids);
        const HfCtx outer = hf_save(h);
        hf_sitcc_begin(h);
        hf_txt_c(h, "(");
        if (h->multiline) hf_space(h);
        const HfCtx in = hf_save(h);
        if (h->multiline) hf_sitcc_begin(h);
        for (size_t i = 0; i < kids.len; ++i) {
            if (i) {
                hf_txt_c(h, ",");
                hf_breakpoint(h);
            }
            const HfCtx c = hf_save(h);
            hf_sitcc_begin(h);
            hf_type(h, kids.items[i]);
            hf_restore(h, c);
        }
        hf_restore(h, in);
        if (h->multiline) hf_newline(h);
        hf_txt_c(h, ")");
        hf_restore(h, outer);
        array_free(&kids);
    } else if (hf_is(classes, "parens") || hf_is(classes, "unit")) {
        hf_type(h, classes);
    } else {
        hf_txt_c(h, "(");
        hf_type(h, classes);
        hf_txt_c(h, ")");
    }
    hf_leave(h, cl);
    if (!ts_node_is_null(via)) {
        hf_breakpoint(h);
        hf_txt_c(h, "via");
        hf_space(h);
        TSNode vt = hf_field(via, "type");
        if (ts_node_is_null(vt)) hf_verbatim(h, via);
        else hf_type(h, vt);
    }
    h->indent = saved;
    hf_leave(h, loc);
}

static void print_data(Hf *h, TSNode n) {
    const bool is_newtype = hf_is(n, "newtype");
    TSNode name = hf_field(n, "name"), params = hf_field(n, "patterns");
    TSNode context = hf_field(n, "context"), kind = hf_field(n, "kind"), forall = hf_field(n, "forall");
    TSNode cons = is_newtype ? hf_field(n, "constructor") : hf_field(n, "constructors");
    Nodes derivs = ARRAY_INIT;
    field_all(n, "deriving", &derivs);
    Nodes cs = ARRAY_INIT;
    if (!ts_node_is_null(cons)) {
        if (is_newtype) array_push(&cs, cons);
        else nodes_named(cons, &cs);
    }
    if (ts_node_is_null(name) || !ts_node_is_null(kind) || !ts_node_is_null(forall) ||
        (!ts_node_is_null(cons) && (hf_is(cons, "gadt_constructors") || has_haddock_in(h, cons))) ||
        has_anon(n, "instance") || has_anon(n, "type")) {
        hf_verbatim(h, n);
        array_free(&derivs);
        array_free(&cs);
        return;
    }
    // constructors must all be ones we print
    for (size_t i = 0; i < cs.len; ++i) {
        TSNode con = is_newtype ? cs.items[i] : hf_field(cs.items[i], "constructor");
        if (ts_node_is_null(con) || (!is_newtype && (!ts_node_is_null(hf_field(cs.items[i], "context")) ||
                                                      !ts_node_is_null(hf_field(cs.items[i], "forall"))))) {
            hf_verbatim(h, n);
            array_free(&derivs);
            array_free(&cs);
            return;
        }
        if (!is_newtype && !hf_is(con, "prefix") && !hf_is(con, "record")) {
            hf_verbatim(h, n);
            array_free(&derivs);
            array_free(&cs);
            return;
        }
    }
    hf_txt_c(h, is_newtype ? "newtype" : "data");
    {
        HfSpan hs = hf_span(name);
        if (!ts_node_is_null(params)) hs = span_union(hs, hf_span(params));
        if (!ts_node_is_null(context)) hs = span_union(hs, hf_span(context));
        const HfCtx c = hf_save(h);
        h->multiline = hs.start_row != hs.end_row;
        h->indent += 2;
        hf_breakpoint(h);
        if (!ts_node_is_null(context)) {
            TSNode cx = hf_field(context, "context");
            if (ts_node_is_null(cx)) cx = ts_node_named_child(context, 0);
            hf_context(h, cx);
            hf_space(h);
            hf_txt_c(h, "=>");
            hf_breakpoint(h);
        }
        print_decl_head(h, name, params);
        hf_restore(h, c);
    }
    if (cs.len) {
        HfSpan s = hf_span(name);
        for (size_t i = 0; i < cs.len; ++i) s = span_union(s, hf_span(cs.items[i]));
        const HfCtx c = hf_save(h);
        h->multiline = s.start_row != s.end_row;
        h->indent += 2;
        TSNode first_con = is_newtype ? cs.items[0] : hf_field(cs.items[0], "constructor");
        const bool single_rec = cs.len == 1 && (hf_is(first_con, "record") ||
                                                (is_newtype && hf_is(hf_field(first_con, "field"), "fields")));
        TSNode first_name = hf_field(first_con, "name");
        const bool compact = !ts_node_is_null(first_name) &&
                             ts_node_end_point(name).row == ts_node_start_point(first_name).row &&
                             hf_one_line(first_name);
        if (single_rec && compact) hf_space(h);
        else hf_breakpoint(h);
        hf_interfering(h, "=");
        hf_space(h);
        for (size_t i = 0; i < cs.len; ++i) {
            if (i) {
                if (h->multiline) {
                    hf_newline(h);
                    hf_txt_c(h, "|");
                    hf_space(h);
                } else {
                    hf_space(h);
                    hf_txt_c(h, "|");
                    hf_space(h);
                }
            }
            const HfCtx c2 = hf_save(h);
            if (!single_rec) hf_sitcc_begin(h);
            HfLoc l = hf_enter(h, cs.items[i]);
            if (!print_constructor(h, cs.items[i], single_rec)) hf_fail(h, cs.items[i], "unsupported constructor");
            hf_leave(h, l);
            hf_restore(h, c2);
        }
        hf_restore(h, c);
    }
    if (derivs.len) {
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        for (size_t i = 0; i < derivs.len; ++i) {
            if (i) hf_newline(h);
            print_deriving(h, derivs.items[i]);
        }
        h->indent = saved;
    }
    array_free(&derivs);
    array_free(&cs);
}

static void print_type_synonym(Hf *h, TSNode n) {
    TSNode name = hf_field(n, "name"), params = hf_field(n, "patterns"), type = hf_field(n, "type");
    if (ts_node_is_null(name) || ts_node_is_null(type) || has_haddock_in(h, type)) {
        hf_verbatim(h, n);
        return;
    }
    hf_txt_c(h, "type");
    hf_space(h);
    print_decl_head(h, name, params);
    const int saved = hf_inci_begin(h);
    hf_space(h);
    hf_interfering(h, "=");
    hf_breakpoint(h);
    hf_type(h, type);
    h->indent = saved;
}

static void print_fixity(Hf *h, TSNode n) {
    StrView t = hf_text(h, n);
    Nodes ops = ARRAY_INIT;
    field_all(n, "operator", &ops);
    TSNode prec = hf_field(n, "precedence");
    if (ops.len == 0 || !hf_one_line(n) || ts_node_is_null(prec)) {
        hf_verbatim(h, n);
        array_free(&ops);
        return;
    }
    hf_txt(h, sv_starts_with(t, SV_LIT("infixl")) ? SV_LIT("infixl")
              : sv_starts_with(t, SV_LIT("infixr")) ? SV_LIT("infixr")
                                                    : SV_LIT("infix"));
    hf_space(h);
    hf_atom(h, hf_text(h, prec));
    hf_space(h);
    for (size_t i = 0; i < ops.len; ++i) {
        if (i) {
            hf_txt_c(h, ",");
            hf_space(h);
        }
        StrView o = hf_text(h, ops.items[i]);
        if (hf_is(ops.items[i], "infix_id")) {
            hf_txt_c(h, "`");
            hf_atom(h, hf_text(h, ts_node_named_child(ops.items[i], 0)));
            hf_txt_c(h, "`");
        } else {
            hf_atom(h, o);
        }
    }
    array_free(&ops);
}

// --- classes and instances -------------------------------------------------------

static void print_body_decls(Hf *h, TSNode decls, uint32_t from);

static void print_class(Hf *h, TSNode n) {
    TSNode context = hf_field(n, "context"), name = hf_field(n, "name"), params = hf_field(n, "patterns");
    TSNode fundeps = hf_field(n, "fundeps"), decls = hf_field(n, "declarations");
    if (ts_node_is_null(name)) {
        hf_verbatim(h, n);
        return;
    }
    hf_txt_c(h, "class");
    HfSpan comb = hf_span(name);
    if (!ts_node_is_null(context)) comb = span_union(comb, hf_span(context));
    if (!ts_node_is_null(params)) comb = span_union(comb, hf_span(params));
    if (!ts_node_is_null(fundeps)) comb = span_union(comb, hf_span(fundeps));
    const bool has_where = has_anon(n, "where");
    {
        const HfCtx c = hf_save(h);
        h->multiline = comb.start_row != comb.end_row;
        hf_breakpoint(h);
        h->indent += 2;
        if (!ts_node_is_null(context)) {
            TSNode cx = hf_field(context, "context");
            if (ts_node_is_null(cx)) cx = ts_node_named_child(context, 0);
            hf_context(h, cx);
            hf_space(h);
            hf_txt_c(h, "=>");
            hf_breakpoint(h);
        }
        print_decl_head(h, name, params);
        if (!ts_node_is_null(fundeps)) {
            const int saved = hf_inci_begin(h);
            hf_breakpoint(h);
            hf_txt_c(h, "|");
            hf_space(h);
            const int s2 = hf_inci_begin(h);
            Nodes fs = ARRAY_INIT;
            nodes_named(fundeps, &fs);
            for (size_t i = 0; i < fs.len; ++i) {
                if (i) {
                    hf_txt_c(h, ",");
                    hf_breakpoint(h);
                }
                // a b -> c: words separated by single spaces
                StrView ft = hf_text(h, fs.items[i]);
                Str norm = STR_INIT;
                bool sp = false;
                for (size_t k = 0; k < ft.len; ++k) {
                    const char ch = ft.ptr[k];
                    if (ch == ' ' || ch == '\n' || ch == '\t') {
                        sp = norm.len > 0;
                        continue;
                    }
                    if (ch == '-' && k + 1 < ft.len && ft.ptr[k + 1] == '>') {
                        str_append_cstr(&norm, norm.len ? " -> " : "-> ");
                        ++k;
                        sp = false;
                        continue;
                    }
                    if (sp && norm.len && norm.ptr[norm.len - 1] != ' ') str_push(&norm, ' ');
                    sp = false;
                    str_push(&norm, ch);
                }
                HfLoc fl = hf_enter(h, fs.items[i]);
                hf_atom(h, str_view(&norm));
                hf_skip_comments_in(h, fs.items[i]);
                hf_leave(h, fl);
                str_free(&norm);
            }
            array_free(&fs);
            h->indent = s2;
            h->indent = saved;
        }
        if (has_where && !ts_node_is_null(decls)) {
            hf_breakpoint(h);
            hf_txt_c(h, "where");
        }
        hf_restore(h, c);
    }
    if (has_where && !ts_node_is_null(decls)) {
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        uint32_t from = ts_node_start_byte(name);
        for (uint32_t i = 0; i < ts_node_child_count(n); ++i) {
            TSNode ch = ts_node_child(n, i);
            if (!ts_node_is_named(ch) && !strcmp(ts_node_type(ch), "where")) from = ts_node_end_byte(ch);
        }
        print_body_decls(h, decls, from);
        h->indent = saved;
    }
}

static void print_instance(Hf *h, TSNode n) {
    TSNode context = hf_field(n, "context"), name = hf_field(n, "name"), pats = hf_field(n, "patterns");
    TSNode forall = hf_field(n, "forall"), decls = hf_field(n, "declarations");
    if (ts_node_is_null(name) || !ts_node_is_null(forall)) {
        hf_verbatim(h, n);
        return;
    }
    hf_txt_c(h, "instance");
    HfSpan head = hf_span(name);
    if (!ts_node_is_null(context)) head = span_union(head, hf_span(context));
    if (!ts_node_is_null(pats)) head = span_union(head, hf_span(pats));
    const bool has_where = has_anon(n, "where");
    uint32_t where_end = 0;
    for (uint32_t i = 0; i < ts_node_child_count(n); ++i) {
        TSNode ch = ts_node_child(n, i);
        if (!ts_node_is_named(ch) && !strcmp(ts_node_type(ch), "where")) where_end = ts_node_end_byte(ch);
    }
    // an overlap pragma between `instance` and the head
    HfComment *overlap = NULL;
    for (size_t i = h->next_comment; i < h->comments.len; ++i) {
        HfComment *c = &h->comments.items[i];
        if (c->start >= head.start) break;
        if (c->lines.len && c->block == 2 && c->start > ts_node_start_byte(n)) overlap = c;
    }
    {
        const HfCtx c = hf_save(h);
        h->multiline = head.start_row != head.end_row;
        hf_breakpoint(h);
        array_push(&h->enclosing, head);
        h->indent += 2;
        if (overlap) {
            hf_txt(h, str_view(&overlap->lines.items[0]));
            strlist_free(&overlap->lines);
            hf_breakpoint(h);
        }
        if (!ts_node_is_null(context)) {
            TSNode cx = hf_field(context, "context");
            if (ts_node_is_null(cx)) cx = ts_node_named_child(context, 0);
            hf_context(h, cx);
            hf_space(h);
            hf_txt_c(h, "=>");
            hf_breakpoint(h);
        }
        // the class applied to its types: HsAppTy layout
        {
            Nodes ts = ARRAY_INIT;
            if (!ts_node_is_null(pats)) nodes_named(pats, &ts);
            HfSpan s = hf_span(name);
            for (size_t i = 0; i < ts.len; ++i) s = span_union(s, hf_span(ts.items[i]));
            const HfCtx c2 = hf_save(h);
            h->multiline = s.start_row != s.end_row;
            hf_sitcc_begin(h);
            hf_name(h, name);
            if (ts.len) {
                hf_breakpoint(h);
                h->indent += 2;
                for (size_t i = 0; i < ts.len; ++i) {
                    if (i) hf_breakpoint(h);
                    hf_type(h, ts.items[i]);
                }
            }
            hf_restore(h, c2);
            array_free(&ts);
        }
        if (has_where && !ts_node_is_null(decls)) {
            hf_breakpoint(h);
            hf_txt_c(h, "where");
        }
        (void)array_pop(&h->enclosing);
        hf_restore(h, c);
    }
    if (has_where && !ts_node_is_null(decls)) {
        const int saved = hf_inci_begin(h);
        hf_breakpoint(h);
        print_body_decls(h, decls, where_end);
        h->indent = saved;
    }
}

// --- declaration lists ---------------------------------------------------------------

void hf_decl(Hf *h, TSNode n) {
    const char *t = ts_node_type(n);
    if (!strcmp(t, "signature")) {
        print_signature(h, n);
        return;
    }
    if (!strcmp(t, "function") || !strcmp(t, "bind")) {
        print_equation(h, n);
        return;
    }
    if (!strcmp(t, "data_type") || !strcmp(t, "newtype")) {
        print_data(h, n);
        return;
    }
    if (!strcmp(t, "type_synomym")) {
        print_type_synonym(h, n);
        return;
    }
    if (!strcmp(t, "fixity")) {
        print_fixity(h, n);
        return;
    }
    if (!strcmp(t, "class")) {
        print_class(h, n);
        return;
    }
    if (!strcmp(t, "instance")) {
        print_instance(h, n);
        return;
    }
    if (!strcmp(t, "top_splice")) {
        TSNode e = ts_node_named_child(n, 0);
        if (!ts_node_is_null(e) && !hf_is_extra(e)) {
        hf_expr(h, e);
        return;
    }
    }
    hf_verbatim(h, n);
}

static void print_item(Hf *h, Item *it) {
    if (it->kind == K_PRAGMA) {
        print_decl_pragma(h, it->pragma);
        return;
    }
    for (size_t i = 0; i < it->eqs.len; ++i) {
        if (i) hf_newline(h);
        TSNode n = it->eqs.items[i];
        if (hf_is(n, "function") || hf_is(n, "bind")) {
            print_equation(h, n);
        } else {
            HfLoc loc = hf_enter(h, n);
            hf_decl(h, n);
            hf_leave(h, loc);
        }
    }
}

static bool separated_by_blank(const Item *a, const Item *b) { return b->span.start_row > a->span.end_row + 1; }

// ormolu's p_hsDecls (respect = false) and p_hsDeclsRespectGrouping
static void print_items(Hf *h, Items *items, bool respect) {
    size_t i = 0;
    bool first_group = true;
    while (i < items->len) {
        size_t j = i + 1;
        while (j < items->len) {
            const Item *prev = &items->items[j - 1], *cur = &items->items[j];
            const bool series = prev->kind == K_SIG && cur->kind == K_SIG;
            if (series || grouped(&items->items[i], cur) || grouped(prev, cur)) ++j;
            else break;
        }
        if (!first_group) {
            hf_newline(h);
            if (!respect || separated_by_blank(&items->items[i - 1], &items->items[i])) hf_newline(h);
        }
        for (size_t k = i; k < j; ++k) {
            if (k > i) hf_newline(h);
            print_item(h, &items->items[k]);
            if (h->failed) return;
        }
        first_group = false;
        i = j;
    }
}

void hf_decls(Hf *h, TSNode *decls, size_t count, bool respect) {
    Items items = ARRAY_INIT;
    const uint32_t from = count ? ts_node_start_byte(decls[0]) : 0;
    build_items(h, decls, count, from, (uint32_t)h->src.len, &items);
    print_items(h, &items, respect);
    items_free(&items);
}

static uint32_t next_code_after(const Hf *h, uint32_t pos) {
    size_t lo = 0, hi = h->leaves.len;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (h->leaves.items[mid] < pos) lo = mid + 1;
        else hi = mid;
    }
    return lo < h->leaves.len ? h->leaves.items[lo] : (uint32_t)h->src.len;
}

static void print_body_decls(Hf *h, TSNode decls, uint32_t from) {
    Nodes ds = ARRAY_INIT;
    nodes_named(decls, &ds);
    Items items = ARRAY_INIT;
    const uint32_t to = next_code_after(h, ts_node_end_byte(decls));
    build_items(h, ds.items, ds.len, from, to, &items);
    // pragmas must sit at the declarations' column to belong to them
    print_items(h, &items, true);
    items_free(&items);
    array_free(&ds);
}

// ormolu's p_hsLocalBinds: where/let bindings, blank lines kept where the source had them
void hf_local_binds(Hf *h, TSNode binds) {
    HfLoc loc = hf_enter(h, binds);
    Nodes ds = ARRAY_INIT;
    nodes_named(binds, &ds);
    Items items = ARRAY_INIT;
    const uint32_t to = next_code_after(h, ts_node_end_byte(binds));
    build_items(h, ds.items, ds.len, ts_node_start_byte(binds), to, &items);
    const HfCtx c = hf_save(h);
    hf_sitcc_begin(h);
    for (size_t i = 0; i < items.len; ++i) {
        if (i) {
            if (h->multiline) hf_newline(h);
            else {
                hf_txt_c(h, ";");
                hf_space(h);
            }
        }
        Item *it = &items.items[i];
        hf_spit_preceding(h, it->span.start, it->span.start_row);
        if (h->mark == HF_MARK_STATEMENT && it->span.start_row > h->mark_span.end_row + 1) hf_newline(h);
        print_item(h, it);
        if (h->mark != HF_MARK_COMMENT) {
            h->mark = HF_MARK_STATEMENT;
            h->mark_span = it->span;
        }
        if (h->failed) break;
    }
    hf_restore(h, c);
    items_free(&items);
    array_free(&ds);
    hf_leave(h, loc);
}

// --- imports and exports ---------------------------------------------------------------

typedef struct Ie {
    int ns;        // 0 name, 2 pattern, 3 type
    Str name;      // as printed: foo, (+), Foo, type (+)
    Str key;       // the occurrence name, for sorting
    int children;  // 0 none, 1 (..), 2 list
    StrList subs;  // the list's names, as printed
    StrList sub_keys;
    TSNode node;
} Ie;

typedef ARRAY(Ie) Ies;

static void ie_free(Ie *ie) {
    str_free(&ie->name);
    str_free(&ie->key);
    strlist_free(&ie->subs);
    strlist_free(&ie->sub_keys);
}

static bool has_space_sv(StrView t) {
    for (size_t i = 0; i < t.len; ++i)
        if (t.ptr[i] == ' ' || t.ptr[i] == '\n' || t.ptr[i] == '\t') return true;
    return false;
}

static void squash(StrView t, Str *out) {
    // drop whitespace; keep one space after a keyword prefix
    for (size_t i = 0; i < t.len; ++i)
        if (t.ptr[i] != ' ' && t.ptr[i] != '\n' && t.ptr[i] != '\t') str_push(out, t.ptr[i]);
}

static void occ_key(StrView printed, Str *key) {
    StrView t = printed;
    if (t.len >= 2 && t.ptr[0] == '(' && t.ptr[t.len - 1] == ')') t = sv_sub(t, 1, t.len - 2);
    str_append(key, t);
}

static bool alnum_start(const char *s) {
    const unsigned char c = (unsigned char)s[0];
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}

static int cmp_names(const char *a, const char *b) {
    const bool aa = *a && alnum_start(a), ab = *b && alnum_start(b);
    if (!*a || !*b) return (*a != 0) - (*b != 0);
    if (aa != ab) return aa ? -1 : 1;
    return strcmp(a, b);
}

static int cmp_ie(const Ie *a, const Ie *b) {
    if (a->ns != b->ns) return a->ns < b->ns ? -1 : 1;
    return cmp_names(a->key.ptr ? a->key.ptr : "", b->key.ptr ? b->key.ptr : "");
}

static bool parse_ie(const Hf *h, TSNode n, Ie *out) {
    memset(out, 0, sizeof *out);
    out->node = n;
    TSNode ns = hf_field(n, "namespace");
    TSNode nm = hf_field(n, "variable");
    if (ts_node_is_null(nm)) nm = hf_field(n, "type");
    if (ts_node_is_null(nm)) nm = hf_field(n, "operator");
    if (ts_node_is_null(nm)) return false;
    if (!ts_node_is_null(ns)) {
        StrView k = hf_text(h, ns);
        out->ns = sv_eq_cstr(k, "pattern") ? 2 : sv_eq_cstr(k, "type") ? 3 : -1;
        if (out->ns < 0) return false;
        str_append(&out->name, k);
        str_push(&out->name, ' ');
    }
    Str bare = STR_INIT;
    squash(hf_text(h, nm), &bare);
    str_append(&out->name, str_view(&bare));
    occ_key(str_view(&bare), &out->key);
    str_free(&bare);
    TSNode ch = hf_field(n, "children");
    if (!ts_node_is_null(ch)) {
        Nodes els = ARRAY_INIT;
        nodes_named(ch, &els);
        if (els.len == 1 && hf_is(els.items[0], "all_names")) {
            out->children = 1;
        } else {
            out->children = 2;
            for (size_t i = 0; i < els.len; ++i) {
                if (hf_is(els.items[i], "all_names")) {
                    array_free(&els);
                    return false; // Foo (A, ..): rare, keep as written
                }
                Str s = STR_INIT, k = STR_INIT;
                StrView t = hf_text(h, els.items[i]);
                // `type`/`pattern` prefixed members keep their keyword
                if (has_space_sv(t)) {
                    array_free(&els);
                    str_free(&s);
                    str_free(&k);
                    return false;
                }
                squash(t, &s);
                occ_key(str_view(&s), &k);
                strlist_push(&out->subs, str_view(&s));
                strlist_push(&out->sub_keys, str_view(&k));
                str_free(&s);
                str_free(&k);
            }
        }
        array_free(&els);
    }
    return true;
}

typedef ARRAY(Ie) IeList;

static int cmp_sub(const Str *a, const Str *b) { return cmp_names(str_cstr(a), str_cstr(b)); }

static void sort_subs(Ie *ie) {
    // insertion sort of (keys, printed) pairs, duplicates dropped
    for (size_t i = 1; i < ie->sub_keys.len; ++i) {
        for (size_t j = i; j > 0 && cmp_sub(&ie->sub_keys.items[j - 1], &ie->sub_keys.items[j]) > 0; --j) {
            Str t = ie->sub_keys.items[j];
            ie->sub_keys.items[j] = ie->sub_keys.items[j - 1];
            ie->sub_keys.items[j - 1] = t;
            t = ie->subs.items[j];
            ie->subs.items[j] = ie->subs.items[j - 1];
            ie->subs.items[j - 1] = t;
        }
    }
    size_t w = 0;
    for (size_t i = 0; i < ie->sub_keys.len; ++i) {
        if (w && !cmp_sub(&ie->sub_keys.items[w - 1], &ie->sub_keys.items[i])) {
            str_free(&ie->sub_keys.items[i]);
            str_free(&ie->subs.items[i]);
            continue;
        }
        ie->sub_keys.items[w] = ie->sub_keys.items[i];
        ie->subs.items[w] = ie->subs.items[i];
        ++w;
    }
    ie->sub_keys.len = ie->subs.len = w;
}

// ormolu's normalizeLies: merge entries naming one thing, sort.
static void add_ie(IeList *list, Ie ie) {
    for (size_t i = 0; i < list->len; ++i) {
        Ie *old = &list->items[i];
        if (old->ns != ie.ns || !sv_eq(str_view(&old->key), str_view(&ie.key))) continue;
        if (old->children == 0 && old->ns == 0 && !(ie.key.len && ie.key.ptr[0] >= 'A' && ie.key.ptr[0] <= 'Z')) {
            // IEVar stays
        } else if (old->children == 0) {
            TSNode node = old->node;
            ie_free(old);
            *old = ie;
            old->node = node;
            return;
        } else if (old->children == 1) {
        } else if (ie.children == 1) {
            strlist_free(&old->subs);
            strlist_free(&old->sub_keys);
            old->children = 1;
        } else if (ie.children == 2) {
            for (size_t k = 0; k < ie.subs.len; ++k) {
                strlist_push(&old->subs, str_view(&ie.subs.items[k]));
                strlist_push(&old->sub_keys, str_view(&ie.sub_keys.items[k]));
            }
            sort_subs(old);
        }
        ie_free(&ie);
        return;
    }
    if (ie.children == 2) sort_subs(&ie);
    array_push(list, ie);
}

static void sort_ies(IeList *list) {
    for (size_t i = 1; i < list->len; ++i)
        for (size_t j = i; j > 0 && cmp_ie(&list->items[j - 1], &list->items[j]) > 0; --j) {
            Ie t = list->items[j];
            list->items[j] = list->items[j - 1];
            list->items[j - 1] = t;
        }
}

static void ies_free(IeList *list) {
    for (size_t i = 0; i < list->len; ++i) ie_free(&list->items[i]);
    array_free(list);
}

// p_lie: one item and, in a multi-line list or before another item, its comma
static void print_ie(Hf *h, const Ie *ie, bool layout_multi, bool last) {
    const HfCtx c = hf_save(h);
    hf_sitcc_begin(h);
    HfLoc loc = hf_enter(h, ie->node);
    const HfCtx inner = hf_save(h);
    hf_sitcc_begin(h);
    hf_atom(h, str_view(&ie->name));
    if (ie->children == 1) {
        hf_space(h);
        hf_txt_c(h, "(..)");
    } else if (ie->children == 2) {
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        const HfCtx outer = hf_save(h);
        hf_sitcc_begin(h);
        hf_txt_c(h, "(");
        if (h->multiline) hf_space(h);
        const HfCtx in = hf_save(h);
        if (h->multiline) hf_sitcc_begin(h);
        for (size_t i = 0; i < ie->subs.len; ++i) {
            if (i) {
                hf_txt_c(h, ",");
                hf_breakpoint(h);
            }
            hf_atom(h, str_view(&ie->subs.items[i]));
        }
        hf_restore(h, in);
        if (h->multiline) hf_newline(h);
        hf_txt_c(h, ")");
        hf_restore(h, outer);
        h->indent = saved;
    }
    hf_restore(h, inner);
    if (layout_multi || !last) hf_txt_c(h, ",");
    hf_skip_comments_in(h, ie->node);
    hf_leave(h, loc);
    hf_restore(h, c);
}

static void print_ie_list(Hf *h, IeList *list) {
    const HfCtx outer = hf_save(h);
    hf_sitcc_begin(h);
    const bool multi = h->multiline;
    if (list->len == 0) {
        hf_txt_c(h, "()");
        hf_restore(h, outer);
        return;
    }
    hf_txt_c(h, "(");
    if (multi) hf_space(h);
    const HfCtx in = hf_save(h);
    if (multi) hf_sitcc_begin(h);
    for (size_t i = 0; i < list->len; ++i) {
        if (i) hf_breakpoint(h);
        print_ie(h, &list->items[i], multi, i + 1 == list->len);
    }
    hf_restore(h, in);
    if (multi) hf_newline(h);
    hf_txt_c(h, ")");
    hf_restore(h, outer);
}

typedef struct Imp {
    TSNode node; // the import whose place (for comments) the merged import takes
    bool prelude, source, safe, qualified, hiding, has_list, list_ok;
    StrView pkg, module, alias;
    int pkg_kind; // 0 none, 1 package, 2 "this"
    IeList items;
    Nodes nodes; // every import merged into this one
} Imp;

typedef ARRAY(Imp) Imps;

static void squash_view(const Hf *h, TSNode n, Str *out) {
    if (ts_node_is_null(n)) return;
    squash(hf_text(h, n), out);
}

static int cmp_sv(StrView a, StrView b) { return sv_cmp(a, b); }

static int cmp_imp(const Imp *a, const Imp *b) {
    if (a->prelude != b->prelude) return a->prelude ? 1 : -1;
    if (a->pkg_kind != b->pkg_kind) return a->pkg_kind < b->pkg_kind ? -1 : 1;
    int c = cmp_sv(a->pkg, b->pkg);
    if (c) return c;
    if ((c = cmp_sv(a->module, b->module))) return c;
    if (a->source != b->source) return a->source ? 1 : -1;
    if (a->safe != b->safe) return a->safe ? 1 : -1;
    if (a->qualified != b->qualified) return a->qualified ? 1 : -1;
    const bool aa = a->alias.len, ba = b->alias.len;
    if (aa != ba) return aa ? 1 : -1;
    if ((c = cmp_sv(a->alias, b->alias))) return c;
    const int ah = a->has_list ? (a->hiding ? 2 : 1) : 0, bh = b->has_list ? (b->hiding ? 2 : 1) : 0;
    return ah - bh;
}

static bool parse_import(const Hf *h, TSNode n, Imp *out, Str *names_buf) {
    (void)names_buf;
    memset(out, 0, sizeof *out);
    out->node = n;
    array_push(&out->nodes, n);
    TSNode mod = hf_field(n, "module"), alias = hf_field(n, "alias"), pkg = hf_field(n, "package");
    TSNode names = hf_field(n, "names");
    if (ts_node_is_null(mod)) return false;
    out->module = hf_text(h, mod);
    if (has_space_sv(out->module)) return false;
    out->prelude = sv_eq_cstr(out->module, "Prelude");
    if (!ts_node_is_null(alias)) {
        out->alias = hf_text(h, alias);
        if (has_space_sv(out->alias)) return false;
    }
    if (!ts_node_is_null(pkg)) {
        out->pkg = hf_text(h, pkg);
        out->pkg_kind = sv_eq_cstr(out->pkg, "\"this\"") ? 2 : 1;
    }
    for (uint32_t i = 0; i < ts_node_child_count(n); ++i) {
        TSNode c = ts_node_child(n, i);
        const char *t = ts_node_type(c);
        if (!ts_node_is_named(c)) {
            if (!strcmp(t, "qualified")) out->qualified = true;
            else if (!strcmp(t, "hiding")) out->hiding = true;
            else if (!strcmp(t, "safe")) out->safe = true;
        } else if (!strcmp(t, "pragma")) {
            StrView p = hf_text(h, c);
            if (sv_find(p, SV_LIT("SOURCE"), 0) == SV_NPOS) return false;
            out->source = true;
        } else if (!strcmp(t, "comment") || !strcmp(t, "haddock")) {
            return false;
        }
    }
    out->list_ok = true;
    if (!ts_node_is_null(names)) {
        out->has_list = true;
        Nodes ns = ARRAY_INIT;
        nodes_named(names, &ns);
        for (size_t i = 0; i < ns.len && out->list_ok; ++i) {
            Ie ie;
            if (!parse_ie(h, ns.items[i], &ie)) {
                ie_free(&ie);
                out->list_ok = false;
            } else {
                add_ie(&out->items, ie);
            }
        }
        array_free(&ns);
        sort_ies(&out->items);
    }
    return true;
}

static void imp_free(Imp *imp) {
    ies_free(&imp->items);
    array_free(&imp->nodes);
}

static void print_import(Hf *h, Imp *imp) {
    HfLoc loc = hf_enter(h, imp->node);
    hf_txt_c(h, "import");
    hf_space(h);
    if (imp->source) hf_txt_c(h, "{-# SOURCE #-}");
    hf_space(h);
    if (imp->safe) hf_txt_c(h, "safe");
    hf_space(h);
    if (imp->qualified && !h->qualified_post) hf_txt_c(h, "qualified");
    hf_space(h);
    if (imp->pkg_kind) hf_atom(h, imp->pkg);
    hf_space(h);
    const int saved = hf_inci_begin(h);
    hf_atom(h, imp->module);
    if (imp->qualified && h->qualified_post) {
        hf_space(h);
        hf_txt_c(h, "qualified");
    }
    if (imp->alias.len) {
        hf_space(h);
        hf_txt_c(h, "as");
        hf_space(h);
        hf_atom(h, imp->alias);
    }
    hf_space(h);
    if (imp->has_list) {
        if (imp->hiding) hf_txt_c(h, "hiding");
        hf_breakpoint(h);
        if (imp->list_ok) {
            print_ie_list(h, &imp->items);
        } else {
            hf_verbatim(h, hf_field(imp->node, "names"));
        }
    }
    h->indent = saved;
    for (size_t i = 0; i < imp->nodes.len; ++i)
        if (!ts_node_eq(imp->nodes.items[i], imp->node)) hf_skip_comments_in(h, imp->nodes.items[i]);
    hf_leave(h, loc);
    hf_newline(h);
}

static void print_imports(Hf *h, TSNode imports) {
    Nodes ns = ARRAY_INIT;
    nodes_named(imports, &ns);
    Imps imps = ARRAY_INIT;
    for (size_t i = 0; i < ns.len; ++i) {
        Imp imp;
        if (!parse_import(h, ns.items[i], &imp, NULL)) {
            imp_free(&imp);
            hf_fail(h, ns.items[i], "an import this formatter does not handle");
            break;
        }
        // merge with an import of the same id
        bool merged = false;
        for (size_t k = 0; k < imps.len; ++k) {
            Imp *old = &imps.items[k];
            if (cmp_imp(old, &imp) != 0) continue;
            if (old->has_list && imp.has_list && old->list_ok && imp.list_ok) {
                for (size_t j = 0; j < imp.items.len; ++j) {
                    add_ie(&old->items, imp.items.items[j]);
                }
                imp.items.len = 0;
                sort_ies(&old->items);
            } else if (!(old->has_list && imp.has_list)) {
                ies_free(&old->items);
                old->has_list = false;
            } else {
                hf_fail(h, ns.items[i], "imports to merge that this formatter does not handle");
            }
            old->node = imp.node;
            array_push(&old->nodes, imp.node);
            imp_free(&imp);
            merged = true;
            break;
        }
        if (!merged) array_push(&imps, imp);
    }
    for (size_t i = 1; i < imps.len; ++i)
        for (size_t j = i; j > 0 && cmp_imp(&imps.items[j - 1], &imps.items[j]) > 0; --j) {
            Imp t = imps.items[j];
            imps.items[j] = imps.items[j - 1];
            imps.items[j - 1] = t;
        }
    if (!h->failed)
        for (size_t i = 0; i < imps.len; ++i) print_import(h, &imps.items[i]);
    for (size_t i = 0; i < imps.len; ++i) imp_free(&imps.items[i]);
    array_free(&imps);
    array_free(&ns);
}

static void print_exports(Hf *h, TSNode exports) {
    Nodes ns = ARRAY_INIT;
    nodes_named(exports, &ns);
    IeList list = ARRAY_INIT;
    bool ok = true;
    for (size_t i = 0; i < ns.len && ok; ++i) {
        Ie ie;
        if (hf_is(ns.items[i], "module_export")) {
            memset(&ie, 0, sizeof ie);
            ie.node = ns.items[i];
            str_append_cstr(&ie.name, "module ");
            TSNode m = hf_field(ns.items[i], "module");
            if (ts_node_is_null(m)) ok = false;
            else squash_view(h, m, &ie.name);
            array_push(&list, ie);
        } else if (parse_ie(h, ns.items[i], &ie)) {
            if (ie.children == 2) {
                // exports keep their order, but a sub-list is printed as written
            }
            array_push(&list, ie);
        } else {
            ie_free(&ie);
            ok = false;
        }
    }
    // haddock sections in an export list: printed as written
    for (size_t i = h->next_comment; ok && i < h->comments.len; ++i) {
        const HfComment *c = &h->comments.items[i];
        if (c->start >= ts_node_end_byte(exports)) break;
        if (c->lines.len && c->start > ts_node_start_byte(exports) && c->haddock) ok = false;
    }
    HfLoc loc = hf_enter(h, exports);
    const int saved = hf_inci_begin(h);
    if (ok) print_ie_list(h, &list);
    else hf_verbatim(h, exports);
    h->indent = saved;
    hf_leave(h, loc);
    ies_free(&list);
    array_free(&ns);
}

static int cmp_pragma(const HfPragma *a, const HfPragma *b) {
    if (a->cls != b->cls) return a->cls < b->cls ? -1 : 1;
    const int c = sv_cmp(str_view(&a->text), str_view(&b->text));
    if (c) return c;
    return a->order < b->order ? -1 : a->order > b->order;
}

static void print_header_pragmas(Hf *h) {
    HfPragmas *ps = &h->header_pragmas;
    for (size_t i = 1; i < ps->len; ++i)
        for (size_t j = i; j > 0 && cmp_pragma(&ps->items[j - 1], &ps->items[j]) > 0; --j) {
            HfPragma t = ps->items[j];
            ps->items[j] = ps->items[j - 1];
            ps->items[j - 1] = t;
        }
    for (size_t i = 0; i < ps->len; ++i) {
        const HfPragma *p = &ps->items[i];
        if (i && p->comments_from == p->comments_to) {
            const HfPragma *q = &ps->items[i - 1];
            if (q->cls == p->cls && sv_eq(str_view(&q->text), str_view(&p->text))) continue;
        }
        for (size_t k = p->comments_from; k < p->comments_to; ++k) {
            HfComment *c = &h->comments.items[k];
            if (c->lines.len == 0) continue;
            hf_spit_comment(h, c);
            hf_newline(h);
        }
        hf_txt_c(h, "{-# ");
        hf_txt_c(h, p->cls < 4 ? "LANGUAGE" : p->cls == 4 ? "OPTIONS_GHC" : "OPTIONS_HADDOCK");
        hf_space(h);
        hf_txt(h, str_view(&p->text));
        hf_txt_c(h, " #-}");
        hf_newline(h);
    }
}

void hf_module(Hf *h, TSNode root) {
    TSNode header = {0}, imports = {0}, decls = {0};
    for (uint32_t i = 0; i < ts_node_named_child_count(root); ++i) {
        TSNode c = ts_node_named_child(root, i);
        if (hf_is(c, "header")) header = c;
        else if (hf_is(c, "imports")) imports = c;
        else if (hf_is(c, "declarations")) decls = c;
    }
    hf_newline(h);
    print_header_pragmas(h);
    hf_newline(h);
    if (!ts_node_is_null(header)) {
        TSNode mod = hf_field(header, "module"), exports = hf_field(header, "exports");
        if (ts_node_is_null(mod)) {
            hf_fail(h, header, "a module header without a name");
            return;
        }
        // comments before `module` go before it; comments inside the header,
        // between the name and the export list, are not attempted
        hf_spit_preceding(h, ts_node_start_byte(header), (int)ts_node_start_point(header).row);
        const HfCtx c = hf_save(h);
        h->multiline = !ts_node_is_null(exports) && !hf_one_line(exports);
        hf_txt_c(h, "module");
        hf_space(h);
        HfLoc ml = hf_enter(h, mod);
        Str name = STR_INIT;
        squash_view(h, mod, &name);
        hf_atom(h, str_view(&name));
        str_free(&name);
        hf_leave(h, ml);
        hf_breakpoint(h);
        if (!ts_node_is_null(exports)) {
            print_exports(h, exports);
            hf_breakpoint(h);
        }
        hf_txt_c(h, "where");
        hf_restore(h, c);
        hf_newline(h);
    }
    hf_newline(h);
    if (!ts_node_is_null(imports)) print_imports(h, imports);
    hf_newline(h);
    if (h->failed) return;
    if (!ts_node_is_null(decls)) {
        Nodes ds = ARRAY_INIT;
        nodes_named(decls, &ds);
        const HfCtx c = hf_save(h);
        h->multiline = true;
        hf_decls(h, ds.items, ds.len, false);
        hf_restore(h, c);
        array_free(&ds);
        hf_newline(h);
    }
    hf_spit_remaining(h);
}
