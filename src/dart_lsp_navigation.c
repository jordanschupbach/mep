#include "dart_lsp_resolve.h"
#include "base/sort.h"
static IndexedRange token_range(Token t) {
    return (IndexedRange){t.line, t.col, t.line, t.col + (int)t.text.len};
}
static Resolved resolve_at(IndexedQuery q, int ti) {
    Analyzer x = dart_analyzer(q.arena, q.doc->workspace, q.doc);
    return resolve(&x, ti);
}
IndexedHover indexed_hover(IndexedQuery q) {
    IndexedHover info = {0};
    int ti = token_at(q.doc, q.line, q.col, NULL);
    Token t = tok_at(q.doc, ti);
    if (t.kind != TK_IDENT) return info;
    info.range = token_range(t);
    Resolved r = resolve_at(q, ti);
    if (r.local) {
        info.text =
            indexed_concat(q.arena, SV_LIT("```dart\n"), r.local->param ? SV_LIT("(parameter) ") : SV_LIT("(local) "),
                           r.type.len ? r.type : SV_LIT("var"), SV_LIT(" "), r.local->name, SV_LIT("\n```"));
        info.found = true;
        return info;
    }
    const Decl *shown[3];
    size_t n = 0;
    Str text = {0};
    for (size_t i = 0; i < r.decls.len && n < 3; i++) {
        const Decl *d = decl_of(r.decls.items[i]);
        bool duplicate = false;
        for (size_t j = 0; j < n; j++)
            if (sv_eq(shown[j]->container, d->container) && sv_eq(shown[j]->signature, d->signature)) duplicate = true;
        if (duplicate) continue;
        shown[n++] = d;
        if (text.len) str_append_cstr(&text, "\n\n---\n\n");
        str_append(&text, decl_markdown(q.arena, d));
    }
    info.found = n != 0;
    info.text = indexed_take(q.arena, &text);
    return info;
}
static StrView params_label(Arena *a, const Decl *d, IndexedStrings *params) {
    Str label = str_from_cstr("(");
    bool named_args = false, opt = false;
    for (size_t i = 0; i < d->params.len; i++) {
        Param p = d->params.items[i];
        if (i) str_append_cstr(&label, ", ");
        if (p.named && !named_args) {
            str_push(&label, '{');
            named_args = true;
        } else if (p.optional && !p.named && !opt) {
            str_push(&label, '[');
            opt = true;
        }
        str_append(&label, p.text);
        arena_push(a, params, p.text);
    }
    if (named_args) str_push(&label, '}');
    if (opt) str_push(&label, ']');
    str_push(&label, ')');
    return indexed_take(a, &label);
}
IndexedSignature indexed_signature(IndexedQuery q) {
    const Doc *doc = q.doc;
    int line = q.line, col = q.col;
    IndexedSignature sh = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return sh;
    const int i = token_index_at(doc, line, col) - 1;
    // The innermost unclosed `(` before the cursor.
    int depth = 0, commas = 0;
    int open = -1, arg_start = i + 1;
    for (int k = i; k >= 0; k--) {
        Token t = tok_at(doc, k);
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) depth++;
        if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) {
            if (depth == 0) {
                if (is_p(t, "(")) open = k;
                break;
            }
            depth--;
        }
        if (depth == 0 && is_p(t, ",")) {
            if (commas == 0) arg_start = k + 1;
            commas++;
        }
        if (t.line < line - 40) break;
    }
    if (open < 0) return sh;
    if (commas == 0) arg_start = open + 1;
    int callee = prev_sig(doc, open);
    if (callee >= 0 && is_p(tok_at(doc, callee), ">")) {
        int d = 0;
        while (callee >= 0) {
            if (is_p(tok_at(doc, callee), ">")) d++;
            if (is_p(tok_at(doc, callee), "<")) d--;
            if (d == 0) break;
            callee--;
        }
        callee = prev_sig(doc, callee);
    }
    if (callee < 0 || tok_at(doc, callee).kind != TK_IDENT) return sh;
    Resolved r = resolve_at(q, callee);
    const Decl *d = NULL;
    for (size_t j = 0; j < r.decls.len; j++)
        if (decl_of(r.decls.items[j])->has_params) {
            d = decl_of(r.decls.items[j]);
            break;
        }
    if (!d) return sh;
    StrView name = d->kind == DK_CONSTRUCTOR ? qualified(q.arena, d) : d->name;
    sh.label = indexed_concat(q.arena, name, params_label(q.arena, d, &sh.params));
    if (d->type.len && d->kind != DK_CONSTRUCTOR) sh.label = indexed_concat(q.arena, sh.label, SV_LIT(" → "), d->type);
    sh.documentation = render_doc(q.arena, d->doc);
    // A named argument picks its parameter; else the positional one by its index.
    int active = commas;
    const int a0 = next_sig(doc, arg_start - 1);
    if (a0 < nt(doc) && tok_at(doc, a0).kind == TK_IDENT && next_sig(doc, a0) < nt(doc) &&
        is_p(tok_at(doc, next_sig(doc, a0)), ":")) {
        for (size_t p = 0; p < d->params.len; p++) {
            if (d->params.items[p].named && sv_eq(d->params.items[p].name, tok_at(doc, a0).text)) active = (int)p;
        }
    } else {
        int positional = 0;
        for (size_t p = 0; p < d->params.len; p++) {
            if (d->params.items[p].named) continue;
            if (positional == commas) {
                active = (int)p;
                break;
            }
            positional++;
        }
    }
    sh.active_param = min_int(active, max_int(0, (int)d->params.len - 1));
    sh.found = true;
    return sh;
}

