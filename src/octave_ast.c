#include "octave_ast.h"

int octave_ast_add(OctaveAst *ast, OctaveNodeKind kind, int first) {
    int id = (int)ast->len;
    OctaveAstNode node = {.kind = kind, .first = first, .last = -1, .tok = -1, .op = -1, .sep = -1, .name = -1};
    array_push(ast, node);
    return id;
}

void octave_ast_add_child(OctaveAst *ast, int parent, int child) {
    array_push(&ast->items[parent].kids, child);
}

void octave_ast_remove_first_child(OctaveAst *ast, int parent) {
    OctaveAstChildren *kids = &ast->items[parent].kids;
    if (!kids->len) return;
    --kids->len;
    if (kids->len) memmove(kids->items, kids->items + 1, kids->len * sizeof(*kids->items));
}

void octave_ast_free(OctaveAst *ast) {
    for (size_t i = 0; i < ast->len; ++i) array_free(&ast->items[i].kids);
    array_free(ast);
}

void octave_ast_clone(OctaveAst *destination, const OctaveAst *source) {
    array_reserve(destination, source->len);
    for (size_t i = 0; i < source->len; ++i) {
        OctaveAstNode node = source->items[i];
        const OctaveAstChildren *original = &source->items[i].kids;
        node.kids = (OctaveAstChildren){0};
        if (original->len) {
            array_reserve(&node.kids, original->len);
            memcpy(node.kids.items, original->items, original->len * sizeof(*original->items));
            node.kids.len = original->len;
        }
        array_push(destination, node);
    }
}
