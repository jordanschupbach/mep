#include "fortran_lsp_use.h"

void fortran_uses_free(FortranUses *uses) {
    for (size_t i = 0; i < uses->len; i++) {
        FortranUseEntry *entry = &uses->items[i];
        str_free(&entry->module);
        strmap_free(&entry->renamed);
    }
    array_free(uses);
}

void fortran_uses_add(FortranUses *uses, StrView module, bool only, size_t count, void *ctx,
                      FortranUseEntity (*entity)(void *ctx, size_t index),
                      void (*alias)(void *ctx, const FortranSpecialEntity *entity, StrView from)) {
    FortranUseEntry entry = {.module = str_from(module), .only = only};
    strmap_init(&entry.renamed, sizeof(bool));
    Str from = str_from(module);
    for (size_t i = 0; i < count; i++) {
        FortranUseEntity item = entity(ctx, i);
        if (item.original.len) {
            strmap_put(&entry.renamed, item.original, NULL);
            str_push(&from, ':');
            str_append(&from, item.original);
        }
        alias(ctx, &item.entity, str_view(&from));
        str_truncate(&from, module.len);
    }
    str_free(&from);
    array_push(uses, entry);
}

void fortran_use_declaration(FortranUses *uses, StrView module, bool only, bool intrinsic,
                             size_t count, const FortranUseDeclarationOps *ops, void *ctx) {
    FortranUsePolicy policy = fortran_declare_use(module, ops->known_local(ctx, module), only, intrinsic);
    if (policy.opaque) ops->opaque(ctx);
    if (policy.search_external) ops->import_module(ctx, module);
    fortran_uses_add(uses, module, only, count, ctx, ops->entity, ops->alias);
}
