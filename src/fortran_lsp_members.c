#include "fortran_lsp_members.h"

#include "base/map.h"
#include "fortran_lsp_text.h"

enum { MAX_INHERITANCE = 128 };

static const FortranLookupTarget missing = {NULL, -1};

int fortran_member_scope(const FortranMembersOps *ops, FortranLookupTarget target) {
    FortranMemberSymbol s = ops->symbol(target.doc, target.symbol);
    if (s.scope >= 0) return s.scope;
    if (s.owner >= 0) return ops->symbol(target.doc, s.owner).scope;
    return 0;
}

static FortranLookupTarget find_type(const FortranMembersOps *ops, const void *doc, int scope, StrView name) {
    if (!name.len) return missing;
    FortranLookupTarget target = fortran_lookup_in(ops->lookup, doc, scope, name, 0);
    if (target.doc && ops->symbol(target.doc, target.symbol).kind == FORTRAN_SYMBOL_TYPE) return target;
    int local = ops->local_type(doc, name);
    if (local >= 0) return (FortranLookupTarget){doc, local};
    return ops->imported_type(doc, name);
}

static FortranLookupTarget parent_type(const FortranMembersOps *ops, FortranLookupTarget type) {
    FortranMemberSymbol ts = ops->symbol(type.doc, type.symbol);
    FortranLookupTarget parent = find_type(ops, type.doc, fortran_member_scope(ops, type), ts.extends);
    return parent.doc == type.doc && parent.symbol == type.symbol ? missing : parent;
}

FortranLookupTarget fortran_type_of(const FortranMembersOps *ops, FortranLookupTarget target) {
    if (!target.doc || target.symbol < 0) return missing;
    FortranMemberSymbol symbol = ops->symbol(target.doc, target.symbol);
    Str name = fortran_lsp_type_name(symbol.type);
    if (!name.len && symbol.kind == FORTRAN_SYMBOL_FUNCTION && symbol.unit >= 0) {
        int result = ops->lookup->name(target.doc, symbol.unit, symbol.result.len ? symbol.result : symbol.name);
        if (result >= 0) {
            str_free(&name);
            name = fortran_lsp_type_name(ops->symbol(target.doc, result).type);
        }
    }
    FortranLookupTarget type = find_type(ops, target.doc, fortran_member_scope(ops, target), str_view(&name));
    str_free(&name);
    return type;
}

FortranLookupTarget fortran_member_of(const FortranMembersOps *ops, FortranLookupTarget type, StrView name) {
    for (int depth = 0; type.doc && type.symbol >= 0 && depth <= MAX_INHERITANCE; depth++) {
        FortranResolveComponents members = ops->components(type.doc, type.symbol);
        for (size_t i = 0; i < members.count; i++) {
            int id = members.items[i];
            if (sv_eq(ops->symbol(type.doc, id).name, name)) return (FortranLookupTarget){type.doc, id};
        }
        type = parent_type(ops, type);
    }
    return missing;
}

void fortran_type_members(const FortranMembersOps *ops, FortranLookupTarget type, FortranMemberEmit emit, void *ctx) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (int depth = 0; type.doc && type.symbol >= 0 && depth <= MAX_INHERITANCE; depth++) {
        FortranResolveComponents members = ops->components(type.doc, type.symbol);
        for (size_t i = 0; i < members.count; i++) {
            int id = members.items[i];
            bool added;
            strmap_put(&seen, ops->symbol(type.doc, id).name, &added);
            if (added) emit(ctx, (FortranLookupTarget){type.doc, id});
        }
        type = parent_type(ops, type);
    }
    strmap_free(&seen);
}

void fortran_constructor_members(const FortranMembersOps *ops, FortranLookupTarget type, FortranMemberEmit emit, void *ctx) {
    FortranLookupTarget chain[MAX_INHERITANCE + 1];
    size_t count = 0;
    while (type.doc && type.symbol >= 0 && count < sizeof chain / sizeof *chain) {
        chain[count++] = type;
        type = parent_type(ops, type);
    }
    while (count) {
        type = chain[--count];
        FortranResolveComponents members = ops->components(type.doc, type.symbol);
        for (size_t i = 0; i < members.count; i++) {
            int id = members.items[i];
            if (ops->symbol(type.doc, id).kind == FORTRAN_SYMBOL_COMPONENT) emit(ctx, (FortranLookupTarget){type.doc, id});
        }
    }
}

FortranLookupTarget fortran_resolve_member_chain(const FortranMembersOps *ops, const void *doc, int scope,
                                                 const StrList *chain) {
    if (!chain->len) return missing;
    FortranLookupTarget target = fortran_lookup_in(ops->lookup, doc, scope, str_view(&chain->items[0]), 0);
    for (size_t i = 1; i < chain->len && target.doc; i++) {
        target = fortran_member_of(ops, fortran_type_of(ops, target), str_view(&chain->items[i]));
    }
    return target;
}

