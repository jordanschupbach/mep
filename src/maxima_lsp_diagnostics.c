#include "maxima_lsp_diagnostics.h"

#include "base/sort.h"
#include "maxima_lsp_position.h"

static MxLspSeverity parse_severity(StrView code) {
    if (sv_eq_cstr(code, "undeclared-operator")) return MX_LSP_INFORMATION;
    if (sv_eq_cstr(code, "missing-terminator")) return MX_LSP_WARNING;
    return MX_LSP_ERROR;
}

static int compare_diagnostics(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const MxLspIndexDiagnostic *a = left;
    const MxLspIndexDiagnostic *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    if (a->range.col != b->range.col) return a->range.col < b->range.col ? -1 : 1;
    return sv_cmp(a->code, b->code);
}

static void check_unused_locals(MxLspIndex *index) {
    for (size_t i = 0; i < index->bindings.len; ++i) {
        const MxLspBinding *binding = &index->bindings.items[i];
        // An initialized local may dynamically bind a setting for a callee.
        // Parameters belong to the interface even when the body ignores them.
        if (binding->kind != MX_BIND_LOCAL || binding->reads > 0 || binding->writes > 0 || binding->initialized ||
            binding->name.len == 0 || binding->name.ptr[0] == '_') continue;
        const StrView parts[] = {SV_LIT("`"), binding->name, SV_LIT("` is declared local here and never read.")};
        mx_lsp_index_diagnostic(index, binding->range, MX_LSP_INFORMATION, SV_LIT("unused-local"),
                                parts, sizeof(parts) / sizeof(parts[0]));
    }
}

static void check_arity(MxLspIndex *index, const MxLspOccurrence *occ, bool kills_definitions) {
    const MxLspBinding *binding = &index->bindings.items[occ->binding];
    if (binding->arity < 0 || binding->variadic || occ->quoted || kills_definitions) return;
    if (binding->kind != MX_BIND_FUNCTION && binding->kind != MX_BIND_MACRO) return;
    if (occ->argc >= binding->min_arity && occ->argc <= binding->arity) return;

    Str counts = STR_INIT;
    if (binding->min_arity != binding->arity) str_appendf(&counts, "%d to ", binding->min_arity);
    str_appendf(&counts, "%d argument%s, but this call passes %d.", binding->arity,
                binding->arity == 1 ? "" : "s", occ->argc);
    const StrView parts[] = {SV_LIT("`"), binding->signature, SV_LIT("` takes "), str_view(&counts)};
    mx_lsp_index_diagnostic(index, occ->range, MX_LSP_WARNING, SV_LIT("wrong-argument-count"),
                            parts, sizeof(parts) / sizeof(parts[0]));
    str_free(&counts);
}

static void check_unknown_call(MxLspIndex *index, const MxLspOccurrence *occ) {
    // Noun expressions are legal. Only flag a one-off near a core name.
    if (occ->quoted || occ->name.len < 4 || maxima_lsp_find_builtin(occ->name.ptr, occ->name.len)) return;
    size_t uses = 0;
    for (size_t i = 0; i < index->occurrences.len; ++i) {
        if (sv_eq(index->occurrences.items[i].name, occ->name) && ++uses > 1) return;
    }

    const char *closest = maxima_lsp_suggest_builtin(occ->name.ptr, occ->name.len);
    if (!closest || sv_eq_cstr(occ->name, closest)) return;
    const MaximaBuiltinDecl *near = maxima_lsp_find_builtin(closest, strlen(closest));
    if (!near || *near->package != '\0') return;

    const StrView parts[] = {
        SV_LIT("Nothing defines `"), occ->name,
        SV_LIT("`, so this stays an unevaluated expression. Did you mean `"), sv_from_cstr(closest), SV_LIT("`?"),
    };
    mx_lsp_index_diagnostic(index, occ->range, MX_LSP_INFORMATION, SV_LIT("unknown-function"),
                            parts, sizeof(parts) / sizeof(parts[0]));
}

static void check_load_targets(MxLspIndex *index, const MxLexToken *tokens, size_t count, StrView directory) {
    for (size_t i = 0; i < count; ++i) {
        const MxLexToken *arg = mx_lsp_load_argument(tokens + i, count - i);
        if (!arg) continue;

        // A bare package name is resolved on Maxima's own search path.
        const StrView target = arg->text;
        if (sv_find_any(target, "/.", 0) == SV_NPOS) continue;
        Str path = mx_lsp_existing_load_path(directory, target);
        const bool exists = path.len != 0;
        str_free(&path);
        if (exists) continue;

        const StrView parts[] = {
            SV_LIT("No file `"), target, SV_LIT("` next to this one; Maxima will look for it on its own search path."),
        };
        mx_lsp_index_diagnostic(index, arg->range, MX_LSP_INFORMATION, SV_LIT("missing-load-target"),
                                parts, sizeof(parts) / sizeof(parts[0]));
    }
}

void mx_lsp_diagnose(const MxDocument *doc, StrView directory, MxLspIndex *index) {
    for (size_t i = 0; i < doc->errors.len; ++i) {
        const MxLexError *error = &doc->errors.items[i];
        mx_lsp_index_diagnostic(index, error->range, parse_severity(error->code),
                                error->code, &error->message, 1);
    }
    mx_lsp_walk(doc, index);
    check_unused_locals(index);

    const MxLexResult *probe = &doc->probe;
    const MxLspParseFlags flags = mx_lsp_parse_flags(probe->tokens.items, probe->tokens.len);
    const bool check_unknown = doc->errors.len == 0 && !index->opaque && !flags.has_packages;
    for (size_t i = 0; i < index->occurrences.len; ++i) {
        const MxLspOccurrence *occ = &index->occurrences.items[i];
        if (!occ->is_call) continue;
        if (occ->binding >= 0) {
            check_arity(index, occ, flags.kills_definitions);
        } else if (check_unknown) {
            check_unknown_call(index, occ);
        }
    }
    if (directory.len != 0) check_load_targets(index, probe->tokens.items, probe->tokens.len, directory);
    sort_stable(index->diagnostics.items, index->diagnostics.len, sizeof(*index->diagnostics.items),
                compare_diagnostics, NULL);
}
