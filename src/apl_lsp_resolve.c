#include "apl_lsp_resolve.h"

#include "base/map.h"

static bool contains(const AplResolveDefinition *def, int line, int col) {
    return line >= def->line && line <= def->end_line &&
           (line != def->line || col >= def->col) && (line != def->end_line || col <= def->end_col);
}

int apl_lsp_enclosing_function(const AplResolveDocument *doc, int line, int col, bool tradfn_only) {
    int best = -1;
    for (size_t i = 0; i < doc->count; i++) {
        const AplResolveDefinition *def = &doc->definitions[i];
        const bool is_tradfn = def->kind == APL_DEF_TRADFN || def->kind == APL_DEF_TRADOP;
        const bool is_dfn = def->kind == APL_DEF_DFN || def->kind == APL_DEF_DOP;
        if ((!is_tradfn && (tradfn_only || !is_dfn)) || !contains(def, line, col)) continue;
        if (best < 0 || def->line >= doc->definitions[best].line) best = (int)i;
    }
    return best;
}

static const AplResolveDefinition *enclosing_namespace(const AplResolveDocument *doc, int line, int col) {
    for (size_t i = doc->count; i > 0; i--) {
        const AplResolveDefinition *def = &doc->definitions[i - 1];
        if ((def->kind == APL_DEF_NAMESPACE || def->kind == APL_DEF_CLASS) && contains(def, line, col)) return def;
    }
    return NULL;
}

StrView apl_lsp_strip_root(StrView name) {
    if (sv_starts_with(name, SV_LIT("##."))) return sv_tail(name, 3);
    if (sv_starts_with(name, SV_LIT("#."))) return sv_tail(name, 2);
    return name;
}

static bool matches(const AplResolveDefinition *def, StrView name, StrView qualified_suffix) {
    if (def->kind == APL_DEF_LABEL) return false;
    if (!qualified_suffix.len) return sv_eq(def->name, name);
    return sv_eq(def->qualified, name) || sv_ends_with(def->qualified, qualified_suffix);
}

void apl_lsp_resolve(const AplResolveDocument *doc, const AplResolveDocument *const *workspace, size_t count,
                     StrView raw_name, int line, int col, AplResolveVisit visit, void *context) {
    const StrView name = apl_lsp_strip_root(raw_name);
    const bool qualified = sv_find_char(name, '.', 0) != SV_NPOS;
    Str suffix = STR_INIT;
    Str preferred = STR_INIT;
    if (qualified) {
        str_push(&suffix, '.');
        str_append(&suffix, name);
    } else {
        const AplResolveDefinition *ns = enclosing_namespace(doc, line, col);
        if (ns) {
            str_append(&preferred, ns->qualified);
            str_push(&preferred, '.');
            str_append(&preferred, name);
        }
    }

    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    if (preferred.len) {
        for (size_t i = 0; i < doc->count; i++) {
            const AplResolveDefinition *def = &doc->definitions[i];
            if (matches(def, name, str_view(&suffix)) && sv_eq(def->qualified, str_view(&preferred))) {
                if (count) strmap_put(&seen, def->qualified, NULL);
                visit(doc, i, context);
            }
        }
    }
    for (size_t i = 0; i < doc->count; i++) {
        const AplResolveDefinition *def = &doc->definitions[i];
        if (!matches(def, name, str_view(&suffix)) ||
            (preferred.len && sv_eq(def->qualified, str_view(&preferred)))) continue;
        if (count) strmap_put(&seen, def->qualified, NULL);
        visit(doc, i, context);
    }

    Str key = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        const AplResolveDocument *other = workspace[i];
        if (!other || other == doc || (doc->path.len && sv_eq(doc->path, other->path))) continue;
        for (size_t j = 0; j < other->count; j++) {
            const AplResolveDefinition *def = &other->definitions[j];
            if (def->kind == APL_DEF_VARIABLE || !matches(def, name, str_view(&suffix))) continue;
            // Installed bindings and source copies with the same header count once.
            str_set(&key, def->qualified);
            str_push(&key, '\n');
            str_append(&key, def->header);
            bool added;
            strmap_put(&seen, str_view(&key), &added);
            if (added) visit(other, j, context);
        }
    }
    str_free(&key);
    strmap_free(&seen);
    str_free(&preferred);
    str_free(&suffix);
}
