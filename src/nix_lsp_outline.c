#include "nix_lsp_outline.h"

#include "nix_lsp_navigation.h"

typedef NixAstNode Node;

enum {
    SYMBOL_FILE = 1, SYMBOL_FIELD = 8, SYMBOL_FUNCTION = 12, SYMBOL_VARIABLE = 13,
    SYMBOL_STRING = 15, SYMBOL_NUMBER = 16, SYMBOL_BOOLEAN = 17, SYMBOL_ARRAY = 18,
    SYMBOL_OBJECT = 19, SYMBOL_NULL = 21,
};

static int symbol_kind(const Node *node) {
    if (!node) return SYMBOL_VARIABLE;
    switch (node->kind) {
    case NIX_AST_LAMBDA: return SYMBOL_FUNCTION;
    case NIX_AST_ATTRS: return SYMBOL_OBJECT;
    case NIX_AST_LIST: return SYMBOL_ARRAY;
    case NIX_AST_STRING:
    case NIX_AST_IND_STRING: return SYMBOL_STRING;
    case NIX_AST_INT:
    case NIX_AST_FLOAT: return SYMBOL_NUMBER;
    case NIX_AST_PATH:
    case NIX_AST_S_PATH: return SYMBOL_FILE;
    case NIX_AST_VAR:
        if (sv_eq_cstr(node->name, "true") || sv_eq_cstr(node->name, "false")) return SYMBOL_BOOLEAN;
        if (sv_eq_cstr(node->name, "null")) return SYMBOL_NULL;
        return SYMBOL_VARIABLE;
    default:
        return SYMBOL_VARIABLE;
    }
}

typedef struct OutlineBuilder {
    NixLspText text;
    NixOutline *outline;
} OutlineBuilder;

static StrView save_text(OutlineBuilder *builder, const Str *text) {
    if (!text->len) return (StrView){0};
    return sv_make(arena_strndup(&builder->outline->arena, str_cstr(text), text->len), text->len);
}

static void outline_expr(OutlineBuilder *builder, const Node *node, int parent, int depth);

static void outline_assignment(OutlineBuilder *builder, const NixAstBinding *binding, int parent, int depth,
                               bool is_let) {
    const NixAstAttrNames path = binding->path;
    if (!path.len) return;
    Str name = STR_INIT;
    for (size_t i = 0; i < path.len; ++i) {
        const NixAstAttrName *attr = &path.items[i];
        if (i) str_push(&name, '.');
        str_append(&name, attr->dynamic ? nix_lsp_slice(builder->text, attr->start, attr->end) : attr->name);
    }
    if (!name.len) {
        str_free(&name);
        return;
    }
    const Node *value = binding->value;
    const int kind = is_let && (!value || value->kind != NIX_AST_LAMBDA) ? SYMBOL_VARIABLE : symbol_kind(value);
    const int index = (int)builder->outline->symbols.len;
    const NixOutlineSymbol symbol = {
        .name = save_text(builder, &name), .detail = is_let ? SV_LIT("let") : (StrView){0}, .kind = kind,
        .start = binding->start, .end = binding->end, .selection_start = path.items[0].start,
        .selection_end = path.items[path.len - 1].end, .parent = parent,
    };
    array_push(&builder->outline->symbols, symbol);
    str_free(&name);

    while (value && value->kind == NIX_AST_LAMBDA) value = value->body;
    if (value && (value->kind == NIX_AST_ATTRS || value->kind == NIX_AST_LET || value->kind == NIX_AST_CALL ||
                  (value->kind == NIX_AST_BIN_OP && sv_eq_cstr(value->text, "//"))))
        outline_expr(builder, value, index, depth + 1);
}

static void outline_inherit(OutlineBuilder *builder, const NixAstBinding *binding, int parent, bool is_let) {
    StrView detail = SV_LIT("inherit");
    if (binding->kind == NIX_AST_BINDING_INHERIT_FROM) {
        Str from = nix_lsp_one_line(nix_lsp_slice(builder->text, binding->from->start, binding->from->end), 40);
        Str label = STR_INIT;
        str_append(&label, SV_LIT("inherit ("));
        str_append(&label, str_view(&from));
        str_push(&label, ')');
        detail = save_text(builder, &label);
        str_free(&label);
        str_free(&from);
    }
    for (size_t i = 0; i < binding->path.len; ++i) {
        const NixAstAttrName *attr = &binding->path.items[i];
        if (attr->missing || !attr->name.len) continue;
        const NixOutlineSymbol symbol = {
            .name = attr->name, .detail = detail, .kind = is_let ? SYMBOL_VARIABLE : SYMBOL_FIELD,
            .start = attr->start, .end = attr->end, .selection_start = attr->start, .selection_end = attr->end,
            .parent = parent,
        };
        array_push(&builder->outline->symbols, symbol);
    }
}

