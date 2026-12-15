#include "nix_parse_ast.h"

#include <string.h>

void nix_ast_init(NixAst *ast) { arena_init(&ast->arena); }
void nix_ast_free(NixAst *ast) { arena_free(&ast->arena); }

NixAstNode *nix_ast_new(NixAst *ast, NixAstKind kind, int start, int end) {
    NixAstNode *node = arena_alloc(&ast->arena, sizeof(*node));
    *node = (NixAstNode){
        .kind = kind, .start = start, .end = end, .open = -1, .close = -1,
        .arg_start = -1, .arg_end = -1, .formals_start = -1, .formals_end = -1,
        .cursed_or_end = -1, .nix_pos = -1,
    };
    return node;
}

StrView nix_ast_text(NixAst *ast, StrView text) {
    if (!text.len) return (StrView){0};
    return sv_make(arena_strndup(&ast->arena, text.ptr, text.len), text.len);
}

void *nix_ast_grow(NixAst *ast, const void *items, size_t used, size_t *capacity, size_t need, size_t size) {
    size_t cap = *capacity ? *capacity : 4;
    while (cap < need) cap = cap <= SIZE_MAX / 2 ? cap * 2 : need;
    void *copy = arena_alloc(&ast->arena, xmul(cap, size));
    if (used) memcpy(copy, items, xmul(used, size));
    *capacity = cap;
    return copy;
}
