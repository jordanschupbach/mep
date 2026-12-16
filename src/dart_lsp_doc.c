#include "dart_lsp_resolve.h"
StrView doc_body(Arena *a, StrView raw) {
    bool block = sv_starts_with(raw, SV_LIT("/**"));
    if (block) {
        raw = sv_tail(raw, 3);
        if (sv_ends_with(raw, SV_LIT("*/"))) raw.len -= 2;
    }
    Str out = {0};
    StrView line;
    while (sv_split_next(&raw, '\n', &line)) {
        StrView t = block ? sv_trim_left(line) : sv_trim(line);
        if (block) {
            if (t.len && t.ptr[0] == '*')
                t = sv_tail(t, 1);
            else
                t = sv_trim(t);
        } else if (sv_starts_with(t, SV_LIT("///")))
            t = sv_tail(t, 3);
        if (t.len && t.ptr[0] == ' ') t = sv_tail(t, 1);
        str_append(&out, t);
        str_push(&out, '\n');
    }
    StrView s = indexed_take(a, &out);
    while (s.len && (s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == ' '))
        s.len--;
    while (s.len && s.ptr[0] == '\n')
        s = sv_tail(s, 1);
    return s;
}
StrView string_value(StrView s) {
    if (s.len && (s.ptr[0] == 'r' || s.ptr[0] == 'R')) s = sv_tail(s, 1);
    if (s.len >= 6 && (sv_starts_with(s, SV_LIT("'''")) || sv_starts_with(s, SV_LIT("\"\"\""))))
        return sv_sub(s, 3, s.len - 6);
    return s.len >= 2 ? sv_sub(s, 1, s.len - 2) : s;
}
StrView base_name(StrView type) {
    if (!type.len) return SV_LIT("");
    StrView t = sv_trim(type);
    t = sv_sub(t, 0, sv_find_char(t, '<', 0));
    while (t.len && strchr("? *", t.ptr[t.len - 1]))
        t.len--;
    size_t dot = sv_rfind_char(t, '.');
    return sv_trim(dot == SV_NPOS ? t : sv_tail(t, dot + 1));
}
IndexedStrings type_args(Arena *a, StrView type) {
    IndexedStrings out = {0};
    size_t lt = sv_find_char(type, '<', 0);
    if (lt == SV_NPOS) return out;
    size_t start = lt + 1, i = start;
    int depth = 0;
    for (; i < type.len; i++) {
        char c = type.ptr[i];
        if (c == '<' || c == '(') depth++;
        if (c == ')') depth--;
        if (c == '>') {
            if (!depth) break;
            depth--;
        }
        if (c == ',' && !depth) {
            arena_push(a, &out, sv_trim(sv_sub(type, start, i - start)));
            start = i + 1;
        }
    }
    StrView last = sv_trim(sv_sub(type, start, i - start));
    if (last.len) arena_push(a, &out, last);
    return out;
}
StrView render_doc(Arena *a, StrView doc) {
    Str out = {0};
    StrView line;
    bool first = true, fence = false;
    while (doc.len && sv_split_next(&doc, '\n', &line)) {
        if (!first) str_push(&out, '\n');
        first = false;
        StrView trimmed = sv_trim(line);
        if (sv_starts_with(trimmed, SV_LIT("```"))) {
            fence = !fence;
            str_append(&out, line);
            if (fence && sv_eq_cstr(trimmed, "```")) str_append_cstr(&out, "dart");
            continue;
        }
        if (fence) {
            str_append(&out, line);
            continue;
        }
        bool code = false;
        for (size_t i = 0; i < line.len; i++) {
            char c = line.ptr[i];
            if (c == '`') code = !code;
            if (!code && c == '[') {
                size_t end = sv_find_char(line, ']', i + 1);
                if (end != SV_NPOS && end > i + 1 &&
                    (end + 1 >= line.len || (line.ptr[end + 1] != '(' && line.ptr[end + 1] != '['))) {
                    StrView inner = sv_sub(line, i + 1, end - i - 1);
                    bool ref = true;
                    for (size_t j = 0; j < inner.len; j++)
                        if (!is_ident_char((unsigned char)inner.ptr[j]) && !strchr(".<>", inner.ptr[j])) ref = false;
                    if (ref) {
                        str_push(&out, '`');
                        str_append(&out, inner);
                        str_push(&out, '`');
                        i = end;
                        continue;
                    }
                }
            }
            str_push(&out, c);
        }
    }
    return indexed_take(a, &out);
}
StrView first_sentence(Arena *a, StrView doc) {
    Str para = {0};
    StrView line;
    while (sv_split_next(&doc, '\n', &line)) {
        StrView t = sv_trim(line);
        if (!t.len) {
            if (para.len) break;
            continue;
        }
        if (sv_starts_with(t, SV_LIT("- ")) || sv_starts_with(t, SV_LIT("```")) || t.ptr[0] == '#') break;
        if (para.len) str_push(&para, ' ');
        str_append(&para, t);
    }
    size_t stop = sv_find(str_view(&para), SV_LIT(". "), 0);
    if (stop != SV_NPOS) str_truncate(&para, stop + 1);
    return render_doc(a, indexed_take(a, &para));
}
StrView decl_markdown(Arena *a, const Decl *d) {
    Str out = str_from_cstr("```dart\n");
    str_append(&out, d->signature);
    str_append_cstr(&out, "\n```");
    if (d->container.len || d->kind == DK_ENUMVALUE) {
        str_appendf(&out, "\n\n*%s of `", kind_word(d->kind));
        str_append(&out, d->container);
        str_append_cstr(&out, "`*");
    }
    if (d->doc.len) {
        str_append_cstr(&out, "\n\n");
        str_append(&out, render_doc(a, d->doc));
    }
    return indexed_take(a, &out);
}