static void outline_bindings(OutlineBuilder *builder, const Node *node, int parent, int depth, bool is_let) {
    for (size_t i = 0; i < node->bindings.len; ++i) {
        const NixAstBinding *binding = &node->bindings.items[i];
        if (binding->kind == NIX_AST_BINDING_ASSIGN) outline_assignment(builder, binding, parent, depth, is_let);
        else outline_inherit(builder, binding, parent, is_let);
    }
}

static void outline_expr(OutlineBuilder *builder, const Node *node, int parent, int depth) {
    if (!node || depth > 64 || builder->outline->symbols.len > 5000) return;
    switch (node->kind) {
    case NIX_AST_LAMBDA:
    case NIX_AST_WITH:
    case NIX_AST_ASSERT:
        outline_expr(builder, node->body, parent, depth + 1);
        break;
    case NIX_AST_LET:
        outline_bindings(builder, node, parent, depth, true);
        outline_expr(builder, node->body, parent, depth + 1);
        break;
    case NIX_AST_ATTRS:
        outline_bindings(builder, node, parent, depth, false);
        break;
    case NIX_AST_CALL:
        // mkDerivation { ... } or mkDerivation (finalAttrs: { ... }).
        for (size_t i = 1; i < node->kids.len; ++i) {
            const Node *arg = node->kids.items[i];
            if (arg->kind == NIX_AST_ATTRS || arg->kind == NIX_AST_LAMBDA)
                outline_expr(builder, arg, parent, depth + 1);
        }
        break;
    case NIX_AST_BIN_OP:
        if (sv_eq_cstr(node->text, "//")) {
            outline_expr(builder, node->kids.items[0], parent, depth + 1);
            outline_expr(builder, node->kids.items[1], parent, depth + 1);
        }
        break;
    default:
        break;
    }
}

NixOutline nix_lsp_outline(NixLspText text, const Node *root) {
    NixOutline out = {0};
    arena_init(&out.arena);
    OutlineBuilder builder = {text, &out};
    outline_expr(&builder, root, -1, 0);
    return out;
}

void nix_lsp_outline_free(NixOutline *outline) {
    array_free(&outline->symbols);
    arena_free(&outline->arena);
}

typedef struct FoldBuilder {
    NixLspText text;
    IntMap seen;
    NixFoldRanges out;
} FoldBuilder;

static void add_fold(FoldBuilder *builder, int start, int end, bool comment) {
    if (end <= start) return;
    const uint64_t key = ((uint64_t)(uint32_t)start << 32) | (uint32_t)end;
    bool added;
    intmap_put(&builder->seen, key, &added);
    if (added) array_push(&builder->out, ((NixFoldRange){start, end, comment}));
}

static int fold_line(const FoldBuilder *builder, int pos) {
    int line, column;
    nix_lsp_position(builder->text, pos, &line, &column);
    return line;
}

static void fold_offsets(FoldBuilder *builder, int start, int end) {
    add_fold(builder, fold_line(builder, start), fold_line(builder, end) - 1, false);
}

static bool fold_node(Node *node, void *context) {
    FoldBuilder *builder = context;
    switch (node->kind) {
    case NIX_AST_ATTRS:
    case NIX_AST_LET:
        if (node->open >= 0 && node->close >= 0) fold_offsets(builder, node->open, node->close);
        break;
    case NIX_AST_LIST:
    case NIX_AST_IND_STRING:
        fold_offsets(builder, node->start, node->end - 1);
        break;
    case NIX_AST_LAMBDA:
        if (node->has_formals) fold_offsets(builder, node->formals_start, node->formals_end - 1);
        break;
    default:
        break;
    }
    return true;
}

static void fold_comments(FoldBuilder *builder, const NixParseComment *comments, size_t count) {
    for (size_t i = 0; i < count;) {
        const int start = fold_line(builder, comments[i].start);
        if (comments[i].block) {
            add_fold(builder, start, fold_line(builder, comments[i].end), true);
            ++i;
            continue;
        }
        int end = start;
        ++i;
        while (i < count && !comments[i].block) {
            const int next = fold_line(builder, comments[i].start);
            if (next != end + 1) break;
            end = next;
            ++i;
        }
        add_fold(builder, start, end, true);
    }
}

static int compare_folds(const void *lhs, const void *rhs) {
    const NixFoldRange *a = lhs, *b = rhs;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (b->end_line > a->end_line) - (b->end_line < a->end_line);
}

NixFoldRanges nix_lsp_folds(NixLspText text, const NixParseResult *parse) {
    FoldBuilder builder = {.text = text};
    intmap_init(&builder.seen, sizeof(bool));
    nix_lsp_walk(parse->root, fold_node, &builder);
    fold_comments(&builder, parse->comments, parse->comment_count);
    intmap_free(&builder.seen);
    if (builder.out.len > 1) qsort(builder.out.items, builder.out.len, sizeof(*builder.out.items), compare_folds);
    return builder.out;
}

void nix_lsp_folds_free(NixFoldRanges *folds) {
    array_free(folds);
}
