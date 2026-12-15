#include "perl_lsp_docs.h"

#include "perl_lsp_pod.h"

Str perl_lsp_doc_body(const PerlDecl *decl) {
    StrView pod = str_view(&decl->pod);
    const StrView name = str_view(&decl->name);
    if (!pod.len) return str_from(str_view(&decl->comment));

    const size_t newline = sv_find_char(pod, '\n', 0);
    if (decl->kind == PERL_DECL_PACKAGE) {
        if (newline == 7 + name.len && sv_starts_with(pod, SV_LIT("=head1 ")) &&
            sv_eq(sv_sub(pod, 7, name.len), name)) {
            pod = sv_tail(pod, newline + 1);
        }
    } else if (sv_starts_with(pod, SV_LIT("=head")) || sv_starts_with(pod, SV_LIT("=item"))) {
        const StrView title = sv_sub(pod, 0, newline);
        const size_t space = sv_find_char(title, ' ', 0);
        if (space != SV_NPOS) {
            Str heading = perl_pod_heading_name(sv_tail(title, space + 1));
            if (sv_eq(str_view(&heading), name)) pod = newline == SV_NPOS ? SV_LIT("") : sv_tail(pod, newline + 1);
            str_free(&heading);
        }
    }
    return perl_pod_markdown(pod);
}

Str perl_lsp_doc_summary(const PerlDecl *decl) {
    return perl_pod_summary(str_view(decl->pod.len ? &decl->pod : &decl->comment));
}

Str perl_lsp_decl_markdown(const PerlLspFile *const *files, size_t count, const PerlDecl *decl) {
    Str out = str_from_cstr("```perl\n");
    str_append(&out, str_view(&decl->signature));
    str_append_cstr(&out, "\n```");
    if (decl->kind == PERL_DECL_PACKAGE) {
        StrList bases = perl_lsp_bases(files, count, str_view(&decl->name));
        if (bases.len) {
            str_append_cstr(&out, "\n\nInherits from ");
            for (size_t i = 0; i < bases.len; ++i) {
                str_append_cstr(&out, i ? ", `" : "`");
                str_append(&out, str_view(&bases.items[i]));
                str_push(&out, '`');
            }
            str_push(&out, '.');
        }
        strlist_free(&bases);
    } else {
        str_append_cstr(&out, "\n\n*");
        str_append(&out, decl->container.len ? str_view(&decl->container) : SV_LIT("main"));
        str_push(&out, '*');
    }
    Str body = perl_lsp_doc_body(decl);
    if (body.len) {
        str_append_cstr(&out, "\n\n");
        str_append(&out, str_view(&body));
    }
    str_free(&body);
    return out;
}

static size_t last_pair(StrView text, StrView delimiter) {
    if (text.len < delimiter.len) return SV_NPOS;
    for (size_t i = text.len - delimiter.len + 1; i-- > 0;) {
        if (sv_starts_with(sv_tail(text, i), delimiter)) return i;
    }
    return SV_NPOS;
}

static StrView last_segment(StrView name) {
    const size_t separator = last_pair(name, SV_LIT("::"));
    return separator == SV_NPOS ? name : sv_tail(name, separator + 2);
}

static bool ends_with_parts(StrView qualified, StrView name) {
    return sv_eq(qualified, name) ||
           (qualified.len > name.len + 2 && sv_ends_with(qualified, name) &&
            sv_eq_cstr(sv_sub(qualified, qualified.len - name.len - 2, 2), "::"));
}

static const PerlDecl *declaration(PerlLspDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

typedef struct {
    PerlLspDeclRefs packages, members;
    StrMap seen;
} DocHits;

static void add_hit(DocHits *hits, PerlLspDeclRef ref) {
    const PerlDecl *decl = declaration(ref);
    Str key = str_from(str_view(&decl->qualified));
    str_push(&key, '\n');
    str_append(&key, str_view(&decl->signature));
    bool added = false;
    strmap_put(&hits->seen, str_view(&key), &added);
    str_free(&key);
    if (added) {
        PerlLspDeclRefs *list = decl->kind == PERL_DECL_PACKAGE ? &hits->packages : &hits->members;
        array_push(list, ref);
    }
}

static void member_hits(const PerlLspTypeContext *ctx, DocHits *hits, StrView owner, StrView member) {
    StrMap classes;
    strmap_init(&classes, sizeof(bool));
    if (perl_lsp_known_package(ctx->files, ctx->file_count, owner)) strmap_put(&classes, owner, NULL);
    PerlLspDeclRefs candidates = perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_NAME, last_segment(owner));
    for (size_t i = 0; i < candidates.len; ++i) {
        const PerlDecl *decl = declaration(candidates.items[i]);
        const StrView name = str_view(&decl->name);
        if (decl->kind == PERL_DECL_PACKAGE && ends_with_parts(name, owner)) strmap_put(&classes, name, NULL);
    }
    array_free(&candidates);
    for (size_t i = 0; i < strmap_len(&classes); ++i) {
        const StrView name = strmap_key_at(&classes, i);
        PerlLspDeclRefs members = perl_lsp_members(ctx->files, ctx->file_count, name, &member);
        for (size_t j = 0; j < members.len; ++j) add_hit(hits, members.items[j]);
        array_free(&members);
    }
    strmap_free(&classes);
}

