#include "perl_lsp_help.h"

#include <ctype.h>

#include "perl_lsp_completion.h"
#include "perl_lsp_docs.h"
#include "perl_lsp_pod.h"
#include "tree_sitter/api.h"

static const PerlDecl *declaration(PerlLspDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

static Str variable_hover(const PerlLspTypeContext *ctx, StrView name, int line, int column) {
    if (!sv_starts_with(name, SV_LIT("$"))) return (Str)STR_INIT;
    Str type = perl_lsp_variable_type(ctx, name, line, column);
    if (!type.len) {
        str_free(&type);
        type = perl_lsp_variable_type(ctx, name, line, 1 << 20);
    }
    if (!type.len) return type;
    Str out = str_from_cstr("```perl\n");
    str_append(&out, name);
    str_append_cstr(&out, ": ");
    str_append(&out, str_view(&type));
    str_append_cstr(&out, "\n```");
    PerlLspDeclRefs refs = perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_PACKAGE, str_view(&type));
    for (size_t i = 0; i < refs.len; ++i) {
        Str summary = perl_pod_summary(str_view(&declaration(refs.items[i])->pod));
        const bool found = summary.len != 0;
        if (found) {
            str_append_cstr(&out, "\n\n");
            str_append(&out, str_view(&summary));
        }
        str_free(&summary);
        if (found) break;
    }
    array_free(&refs);
    str_free(&type);
    return out;
}

static Str builtin_hover(StrView name) {
    const PerlLspBuiltin *builtin = perl_lsp_find_builtin(name);
    if (!builtin) return (Str)STR_INIT;
    Str out = STR_INIT;
    str_appendf(&out, "```perl\n%s\n```\n\n%s\n\n*Perl builtin* (`perldoc -f %s`)",
                builtin->sig, builtin->doc, builtin->name);
    return out;
}

Str perl_lsp_hover_text(const PerlLspTypeContext *ctx, PerlLspTargetKind kind, StrView name,
                         StrView receiver, bool receiver_is_class, TSNode node, int line) {
    if (kind == PERL_TARGET_VARIABLE) {
        return variable_hover(ctx, name, line, (int)ts_node_start_point(node).column);
    }
    PerlLspDeclRefs refs = perl_lsp_resolve_target(ctx, kind, name, receiver, receiver_is_class, node);
    if (!refs.len) {
        array_free(&refs);
        return kind == PERL_TARGET_FUNCTION ? builtin_hover(name) : (Str)STR_INIT;
    }
    Str out = STR_INIT;
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < refs.len && strmap_len(&seen) < 3; ++i) {
        const PerlDecl *decl = declaration(refs.items[i]);
        Str key = str_from(str_view(&decl->qualified));
        str_append(&key, str_view(&decl->signature));
        bool added = false;
        strmap_put(&seen, str_view(&key), &added);
        str_free(&key);
        if (!added) continue;
        if (out.len) str_append_cstr(&out, "\n\n---\n\n");
        Str markdown = perl_lsp_decl_markdown(ctx->files, ctx->file_count, decl);
        str_append(&out, str_view(&markdown));
        str_free(&markdown);
    }
    strmap_free(&seen);
    array_free(&refs);
    return out;
}

static size_t find_call(StrView text, int *commas) {
    int depth = 0;
    char quote = 0;
    for (size_t i = text.len; i-- > 0;) {
        const char c = text.ptr[i];
        if (quote) {
            if (c == quote && (!i || text.ptr[i - 1] != '\\')) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == ')' || c == ']' || c == '}') {
            ++depth;
        } else if (c == '(' || c == '[' || c == '{') {
            if (!depth) return c == '(' ? i : SV_NPOS;
            --depth;
        } else if (!depth && c == ',') {
            ++*commas;
        } else if (!depth && c == ';') {
            break;
        }
    }
    return SV_NPOS;
}

static size_t skip_space(StrView text, size_t end) {
    while (end && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t')) --end;
    return end;
}

static bool name_byte(unsigned char c) { return isalnum(c) || c == '_' || c == ':' || c >= 0x80; }

static const PerlDecl *first_sub(PerlLspDeclRefs refs) {
    const PerlDecl *found = NULL;
    for (size_t i = 0; i < refs.len; ++i) {
        const PerlDecl *decl = declaration(refs.items[i]);
        if (decl->kind == PERL_DECL_SUB) {
            found = decl;
            break;
        }
    }
    array_free(&refs);
    return found;
}

static const PerlDecl *method_at(const PerlLspTypeContext *ctx, StrView text, size_t arrow, int line, StrView name) {
    bool class_name = false;
    Str receiver = perl_lsp_receiver_type(ctx, text, arrow, line, &class_name);
    const PerlDecl *found = NULL;
    if (receiver.len) {
        PerlLspDeclRefs refs = perl_lsp_members(ctx->files, ctx->file_count, str_view(&receiver), &name);
        if (refs.len) found = declaration(refs.items[0]);
        array_free(&refs);
    }
    str_free(&receiver);
    return found || class_name ? found :
           first_sub(perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_NAME, name));
}

static PerlSignatureHelp declaration_help(const PerlDecl *decl, int commas) {
    PerlSignatureHelp help = {.params = &decl->params};
    help.label = str_from(str_view(&decl->name));
    str_push(&help.label, '(');
    for (size_t i = 0; i < decl->params.len; ++i) {
        if (i) str_append_cstr(&help.label, ", ");
        str_append(&help.label, str_view(&decl->params.items[i]));
    }
    str_push(&help.label, ')');
    help.documentation = perl_lsp_doc_summary(decl);
    if (!help.documentation.len) {
        Str body = perl_lsp_doc_body(decl);
        str_append(&help.documentation, sv_sub(str_view(&body), 0, 300));
        str_free(&body);
    }
    if (decl->params.len) {
        const int last = (int)decl->params.len - 1;
        help.active_param = commas < last ? commas : last;
    }
    return help;
}

PerlSignatureHelp perl_lsp_signature_at(const PerlLspTypeContext *ctx, StrView text, int line) {
    int commas = 0;
    const size_t open = find_call(text, &commas);
    if (open == SV_NPOS) return (PerlSignatureHelp){0};
    const size_t end = skip_space(text, open);
    size_t start = end;
    while (start && name_byte((unsigned char)text.ptr[start - 1])) --start;
    const StrView name = sv_sub(text, start, end - start);
    if (!name.len) return (PerlSignatureHelp){0};
    const size_t arrow = skip_space(text, start);
    const PerlDecl *decl = NULL;
    if (arrow >= 2 && text.ptr[arrow - 1] == '>' && text.ptr[arrow - 2] == '-') {
        decl = method_at(ctx, text, arrow - 2, line, name);
    } else {
        decl = first_sub(perl_lsp_functions(ctx->files, ctx->file_count, ctx->document, ctx->package, name));
        if (!decl) {
            const PerlLspBuiltin *builtin = perl_lsp_find_builtin(name);
            if (builtin) {
                return (PerlSignatureHelp){.label = str_from_cstr(builtin->sig),
                                           .documentation = str_from_cstr(builtin->doc), .active_param = commas};
            }
        }
    }
    return decl ? declaration_help(decl, commas) : (PerlSignatureHelp){0};
}