IndexedLocations indexed_definition(IndexedQuery q) {
    IndexedLocations out = {0};
    int ti = token_at(q.doc, q.line, q.col, NULL);
    if (ti < 0) return out;
    Resolved r = resolve_at(q, ti);
    if (r.local) {
        arena_push(q.arena, &out, ((IndexedLocation){SV_LIT(""), token_range(tok_at(q.doc, r.local->decl_tok))}));
        return out;
    }
    for (size_t i = 0; i < r.decls.len && out.len < 12; i++) {
        Ref ref = r.decls.items[i];
        const Decl *d = decl_of(ref);
        StrView path = ref.file == q.doc->decls ? SV_LIT("") : ref.file->path;
        bool seen = false;
        for (size_t j = 0; j < out.len; j++) {
            IndexedLocation prev = out.items[j];
            if (prev.range.line == d->line && prev.range.col == d->col && sv_eq(prev.path, path)) seen = true;
        }
        if (!seen) arena_push(q.arena, &out, ((IndexedLocation){path, {d->line, d->col, d->line, d->end_col}}));
    }
    return out;
}
IndexedReferences indexed_references(IndexedQuery q) {
    IndexedReferences out = {0};
    const Doc *doc = q.doc;
    int ti = token_at(doc, q.line, q.col, NULL);
    Token t = tok_at(doc, ti);
    if (t.kind != TK_IDENT || is_reserved(t.text)) return out;
    Resolved r = resolve_at(q, ti);
    int s = 0, e = nt(doc);
    int def_tok = -1;
    if (r.local) {
        s = min_int(r.local->scope_s, r.local->decl_tok);
        e = min_int(r.local->scope_e + 1, nt(doc));
        def_tok = r.local->decl_tok;
    }
    for (int i = s; i < e; i++) {
        Token x = tok_at(doc, i);
        if (x.kind != TK_IDENT || !sv_eq(x.text, t.text)) continue;
        if (r.local) {
            const int p = prev_sig(doc, i);
            if (p >= 0 && (is_p(tok_at(doc, p), ".") || is_p(tok_at(doc, p), "?.") || is_p(tok_at(doc, p), "..")))
                continue;
            if (i != def_tok && local_at(doc, i, t.text) != r.local) continue;
        }
        bool def = i == def_tok;
        for (size_t j = 0; j < doc->decls->decls.len; j++) {
            const Decl *d = &doc->decls->decls.items[j];
            if (d->line == x.line && d->col == x.col) def = true;
        }
        arena_push(q.arena, &out, ((IndexedReference){token_range(x), def}));
    }
    return out;
}
IndexedRenameTarget indexed_prepare_rename(IndexedQuery q) {
    Token t = tok_at(q.doc, token_at(q.doc, q.line, q.col, NULL));
    if (t.kind != TK_IDENT || is_reserved(t.text)) return (IndexedRenameTarget){0};
    return (IndexedRenameTarget){true, token_range(t), t.text};
}
IndexedEdits indexed_rename(IndexedQuery q, StrView name, Str *error) {
    IndexedEdits out = {0};
    if (!indexed_prepare_rename(q).found) {
        str_append_cstr(error, "nothing to rename here");
        return out;
    }
    bool valid = name.len && is_ident_start((unsigned char)name.ptr[0]) && !is_reserved(name);
    for (size_t i = 0; valid && i < name.len; i++)
        valid = is_ident_char((unsigned char)name.ptr[i]);
    if (!valid) {
        str_push(error, '`');
        str_append(error, name);
        str_append_cstr(error, "` is not a Dart identifier");
        return out;
    }
    IndexedReferences refs = indexed_references(q);
    for (size_t i = 0; i < refs.len; i++)
        arena_push(q.arena, &out, ((IndexedEdit){refs.items[i].range, name}));
    return out;
}
static void flush(Arena *a, IndexedFolds *out, int *s, int *e, const char *kind) {
    if (*s >= 0 && *e > *s) arena_push(a, out, ((IndexedFold){*s, *e, sv_from_cstr(kind)}));
    *s = *e = -1;
}
static int cmp_fold(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const IndexedFold *x = a, *y = b;
    return x->start_line != y->start_line ? x->start_line - y->start_line : y->end_line - x->end_line;
}
IndexedFolds indexed_folds(IndexedQuery q) {
    const Doc *doc = q.doc;
    IndexedFolds out = {0};
    for (int i = 0; i < nt(doc); i++) {
        Token t = tok_at(doc, i);
        if (!(is_p(t, "{") || is_p(t, "(") || is_p(t, "["))) continue;
        const int m = match_of(doc, i);
        if (m <= i) continue;
        const int a = t.line, b = tok_at(doc, m).line;
        if (b > a) arena_push(q.arena, &out, ((IndexedFold){a, b - 1 > a ? b - 1 : b, SV_LIT("")}));
    }
    // Comment runs and block comments, import runs.
    int run_start = -1, run_end = -1;
    int imp_start = -1, imp_end = -1;
    int prev_line = -1;
    for (int i = 0; i < nt(doc); i++) {
        Token t = tok_at(doc, i);
        const bool first_on_line = t.line != prev_line;
        prev_line = t.end_line;
        if (is_comment(t) && t.end_line > t.line)
            arena_push(q.arena, &out, ((IndexedFold){t.line, t.end_line, SV_LIT("comment")}));
        if (is_comment(t) && first_on_line && t.line == t.end_line) {
            if (run_start >= 0 && t.line == run_end + 1) {
                run_end = t.line;
            } else {
                flush(q.arena, &out, &run_start, &run_end, "comment");
                run_start = run_end = t.line;
            }
        } else if (first_on_line && !is_comment(t)) {
            flush(q.arena, &out, &run_start, &run_end, "comment");
        }
        if (first_on_line && (is_w(t, "import") || is_w(t, "export") || is_w(t, "part"))) {
            if (imp_start >= 0 && t.line <= imp_end + 2) {
                imp_end = t.line;
            } else {
                flush(q.arena, &out, &imp_start, &imp_end, "imports");
                imp_start = imp_end = t.line;
            }
        } else if (first_on_line && !is_comment(t)) {
            flush(q.arena, &out, &imp_start, &imp_end, "imports");
        }
    }
    flush(q.arena, &out, &run_start, &run_end, "comment");
    flush(q.arena, &out, &imp_start, &imp_end, "imports");
    sort_like_std(out.items, out.len, sizeof(IndexedFold), cmp_fold, NULL);
    size_t n = 0;
    for (size_t i = 0; i < out.len; i++)
        if (!n || out.items[n - 1].start_line != out.items[i].start_line) out.items[n++] = out.items[i];
    out.len = n;
    return out;
}