static void name_hits(const PerlLspTypeContext *ctx, DocHits *hits, StrView member) {
    const size_t separator = last_pair(member, SV_LIT("::"));
    const StrView package = separator == SV_NPOS ? SV_LIT("") : sv_sub(member, 0, separator);
    PerlLspDeclRefs refs = perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_NAME, last_segment(member));
    for (size_t i = 0; i < refs.len; ++i) {
        const PerlDecl *decl = declaration(refs.items[i]);
        const bool matches = decl->kind == PERL_DECL_PACKAGE ? ends_with_parts(str_view(&decl->name), member) :
                             !package.len || ends_with_parts(str_view(&decl->container), package);
        if (matches) add_hit(hits, refs.items[i]);
    }
    array_free(&refs);
}

static void append_members(const PerlLspTypeContext *ctx, Str *out, StrView package) {
    PerlLspDeclRefs members = perl_lsp_members(ctx->files, ctx->file_count, package, NULL);
    bool first = true;
    for (size_t i = 0; i < members.len; ++i) {
        const PerlDecl *decl = declaration(members.items[i]);
        const StrView name = str_view(&decl->name);
        if (sv_starts_with(name, SV_LIT("_")) || sv_eq_cstr(name, "DESTROY")) continue;
        if (first) {
            str_append_cstr(out, "\n\n**Subs**\n");
            first = false;
        }
        str_append_cstr(out, "\n- `");
        str_append(out, str_view(&decl->signature));
        str_push(out, '`');
        Str summary = perl_lsp_doc_summary(decl);
        if (summary.len) {
            str_append_cstr(out, ": ");
            str_append(out, str_view(&summary));
        }
        str_free(&summary);
    }
    array_free(&members);
}

static void append_hit(const PerlLspTypeContext *ctx, Str *out, const PerlDecl *decl) {
    if (out->len) str_append_cstr(out, "\n\n---\n\n");
    str_append_cstr(out, "## ");
    str_append(out, str_view(&decl->qualified));
    str_append_cstr(out, "\n\n");
    Str markdown = perl_lsp_decl_markdown(ctx->files, ctx->file_count, decl);
    str_append(out, str_view(&markdown));
    str_free(&markdown);
    if (decl->kind == PERL_DECL_PACKAGE) append_members(ctx, out, str_view(&decl->name));
}

Str perl_lsp_doc_for(const PerlLspTypeContext *ctx, StrView name, int last_line) {
    name = sv_trim(name);
    while (name.len && (name.ptr[name.len - 1] == ')' || name.ptr[name.len - 1] == '(' ||
                        name.ptr[name.len - 1] == ';')) --name.len;
    const size_t arrow = last_pair(name, SV_LIT("->"));
    StrView owner = arrow == SV_NPOS ? SV_LIT("") : sv_trim(sv_sub(name, 0, arrow));
    StrView member = arrow == SV_NPOS ? name : sv_trim(sv_tail(name, arrow + 2));
    if (member.len && (member.ptr[0] == '&' || member.ptr[0] == '$')) member = sv_tail(member, 1);
    if (!member.len) return (Str)STR_INIT;

    Str inferred = STR_INIT;
    if (owner.len && owner.ptr[0] == '$') {
        if (ctx->document) inferred = perl_lsp_expression_type(ctx, owner, last_line + 1);
        owner = str_view(&inferred);
    }

    DocHits hits = {0};
    strmap_init(&hits.seen, sizeof(bool));
    if (owner.len) member_hits(ctx, &hits, owner, member);
    if (!hits.packages.len && !hits.members.len) name_hits(ctx, &hits, member);
    strmap_free(&hits.seen);
    str_free(&inferred);

    Str out = STR_INIT;
    StrMap packages;
    strmap_init(&packages, sizeof(bool));
    size_t shown = 0;
    for (size_t i = 0; i < hits.packages.len && shown < 20; ++i) {
        const PerlDecl *decl = declaration(hits.packages.items[i]);
        bool added = false;
        strmap_put(&packages, str_view(&decl->name), &added);
        if (!added) continue;
        append_hit(ctx, &out, decl);
        ++shown;
    }
    for (size_t i = 0; i < hits.members.len && shown < 20; ++i) {
        append_hit(ctx, &out, declaration(hits.members.items[i]));
        ++shown;
    }
    strmap_free(&packages);
    array_free(&hits.packages);
    array_free(&hits.members);
    return out;
}
