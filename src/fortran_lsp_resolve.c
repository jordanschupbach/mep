#include "fortran_lsp_resolve.h"

static int lookup(const FortranResolveSource *s, int scope, StrView name, int depth) {
    if (depth > 64) return -1;
    for (int index = scope; index >= 0;) {
        FortranResolveScope current = s->scope(s->ctx, index);
        int local = s->name(s->ctx, index, name);
        if (local >= 0) {
            FortranResolveSymbol symbol = s->symbol(s->ctx, local);
            if (symbol.use) {
                size_t colon = sv_find_char(symbol.from, ':', 0);
                int module = s->module(s->ctx, sv_sub(symbol.from, 0, colon));
                if (module >= 0) {
                    StrView original = colon == SV_NPOS ? name : sv_tail(symbol.from, colon + 1);
                    int resolved = lookup(s, module, original, depth + 1);
                    if (resolved >= 0) return resolved;
                }
            }
            return local;
        }
        for (size_t i = 0; i < current.use_count; i++) {
            int module = s->module(s->ctx, s->use(s->ctx, index, i));
            if (module < 0 || module == index) continue;
            int direct = s->name(s->ctx, module, name);
            if (direct >= 0) return direct;
            if (s->scope(s->ctx, module).use_count) {
                int resolved = lookup(s, module, name, depth + 1);
                if (resolved >= 0 && s->symbol(s->ctx, resolved).scope != 0) return resolved;
            }
        }
        if (current.parent_module.ptr) {
            int parent = s->module(s->ctx, current.parent_module);
            if (parent >= 0 && parent != index) {
                int resolved = lookup(s, parent, name, depth + 1);
                if (resolved >= 0) return resolved;
            }
        }
        // Interface bodies have no host association but can see global names.
        if (current.parent < 0 && index != 0) return s->name(s->ctx, 0, name);
        index = current.parent;
    }
    return -1;
}

static int resolve_component(const FortranResolveSource *s, FortranResolveRef ref, const int *resolved, size_t count) {
    if (ref.base < 0 || (size_t)ref.base >= count || resolved[ref.base] < 0) return -1;
    StrView type = s->symbol(s->ctx, resolved[ref.base]).type;
    size_t open = sv_find_char(type, '(', 0);
    if (open == SV_NPOS || (!sv_starts_with(type, SV_LIT("type")) && !sv_starts_with(type, SV_LIT("class")))) return -1;
    size_t close = sv_find_char(type, ')', 0);
    int id = s->type(s->ctx, sv_sub(type, open + 1, close - open - 1));
    if (id < 0) return -1;
    FortranResolveComponents members = s->components(s->ctx, id);
    int found = -1;
    for (size_t i = 0; i < members.count; i++) {
        if (sv_eq(s->symbol(s->ctx, members.items[i]).name, ref.name)) found = members.items[i];
    }
    return found;
}

static int resolve_ref(const FortranResolveSource *s, int scope, FortranResolveRef ref,
                       const int *resolved, size_t count) {
    switch (ref.kind) {
        case FORTRAN_REF_KEYWORD:
        case FORTRAN_REF_LABEL:
        case FORTRAN_REF_CONSTRUCT:
            return -1;
        case FORTRAN_REF_MODULE:
            return s->module(s->ctx, ref.name) < 0 ? -1 : s->name(s->ctx, 0, ref.name);
        case FORTRAN_REF_COMPONENT:
            return resolve_component(s, ref, resolved, count);
        case FORTRAN_REF_TYPE: {
            int id = lookup(s, scope, ref.name, 0);
            return id >= 0 ? id : s->type(s->ctx, ref.name);
        }
        default:
            return lookup(s, scope, ref.name, 0);
    }
}

void fortran_resolve_refs(const FortranResolveSource *s) {
    ARRAY(int) resolved = ARRAY_INIT;
    for (size_t i = 0; i < s->stmt_count; i++) {
        FortranResolveStmt stmt = s->stmt(s->ctx, i);
        array_clear(&resolved);
        if (stmt.ref_count) array_reserve(&resolved, stmt.ref_count);
        for (size_t j = 0; j < stmt.ref_count; j++) {
            FortranResolveRef ref = s->ref(s->ctx, i, j);
            int id = resolve_ref(s, stmt.scope, ref, resolved.items, resolved.len);
            array_push(&resolved, id);
            if (ref.end.line != ref.pos.line) ref.end = (FortranSourcePos){ref.pos.line, ref.pos.col + (int)ref.name.len};
            s->emit(s->ctx, (int)i, &ref, id);
        }
    }
    array_free(&resolved);
}