FortranLookupTarget fortran_target_at(const FortranMembersOps *ops, const FortranRefSource *refs, int scope,
                                      StrView line, int row, int col, FortranRefSpan *span) {
    const void *doc = refs->ctx;
    for (size_t i = 0; i < refs->reference_count; i++) {
        FortranReferenceView ref = refs->reference(doc, i);
        if (!ref.module || ref.symbol >= 0 || ref.span.line != row ||
            col < ref.span.start || col > ref.span.end) continue;
        const void *imported = ops->lookup->import(doc, ref.name);
        if (!imported) continue;
        int id = ops->lookup->name(imported, 0, ref.name);
        if (id < 0) continue;
        if (span) *span = ref.span;
        return (FortranLookupTarget){imported, id};
    }
    int symbol = fortran_symbol_at(refs, row, col, span);
    if (symbol >= 0) return fortran_follow_use(ops->lookup, doc, symbol, 0);
    int start, end;
    StrView word = fortran_lsp_word_at(line, col, &start, &end);
    if (!word.len || (word.ptr[0] >= '0' && word.ptr[0] <= '9') || fortran_lsp_in_comment(line, start)) return missing;
    if (span) *span = (FortranRefSpan){row, start, end};
    Str name = str_from(word);
    str_ascii_lower(&name);
    int percent = start - 1;
    while (percent >= 0 && line.ptr[percent] == ' ') percent--;
    FortranLookupTarget target;
    if (percent >= 0 && line.ptr[percent] == '%') {
        StrList chain = fortran_lsp_member_chain(line, percent);
        FortranLookupTarget base = fortran_resolve_member_chain(ops, doc, scope, &chain);
        target = fortran_member_of(ops, fortran_type_of(ops, base), str_view(&name));
        strlist_free(&chain);
    } else {
        target = fortran_lookup_in(ops->lookup, doc, scope, str_view(&name), 0);
    }
    str_free(&name);
    return target;
}

static bool is_procedure(const FortranMembersOps *ops, FortranLookupTarget target) {
    if (!target.doc || target.symbol < 0) return false;
    FortranSymbolKind kind = ops->symbol(target.doc, target.symbol).kind;
    return kind == FORTRAN_SYMBOL_FUNCTION || kind == FORTRAN_SYMBOL_SUBROUTINE || kind == FORTRAN_SYMBOL_ENTRY;
}

static FortranLookupTarget procedure_named(const FortranMembersOps *ops, FortranLookupTarget from, StrView name) {
    return fortran_lookup_in(ops->lookup, from.doc, fortran_member_scope(ops, from), name, 0);
}

void fortran_overloads(const FortranMembersOps *members, const FortranOverloadOps *ops,
                       FortranLookupTarget target, FortranLookupTarget via, StrView called, void *ctx) {
    if (!target.doc || target.symbol < 0) return;
    FortranMemberSymbol symbol = members->symbol(target.doc, target.symbol);
    FortranCallableSymbol callable = ops->callable(target);
    StrView name = called.len ? called : callable.spelling;
    if (is_procedure(members, target)) {
        ops->procedure(ctx, target, missing, name, FORTRAN_OVERLOAD_NONE, false);
    } else if (symbol.kind == FORTRAN_SYMBOL_INTERFACE ||
               (symbol.kind == FORTRAN_SYMBOL_TYPE && callable.specifics->len)) {
        for (size_t i = 0; i < callable.specifics->len; i++) {
            FortranLookupTarget proc = procedure_named(members, target, str_view(&callable.specifics->items[i]));
            if (is_procedure(members, proc)) {
                ops->procedure(ctx, proc, missing, name, FORTRAN_OVERLOAD_SPECIFIC,
                               symbol.kind == FORTRAN_SYMBOL_INTERFACE);
            }
        }
    } else if (symbol.kind == FORTRAN_SYMBOL_TYPE) {
        ops->constructor(ctx, target, name);
    } else if (symbol.kind == FORTRAN_SYMBOL_BINDING) {
        if (callable.generic_binding) {
            FortranLookupTarget type = via.doc && via.symbol >= 0 ? via : (FortranLookupTarget){target.doc, symbol.owner};
            for (size_t i = 0; i < callable.specifics->len; i++) {
                FortranLookupTarget binding = fortran_member_of(members, type, str_view(&callable.specifics->items[i]));
                if (!binding.doc || binding.symbol < 0) continue;
                FortranLookupTarget proc = procedure_named(members, binding, ops->callable(binding).target);
                if (is_procedure(members, proc)) ops->procedure(ctx, proc, binding, name, FORTRAN_OVERLOAD_BINDING, true);
            }
        } else {
            FortranLookupTarget proc = procedure_named(members, target, callable.target);
            if (is_procedure(members, proc)) ops->procedure(ctx, proc, target, name, FORTRAN_OVERLOAD_NONE, false);
        }
    }
}
