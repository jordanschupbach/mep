#include "ocaml_lsp_diagnostics.h"

#include "base/sort.h"
#include "ocaml_lsp_index.h"
#include "ocaml_lsp_syntax.h"

typedef ARRAY(StrView) PathViews;

static PathViews path_views(const StrList *path) {
    PathViews views = {0};
    array_reserve(&views, path->len);
    for (size_t i = 0; i < path->len; ++i) array_push(&views, str_view(&path->items[i]));
    return views;
}

static bool covers_line(const OcamlSyntaxDiagnostics *syntax, uint32_t line) {
    for (size_t i = 0; i < syntax->len; ++i)
        if (syntax->items[i].start.row <= line && line <= syntax->items[i].end.row) return true;
    return false;
}

static void append_name(Str *message, const StrList *path, StrView name) {
    for (size_t i = 0; path && i < path->len; ++i) {
        str_append(message, str_view(&path->items[i]));
        str_push(message, '.');
    }
    str_append(message, name);
}

static OcamlDiagnostic at_node(TSNode node, OcamlDiagnosticSeverity severity, const char *code) {
    return (OcamlDiagnostic){.start = ts_node_start_point(node), .end = ts_node_end_point(node),
                             .severity = severity, .code = code};
}

static void add_deprecation(OcamlDiagnostics *out, TSNode node, const StrList *path, StrView name,
                            StrView deprecation) {
    OcamlDiagnostic diagnostic = at_node(node, OCAML_DIAGNOSTIC_WARNING, "deprecated");
    diagnostic.deprecated = true;
    append_name(&diagnostic.message, path, name);
    str_append_cstr(&diagnostic.message, " is deprecated");
    if (deprecation.len) {
        str_append_cstr(&diagnostic.message, ": ");
        str_append(&diagnostic.message, deprecation);
    } else {
        str_push(&diagnostic.message, '.');
    }
    array_push(out, diagnostic);
}

static bool known_members(const OcamlResolveScope *scope, OcamlModuleRef module, OcamlResolveModule info) {
    if (!info.has_path || info.opaque || info.include_types) return false;
    bool known = true;
    for (size_t i = 0; i < info.includes; ++i) {
        StrList name = ocaml_lsp_split_path(scope->include(module, i, false));
        PathViews path = path_views(&name);
        OcamlModuleRef included = ocaml_resolve_path(scope, path.items, path.len, 0);
        array_free(&path);
        strlist_free(&name);
        if (included) {
            const OcamlResolveModule members = scope->module(included);
            if (members.opaque || !members.has_path) known = false;
        } else {
            known = false;
        }
    }
    return known;
}

static void diagnose_qualified(OcamlDiagnostics *out, const OcamlResolveScope *scope,
                               const OcamlQualifiedReference *reference, uint32_t kinds) {
    PathViews path = path_views(&reference->path);
    OcamlModuleRef module = ocaml_resolve_at(scope, path.items, path.len, ts_node_start_byte(reference->node));
    array_free(&path);
    if (!module) return;
    OcamlFoundItem found = ocaml_resolve_find(scope, module, reference->name, kinds, 0);
    if (found.item.item) {
        if (found.item.deprecated)
            add_deprecation(out, reference->node, &reference->path, reference->name, found.item.deprecation);
        return;
    }
    const OcamlResolveModule info = scope->module(module);
    if (!known_members(scope, module, info)) return;
    OcamlDiagnostic diagnostic = at_node(reference->node,
        info.interface ? OCAML_DIAGNOSTIC_ERROR : OCAML_DIAGNOSTIC_WARNING, "unbound-value");
    diagnostic.message = str_from_cstr("Unbound value ");
    append_name(&diagnostic.message, &reference->path, reference->name);
    array_push(out, diagnostic);
}

