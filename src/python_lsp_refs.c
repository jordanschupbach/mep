#include "python_lsp_refs.h"
#include "python_lsp_types.h"
#include "python_node_queries.h"

#include "base/sort.h"
#include "python_lsp_vocab.h"

static void append(PythonReferences *out, PyPos pos, int end, bool write) {
    array_push(&out->refs, ((PythonReference){pos.line, pos.col, end, write}));
}

static void attribute_references(const PythonAttributeUses *uses, const PythonClass *cls,
                                 StrView name, PythonReferences *out) {
    if (cls) {
        for (size_t i = 0; i < cls->members.len; ++i) {
            const PythonClassMember *member = &cls->members.items[i];
            if (!sv_eq(str_view(&member->name), name)) continue;
            append(out, member->pos, member->pos.col + (int)member->name.len, true);
        }
    } else {
        out->rename_blocked_reason = str_from_cstr("the owner of this attribute is not defined in this file");
    }
    // Attribute use locations are intentionally file-wide, without guessing
    // the receiver type of each occurrence.
    for (size_t i = 0; i < uses->len; ++i) {
        const PythonAttributeUse *use = &uses->items[i];
        if (sv_eq(str_view(&use->name), name)) append(out, use->pos, use->pos.col + (int)use->name.len, false);
    }
}

static void name_references(const PythonLspAnalysis *analysis, const PythonNameHit *hit, PythonReferences *out) {
    PyPos pos = {hit->pos.line, hit->pos.col};
    const PythonBindingTable *table = &analysis->bindings;
    int scope = python_scope_at(&analysis->scopes, pos);
    int index = python_scope_resolve(&analysis->scopes, scope, hit->name, true);
    if (index < 0) {
        out->rename_blocked_reason = str_from_cstr("'");
        str_append(&out->rename_blocked_reason, hit->name);
        str_append_cstr(&out->rename_blocked_reason,
                        python_lsp_is_builtin(hit->name) ? "' is a Python builtin" : "' is not defined here");
        append(out, pos, hit->end_col, false);
        return;
    }

    int owner = table->bound.items[index].scope;
    const PythonBindingIndices *bindings = &analysis->scopes.items[owner].bindings;
    for (size_t i = 0; i < bindings->len; ++i) {
        const PythonBinding *binding = &table->bound.items[bindings->items[i]];
        if (sv_eq(str_view(&binding->name), hit->name)) append(out, binding->pos, binding->end_col, true);
    }
    for (size_t i = 0; i < table->reads.len; ++i) {
        const PythonUse *use = &table->reads.items[i];
        if (use->binding < 0 || !sv_eq(str_view(&use->name), hit->name)) continue;
        if (table->bound.items[use->binding].scope == owner) append(out, use->pos, use->end_col, false);
    }
}

static int compare_position(const void *left, const void *right, void *context) {
    (void)context;
    const PythonReference *a = left, *b = right;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->col_start > b->col_start) - (a->col_start < b->col_start);
}

PythonReferences python_lsp_references(const PythonLspAnalysis *analysis, const PythonParseResult *parse,
                                       PythonPosition pos) {
    PythonReferences out = {0};
    if (python_cursor_in_text(parse->module, &parse->lex, pos)) return out;
    PythonNameHit hit = python_node_name_at(parse->module, (PyPos){pos.line, pos.col});
    if (!hit.found) return out;
    out.name = hit.name;
    if (hit.is_attribute) {
        int scope = python_scope_at(&analysis->scopes, (PyPos){hit.pos.line, hit.pos.col});
        Str type = python_lsp_receiver_type(analysis, hit.owner, scope);
        const PythonClass *cls = python_class_named(&analysis->classes, str_view(&type));
        str_free(&type);
        attribute_references(&analysis->attributes, cls, hit.name, &out);
    } else {
        name_references(analysis, &hit, &out);
    }
    sort_stable(out.refs.items, out.refs.len, sizeof(*out.refs.items), compare_position, NULL);
    size_t keep = 0;
    for (size_t i = 0; i < out.refs.len; ++i) {
        const PythonReference *ref = &out.refs.items[i];
        if (keep && !compare_position(ref, &out.refs.items[keep - 1], NULL)) {
            out.refs.items[keep - 1].is_write |= ref->is_write;
        } else {
            out.refs.items[keep++] = *ref;
        }
    }
    out.refs.len = keep;
    return out;
}

void python_lsp_references_free(PythonReferences *references) {
    array_free(&references->refs);
    str_free(&references->rename_blocked_reason);
}