static void append_members(Analyzer *x, Str *out, StrView name) {
    int n = 0;
    for (size_t i = 0; i < x->files.len && n < 200; i++) {
        const FileDecls *f = x->files.items[i];
        const Indices *idx = strmap_get(&f->by_container, name);
        if (!idx) continue;
        for (size_t j = 0; j < idx->len && n < 200; j++) {
            const Decl *m = &f->decls.items[idx->items[j]];
            if (!n++) str_append_cstr(out, "\n\n**Members**\n\n");
            str_append_cstr(out, "- `");
            str_append(out, m->signature);
            str_push(out, '`');
            StrView s = first_sentence(x->arena, m->doc);
            if (s.len) {
                str_append_cstr(out, " — ");
                str_append(out, s);
            }
            str_push(out, '\n');
        }
    }
}
static Str lookup_doc(Analyzer *x, StrView name) {
    Str out = {0};
    size_t dot = sv_rfind_char(name, '.');
    StrView last = dot == SV_NPOS ? name : sv_sub(name, dot + 1, SV_NPOS);
    StrView prefix = dot == SV_NPOS ? SV_LIT("") : sv_sub(name, 0, dot);
    Refs refs = named(x, last);
    const Decl *shown[12];
    size_t count = 0;
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < refs.len && count < 12; i++) {
            const Decl *d = decl_of(refs.items[i]);
            if (is_type_kind(d->kind) != (pass == 0)) continue;
            StrView c = d->container;
            if (prefix.len &&
                (!sv_ends_with(c, prefix) || (c.len > prefix.len && c.ptr[c.len - prefix.len - 1] != '.')))
                continue;
            bool seen = false;
            for (size_t j = 0; j < count; j++)
                if (sv_eq(shown[j]->container, c) && sv_eq(shown[j]->signature, d->signature)) seen = true;
            if (seen) continue;
            shown[count++] = d;
            if (out.len) str_append_cstr(&out, "\n\n---\n\n");
            str_append(&out, decl_markdown(x->arena, d));
            if (!pass && d->kind != DK_TYPEDEF) append_members(x, &out, d->name);
        }
    while (out.len && str_view(&out).ptr[out.len - 1] == '\n')
        str_truncate(&out, out.len - 1);
    if (count || !prefix.len || sv_find_char(prefix, '.', 0) != SV_NPOS || !islower((unsigned char)prefix.ptr[0]))
        return out;
    const Doc *doc = x->doc;
    if (doc) {
        StrView type = {0};
        for (size_t i = 0; i < doc->locals.len && !type.len; i++) {
            const Local *l = &doc->locals.items[i];
            if (sv_eq(l->name, prefix)) type = local_type(x, l);
        }
        const Indices *ids = strmap_get(&doc->decls->by_name, prefix);
        if (!type.len && ids && ids->len) type = doc->decls->decls.items[ids->items[0]].type;
        StrView bare = base_name(type);
        if (bare.len && isupper((unsigned char)bare.ptr[0])) {
            Refs members = member_named(x, bare, last);
            for (size_t i = 0; i < members.len; i++) {
                if (out.len) str_append_cstr(&out, "\n\n---\n\n");
                str_append(&out, decl_markdown(x->arena, decl_of(members.items[i])));
            }
            if (out.len) return out;
            str_free(&out);
            out = lookup_doc(x, indexed_concat(x->arena, bare, SV_LIT("."), last));
            if (out.len) return out;
        }
    }
    str_free(&out);
    return lookup_doc(x, last);
}
Str indexed_doc_for(IndexedWorkspace *w, StrView name, const Doc *doc) {
    name = sv_trim(name);
    name = sv_sub(name, 0, sv_find_char(name, '(', 0));
    if (!name.len) return (Str){0};
    Arena a = {0};
    Analyzer x = dart_analyzer(&a, w, doc);
    Str out = lookup_doc(&x, name);
    arena_free(&a);
    return out;
}
IndexedOutline indexed_outline(IndexedQuery q) {
    IndexedOutline out = {0};
    for (size_t i = 0; i < q.doc->decls->decls.len; i++) {
        const Decl *d = &q.doc->decls->decls.items[i];
        StrView full = qualified(q.arena, d);
        IndexedOutlineRow row = {sv_from_cstr(kind_word(d->kind)),
                                 d->kind == DK_CONSTRUCTOR ? full : d->name,
                                 full,
                                 d->signature,
                                 first_sentence(q.arena, d->doc),
                                 d->line,
                                 d->depth};
        arena_push(q.arena, &out, row);
    }
    return out;
}