static int compare_diagnostics(const void *a, const void *b, void *context) {
    (void)context;
    const TSPoint first = ((const OcamlDiagnostic *)a)->start;
    const TSPoint second = ((const OcamlDiagnostic *)b)->start;
    if (first.row != second.row) return (first.row > second.row) - (first.row < second.row);
    return (first.column > second.column) - (first.column < second.column);
}

OcamlDiagnostics ocaml_lsp_diagnostics(const OcamlDocument *document, const OcamlResolveScope *scope) {
    OcamlDiagnostics out = {0};
    OcamlSyntaxDiagnostics syntax = ocaml_lsp_syntax_diagnostics(ts_tree_root_node(document->tree),
        str_view(&document->source), document->lines.items, document->lines.len);
    for (size_t i = 0; i < syntax.len; ++i) {
        OcamlSyntaxDiagnostic *entry = &syntax.items[i];
        const OcamlDiagnostic diagnostic = {.start = entry->start, .end = entry->end,
            .severity = OCAML_DIAGNOSTIC_ERROR, .code = "syntax-error", .message = entry->message};
        array_push(&out, diagnostic);
        entry->message = (Str){0};
    }
    const OcamlLocalAnalysis *locals = &document->locals;
    for (size_t i = 0; i < locals->bindings.len; ++i) {
        const OcamlLocalBinding *binding = &locals->bindings.items[i];
        if (!binding->let_in || binding->references > 0 || !binding->name.len || binding->name.ptr[0] == '_')
            continue;
        OcamlDiagnostic diagnostic = at_node(binding->node, OCAML_DIAGNOSTIC_WARNING, "unused-variable");
        diagnostic.unnecessary = true;
        diagnostic.message = str_from_cstr("Unused variable ");
        str_append(&diagnostic.message, binding->name);
        str_push(&diagnostic.message, '.');
        array_push(&out, diagnostic);
    }
    const uint32_t kinds = (UINT32_C(1) << OCAML_INDEX_VALUE) | (UINT32_C(1) << OCAML_INDEX_EXTERNAL);
    for (size_t i = 0; i < locals->qualified_refs.len; ++i) {
        const OcamlQualifiedReference *reference = &locals->qualified_refs.items[i];
        if (!covers_line(&syntax, ts_node_start_point(reference->node).row))
            diagnose_qualified(&out, scope, reference, kinds);
    }
    for (size_t i = 0; i < locals->refs.len; ++i) {
        const OcamlLocalReference *reference = &locals->refs.items[i];
        if (reference->binding >= 0 || covers_line(&syntax, ts_node_start_point(reference->node).row)) continue;
        const OcamlFoundItem found = ocaml_resolve_unqualified(scope, reference->name, kinds,
                                                              ts_node_start_byte(reference->node), false);
        if (found.item.item && found.item.deprecated)
            add_deprecation(&out, reference->node, NULL, reference->name, found.item.deprecation);
    }
    ocaml_lsp_syntax_diagnostics_free(&syntax);
    sort_stable(out.items, out.len, sizeof *out.items, compare_diagnostics, NULL);
    return out;
}

void ocaml_lsp_diagnostics_free(OcamlDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

bool ocaml_lsp_diagnostic_fails(OcamlDiagnosticSeverity severity) {
    return severity == OCAML_DIAGNOSTIC_ERROR || severity == OCAML_DIAGNOSTIC_WARNING;
}

Str ocaml_lsp_format_diagnostic(StrView path, int line, int column, OcamlDiagnosticSeverity severity,
                               StrView message, StrView code) {
    const char *label = severity == OCAML_DIAGNOSTIC_ERROR ? "error" :
                        severity == OCAML_DIAGNOSTIC_WARNING ? "warning" :
                        severity == OCAML_DIAGNOSTIC_INFORMATION ? "info" : "hint";
    Str text = str_from(path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)line + 1, (long long)column + 1, label);
    str_append(&text, message);
    str_append_cstr(&text, " [");
    str_append(&text, code);
    str_push(&text, ']');
    return text;
}
