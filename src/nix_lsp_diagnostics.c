#include "nix_lsp_diagnostics.h"

#include "base/sort.h"
#include "nix_lsp_navigation.h"

typedef struct DiagnosticBuilder {
    NixLspText text;
    NixDiagnostics *out;
} DiagnosticBuilder;

static void add(DiagnosticBuilder *builder, int start, int end, NixDiagnosticSeverity severity,
                StrView code, StrView message, bool unnecessary, bool deprecated) {
    const NixDiagnostic diagnostic = {
        .range = nix_lsp_range(builder->text, start, end),
        .severity = severity, .code = code, .message = message,
        .unnecessary = unnecessary, .deprecated = deprecated,
    };
    array_push(&builder->out->items, diagnostic);
}

static StrView message_with_name(DiagnosticBuilder *builder, StrView prefix, StrView name, char quote) {
    const size_t size = prefix.len + name.len + 1;
    char *text = arena_alloc(&builder->out->arena, size);
    memcpy(text, prefix.ptr, prefix.len);
    if (name.len) memcpy(text + prefix.len, name.ptr, name.len);
    text[size - 1] = quote;
    return sv_make(text, size);
}

static void syntax_and_names(DiagnosticBuilder *builder, const NixParseResult *parse, const NixLspIndex *index) {
    const int cut = parse->has_syntax_error ? parse->syntax_error_offset : 1 << 30;
    for (size_t i = 0; i < parse->errors.len; ++i) {
        const NixParseDiagnostic *error = &parse->errors.items[i];
        if (!error->syntax && error->start >= cut) continue;
        add(builder, error->start, error->end, NIX_DIAGNOSTIC_ERROR, error->code, error->message, false, false);
    }
    for (size_t i = 0; i < parse->warnings.len; ++i) {
        const NixParseDiagnostic *warning = &parse->warnings.items[i];
        if (warning->start < cut)
            add(builder, warning->start, warning->end, NIX_DIAGNOSTIC_WARNING, warning->code, warning->message,
                false, false);
    }
    if (!parse->recovered) return;
    for (size_t i = 0; i < index->undefined.len; ++i) {
        const NixUse *use = &index->uses.items[index->undefined.items[i].use];
        if (use->start >= cut) continue;
        const StrView message = message_with_name(builder, SV_LIT("undefined variable '"), use->var->name, '\'');
        add(builder, use->start, use->end, NIX_DIAGNOSTIC_ERROR, SV_LIT("undefined-variable"), message, false, false);
    }
}

static void unused_definitions(DiagnosticBuilder *builder, const NixLspIndex *index) {
    for (size_t i = 0; i < index->defs.len; ++i) {
        const NixDef *def = index->defs.items[i];
        if (def->uses.len || !def->name.len || def->name.ptr[0] == '_') continue;
        if (def->kind == NIX_DEF_LET) {
            const StrView message = message_with_name(builder, SV_LIT("unused let binding '"), def->name, '\'');
            add(builder, def->name_start, def->name_end, NIX_DIAGNOSTIC_WARNING, SV_LIT("unused-let"), message,
                true, false);
        } else if (def->kind == NIX_DEF_FORMAL || def->kind == NIX_DEF_ARG) {
            const StrView message = message_with_name(builder, SV_LIT("unused function argument '"), def->name, '\'');
            add(builder, def->name_start, def->name_end, NIX_DIAGNOSTIC_HINT, SV_LIT("unused-argument"), message,
                true, false);
        }
    }
}

static bool scope_has_uses(const NixScope *scope) {
    for (size_t i = 0; i < strmap_len(&scope->vars); ++i) {
        NixDef *const *def = strmap_value_at(&scope->vars, i);
        if ((*def)->uses.len) return true;
    }
    return false;
}

