#include "swift_lsp_resolve.h"
static IndexedRange token_range(Token t) {
    return (IndexedRange){t.line, t.col, t.line, t.col + (int)t.text.len};
}
static void markdown(Arena *a, Str *out, const Decl *d) {
    str_append_cstr(out, "```swift\n");
    str_append(out, d->signature);
    str_append_cstr(out, "\n```");
    if (d->container.len && d->depth >= 0 && d->kind != DK_EXTENSION) {
        str_append_cstr(out, "\n\n(in `");
        str_append(out, d->container);
        str_append_cstr(out, "`)");
    }
    if (d->doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, render_doc(a, d->doc));
    }
}
static Refs docs_for(Analyzer *x, Refs all, StrView prefix) {
    Refs hits = {0};
    bool simple = sv_find_char(prefix, '.', 0) == SV_NPOS;
    for (size_t i = 0; i < all.len; i++) {
        Ref r = all.items[i];
        const Decl *d = decl_of(r);
        if (d->kind == DK_IMPORT || d->depth < 0) continue;
        StrView c = d->container;
        if (prefix.len && !sv_eq(c, prefix) &&
            !(c.len > prefix.len && c.ptr[c.len - prefix.len - 1] == '.' && sv_ends_with(c, prefix)) &&
            !(simple && !c.len))
            continue;
        arena_push(x->arena, &hits, r);
    }
    return hits;
}
static StrView local_prefix(Analyzer *x, StrView prefix) {
    const IndexedDocument *doc = x->doc;
    if (!doc) return SV_LIT("");
    StrView type = {0};
    for (size_t i = 0; i < doc->locals.len; i++) {
        Local l = doc->locals.items[i];
        if (sv_eq(l.name, prefix) && l.type.len) type = l.type;
    }
    if (!type.len) {
        DeclIds *ids = strmap_get(&doc->decls->by_name, prefix);
        if (ids)
            for (size_t i = 0; i < ids->len; i++) {
                const Decl *d = &doc->decls->decls.items[ids->items[i]];
                if (d->type.len) type = d->type;
            }
    }
    Str bare = {0};
    for (size_t i = 0; i < type.len; i++) {
        char c = type.ptr[i];
        if (c == '<' || c == '?' || c == '!') break;
        if (c != ' ') str_push(&bare, c);
    }
    return indexed_take(x->arena, &bare);
}
Str indexed_doc_for(IndexedWorkspace *w, StrView name, const IndexedDocument *doc) {
    Str out = {0};
    if (!name.len) return out;
    name = sv_trim(name);
    while (name.len && (name.ptr[name.len - 1] == ')' || name.ptr[name.len - 1] == '('))
        name.len--;
    name = sv_sub(name, 0, sv_find_char(name, '(', 0));
    if (!name.len) return out;
    Arena arena = {0};
    Analyzer x = swift_analyzer(&arena, w, doc);
    StrView last = last_segment(name),
            prefix = name.len > last.len ? sv_sub(name, 0, name.len - last.len - 1) : SV_LIT("");
    Refs all = named(&x, last), hits = docs_for(&x, all, prefix);
    if (!hits.len && prefix.len && sv_find_char(prefix, '.', 0) == SV_NPOS && islower((unsigned char)prefix.ptr[0])) {
        StrView bare = local_prefix(&x, prefix);
        if (bare.len && isupper((unsigned char)bare.ptr[0])) hits = docs_for(&x, all, bare);
        if (!hits.len) hits = docs_for(&x, all, SV_LIT(""));
    }
    size_t shown = 0;
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < hits.len && shown < 12; i++) {
            const Decl *d = decl_of(hits.items[i]);
            if (is_type_kind(d->kind) == pass) continue;
            if (shown++) str_append_cstr(&out, "\n\n---\n\n");
            markdown(&arena, &out, d);
            if (!is_nominal(d->kind)) continue;
            size_t n = 0;
            for (size_t j = 0; j < x.files.len && n < 200; j++) {
                const FileDecls *f = x.files.items[j];
                DeclIds *ids = strmap_get(&f->by_container, d->name);
                if (ids)
                    for (size_t k = 0; k < ids->len && n < 200; k++) {
                        const Decl *m = &f->decls.items[ids->items[k]];
                        if (!n++) str_append_cstr(&out, "\n\n**Members**\n\n");
                        StrView brief = first_sentence(&arena, m->doc);
                        str_append_cstr(&out, "- `");
                        str_append(&out, m->signature);
                        str_push(&out, '`');
                        if (brief.len) {
                            str_append_cstr(&out, " — ");
                            str_append(&out, brief);
                        }
                        str_push(&out, '\n');
                    }
            }
        }
    while (out.len && out.ptr[out.len - 1] == '\n')
        str_truncate(&out, out.len - 1);
    arena_free(&arena);
    return out;
}
IndexedHover indexed_hover(IndexedQuery q) {
    IndexedHover out = {0};
    int ti = token_at(q.doc, q.line, q.col, NULL);
    if (ti < 0) return out;
    Token t = q.doc->toks.items[ti];
    if (!(is_name(t) || is_kw(t, "init") || is_kw(t, "self") || is_kw(t, "Self"))) return out;
    Analyzer x = swift_analyzer(q.arena, q.doc->workspace, q.doc);
    Resolved r = resolve(&x, ti);
    out.range = token_range(t);
    if (r.local) {
        out.text =
            indexed_concat(q.arena, SV_LIT("```swift\n"), r.local->param ? SV_LIT("(parameter) ") : SV_LIT("let "),
                           r.local->name, r.type.len ? SV_LIT(": ") : SV_LIT(""), r.type, SV_LIT("\n```"),
                           r.local->doc.len ? SV_LIT("\n\n") : SV_LIT(""), render_doc(q.arena, r.local->doc));
        out.found = true;
        return out;
    }
    if (!r.decls.len) return out;
    Str text = {0};
    for (size_t i = 0; i < r.decls.len && i < 3; i++) {
        const Decl *d = decl_of(r.decls.items[i]);
        if (i) str_append_cstr(&text, "\n\n---\n\n");
        markdown(q.arena, &text, d);
        if (!i && d->doc.len && r.decls.len > 1 && is_func_kind(d->kind)) {
            size_t more = r.decls.len - 1;
            str_appendf(&text, "\n\n(+%zu more overload%s)", more, more == 1 ? "" : "s");
            break;
        }
    }
    out.text = indexed_take(q.arena, &text);
    out.found = true;
    return out;
}
IndexedSignature indexed_signature(IndexedQuery q) {
    IndexedSignature sh = {0};
    const IndexedDocument *doc = q.doc;
    if ((size_t)q.line >= doc->lines.len) return sh;
    int i = -1;
    for (size_t k = 0; k < doc->toks.len; k++) {
        Token t = doc->toks.items[k];
        if (t.line > q.line || (t.line == q.line && t.col >= q.col)) break;
        i = (int)k;
    }
    int depth = 0, commas = 0, open = -1;
    for (int k = i; k >= 0; k--) {
        Token t = doc->toks.items[k];
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) depth++;
        if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) {
            if (!depth) {
                if (is_p(t, "(")) open = k;
                break;
            }
            depth--;
        }
        if (!depth && is_p(t, ",")) commas++;
        if (t.line < q.line - 30) break;
    }
    if (open < 0) return sh;
    int callee = prev_sig(doc, open);
    if (callee < 0) return sh;
    Token ct = doc->toks.items[callee];
    if (!(is_name(ct) || is_kw(ct, "init") || is_kw(ct, "super") || is_kw(ct, "self"))) return sh;
    Analyzer x = swift_analyzer(q.arena, doc->workspace, doc);
    Resolved r = resolve(&x, callee);
    const Decl *best = NULL;
    for (size_t k = 0; k < r.decls.len; k++) {
        const Decl *d = decl_of(r.decls.items[k]);
        if (!d->has_params) continue;
        if (!best) best = d;
        if ((int)d->params.len > commas) {
            best = d;
            break;
        }
    }
    if (!best) return sh;
    Str label = str_from(best->kind == DK_INIT ? (best->container.len ? last_segment(best->container) : SV_LIT("init"))
                                               : best->name);
    str_push(&label, '(');
    for (size_t p = 0; p < best->params.len; p++) {
        if (p) str_append_cstr(&label, ", ");
        StrView text = param_text(q.arena, best->params.items[p]);
        str_append(&label, text);
        arena_push(q.arena, &sh.params, text);
    }
    str_push(&label, ')');
    if (best->type.len && best->kind != DK_INIT && best->kind != DK_CASE) {
        str_append_cstr(&label, " -> ");
        str_append(&label, best->type);
    }
    sh.label = indexed_take(q.arena, &label);
    sh.documentation = render_doc(q.arena, best->doc);
    sh.active_param = !sh.params.len ? 0 : commas >= (int)sh.params.len ? (int)sh.params.len - 1 : commas;
    sh.found = true;
    return sh;
}
IndexedLocations indexed_definition(IndexedQuery q) {
    IndexedLocations out = {0};
    int i = token_at(q.doc, q.line, q.col, NULL);
    if (i < 0) return out;
    Analyzer x = swift_analyzer(q.arena, q.doc->workspace, q.doc);
    Resolved r = resolve(&x, i);
    if (r.local) {
        IndexedLocation loc = {SV_LIT(""), token_range(q.doc->toks.items[r.local->decl_tok])};
        arena_push(q.arena, &out, loc);
        return out;
    }
    for (size_t j = 0; j < r.decls.len && j < 12; j++) {
        Ref ref = r.decls.items[j];
        const Decl *d = decl_of(ref);
        IndexedLocation loc = {ref.file == q.doc->decls ? SV_LIT("") : ref.file->path,
                               {d->line, d->col, d->line, d->end_col}};
        arena_push(q.arena, &out, loc);
    }
    return out;
}
IndexedReferences indexed_references(IndexedQuery q) {
    IndexedReferences out = {0};
    const IndexedDocument *doc = q.doc;
    int ti = token_at(doc, q.line, q.col, NULL);
    if (ti < 0 || !is_name(doc->toks.items[ti])) return out;
    StrView name = unticked(doc->toks.items[ti].text);
    Analyzer x = swift_analyzer(q.arena, doc->workspace, doc);
    const Local *l = resolve(&x, ti).local;
    size_t start = l ? (l->scope_s < l->decl_tok ? l->scope_s : l->decl_tok) : 0;
    size_t end = l && l->scope_e < doc->toks.len ? l->scope_e + 1 : doc->toks.len;
    for (size_t i = start; i < end; i++) {
        Token t = doc->toks.items[i];
        if (!is_name(t) || !sv_eq(unticked(t.text), name)) continue;
        if (l) {
            int p = prev_sig(doc, (int)i);
            if (p >= 0 && is_p(doc->toks.items[p], ".")) continue;
            if (i != l->decl_tok && local_at(doc, i, name) != l) continue;
        }
        IndexedReference ref = {token_range(t), l && i == l->decl_tok};
        for (size_t j = 0; j < doc->decls->decls.len; j++) {
            const Decl *d = &doc->decls->decls.items[j];
            if (d->line == t.line && d->col == t.col) {
                ref.is_definition = true;
                break;
            }
        }
        arena_push(q.arena, &out, ref);
    }
    return out;
}
IndexedRenameTarget indexed_prepare_rename(IndexedQuery q) {
    IndexedRenameTarget result = {0};
    int ti = token_at(q.doc, q.line, q.col, NULL);
    if (ti < 0) return result;
    Token t = q.doc->toks.items[ti];
    if (!is_name(t) || t.text.ptr[0] == '$') return result;
    return (IndexedRenameTarget){true, token_range(t), unticked(t.text)};
}
IndexedEdits indexed_rename(IndexedQuery q, StrView name, Str *error) {
    IndexedEdits edits = {0};
    if (!indexed_prepare_rename(q).found) {
        str_set(error, SV_LIT("nothing to rename here"));
        return edits;
    }
    bool valid = name.len && !isdigit((unsigned char)name.ptr[0]);
    for (size_t i = 0; i < name.len; i++)
        if (!is_ident_char((unsigned char)name.ptr[i])) valid = false;
    if (!valid) {
        str_set(error, SV_LIT("`"));
        str_append(error, name);
        str_append_cstr(error, "` is not a Swift identifier");
        return edits;
    }
    StrView text = swift_is_keyword(name) ? indexed_concat(q.arena, SV_LIT("`"), name, SV_LIT("`")) : name;
    IndexedReferences refs = indexed_references(q);
    for (size_t i = 0; i < refs.len; i++) {
        IndexedEdit edit = {refs.items[i].range, text};
        arena_push(q.arena, &edits, edit);
    }
    return edits;
}