static void unnecessary_scopes(DiagnosticBuilder *builder, const NixLspIndex *index) {
    for (size_t i = 0; i < index->withs.len; ++i) {
        const NixAstNode *node = index->withs.items[i];
        const NixScope *scope = nix_lsp_scope_of(index, node);
        if (!scope || scope->with_used) continue;
        const int end = node->kids.len && node->kids.items[0] ? node->kids.items[0]->end : node->start + 4;
        add(builder, node->start, end, NIX_DIAGNOSTIC_WARNING, SV_LIT("unused-with"),
            SV_LIT("nothing in this `with` is used: every name in its body is bound elsewhere"), true, false);
    }
    for (size_t i = 0; i < index->lets.len; ++i) {
        const NixAstNode *node = index->lets.items[i];
        if (!node->attrs.len && !node->dynamic_attrs.len)
            add(builder, node->start, node->start + 3, NIX_DIAGNOSTIC_HINT, SV_LIT("empty-let"), SV_LIT("empty let"),
                true, false);
    }
    for (size_t i = 0; i < index->rec_sets.len; ++i) {
        const NixAstNode *node = index->rec_sets.items[i];
        const NixScope *scope = nix_lsp_scope_of(index, node);
        if (scope && node->attrs.len && !scope_has_uses(scope))
            add(builder, node->start, node->start + 3, NIX_DIAGNOSTIC_HINT, SV_LIT("redundant-rec"),
                SV_LIT("`rec` is unnecessary: no attribute refers to another"), true, false);
    }
}

static bool deprecated_let(NixAstNode *node, void *context) {
    DiagnosticBuilder *builder = context;
    if (node->kind == NIX_AST_ATTRS && node->old_let)
        add(builder, node->start, node->start + 3, NIX_DIAGNOSTIC_WARNING, SV_LIT("deprecated-let"),
            SV_LIT("`let { ...; body = ...; }` is deprecated: use `let ... in ...`"), false, true);
    return true;
}

static void deprecated_syntax(DiagnosticBuilder *builder, const NixParseResult *parse, const NixLspIndex *index) {
    nix_lsp_walk(parse->root, deprecated_let, builder);
    for (size_t i = 0; i < index->uris.len; ++i) {
        const NixAstNode *uri = index->uris.items[i];
        const StrView message = message_with_name(builder,
            SV_LIT("unquoted URL literal (RFC 45): write it as a string, \""), uri->text, '"');
        add(builder, uri->start, uri->end, NIX_DIAGNOSTIC_WARNING, SV_LIT("url-literal"), message, false, true);
    }
}

static int compare_location(const void *lhs, const void *rhs, void *context) {
    (void)context;
    const NixDiagnostic *a = lhs, *b = rhs;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}

NixDiagnostics nix_lsp_diagnostics(NixLspText text, const NixParseResult *parse, const NixLspIndex *index) {
    NixDiagnostics out = {0};
    arena_init(&out.arena);
    DiagnosticBuilder builder = {text, &out};
    syntax_and_names(&builder, parse, index);
    if (!parse->has_syntax_error) {
        unused_definitions(&builder, index);
        unnecessary_scopes(&builder, index);
        deprecated_syntax(&builder, parse, index);
        sort_stable(out.items.items, out.items.len, sizeof(*out.items.items), compare_location, NULL);
    }
    return out;
}

void nix_lsp_diagnostics_free(NixDiagnostics *diagnostics) {
    array_free(&diagnostics->items);
    arena_free(&diagnostics->arena);
}

bool nix_lsp_diagnostic_fails(NixDiagnosticSeverity severity) {
    return severity == NIX_DIAGNOSTIC_ERROR || severity == NIX_DIAGNOSTIC_WARNING;
}

Str nix_lsp_format_diagnostic(StrView path, const NixDiagnostic *diagnostic) {
    const char *severity = diagnostic->severity == NIX_DIAGNOSTIC_ERROR ? "error" :
                           diagnostic->severity == NIX_DIAGNOSTIC_WARNING ? "warning" :
                           diagnostic->severity == NIX_DIAGNOSTIC_INFO ? "info" : "hint";
    Str text = STR_INIT;
    str_append(&text, path);
    str_appendf(&text, ":%d:%d: %s: ", diagnostic->range.line + 1, diagnostic->range.col + 1, severity);
    str_append(&text, diagnostic->message);
    str_append(&text, SV_LIT(" ["));
    str_append(&text, diagnostic->code);
    str_push(&text, ']');
    return text;
}
