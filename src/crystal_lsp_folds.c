#include "crystal_lsp_folds.h"

#include <stdlib.h>

#include "base/array.h"

typedef struct {
    int start, end;
    bool comment;
} Fold;

typedef struct {
    const CrystalFoldOps* ops;
    void* context;
    int line_count;
    ARRAY(Fold) folds;
} FoldWalk;

static bool is_foldable(CrystalFoldNode node) {
    switch (node.kind) {
    case CRYSTAL_NODE_If: return !node.ternary;
    case CRYSTAL_NODE_Def:
    case CRYSTAL_NODE_ClassDef:
    case CRYSTAL_NODE_ModuleDef:
    case CRYSTAL_NODE_EnumDef:
    case CRYSTAL_NODE_LibDef:
    case CRYSTAL_NODE_Macro:
    case CRYSTAL_NODE_Block:
    case CRYSTAL_NODE_Unless:
    case CRYSTAL_NODE_Case:
    case CRYSTAL_NODE_Select:
    case CRYSTAL_NODE_While:
    case CRYSTAL_NODE_Until:
    case CRYSTAL_NODE_ExceptionHandler:
    case CRYSTAL_NODE_ArrayLiteral:
    case CRYSTAL_NODE_HashLiteral:
    case CRYSTAL_NODE_NamedTupleLiteral:
    case CRYSTAL_NODE_TupleLiteral:
    case CRYSTAL_NODE_CStructOrUnionDef:
    case CRYSTAL_NODE_ProcLiteral:
    case CRYSTAL_NODE_StringInterpolation:
    case CRYSTAL_NODE_When:
    case CRYSTAL_NODE_Call:
    case CRYSTAL_NODE_Annotation: return true;
    default: return false;
    }
}

static StrView content(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i == line.len ? (StrView){0} : sv_make(line.ptr + i, line.len - i);
}

static void walk_fold(void* context, const void* node) {
    if (!node) return;
    FoldWalk* walk = context;
    if (is_foldable(walk->ops->node(node))) {
        int start, end;
        walk->ops->range(walk->context, node, &start, &end);
        if (end > start && end >= 0 && end < walk->line_count) {
            const StrView line = content(walk->ops->line(walk->context, (size_t)end));
            if (line.len && (sv_starts_with(line, SV_LIT("end")) ||
                             line.ptr[0] == '}' || line.ptr[0] == ']' || line.ptr[0] == ')')) --end;
        }
        if (end > start) array_push(&walk->folds, ((Fold){start, end, false}));
    }
    walk->ops->children(node, walk_fold, walk);
}

static int compare_folds(const void* left, const void* right) {
    const Fold* a = left;
    const Fold* b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->end != b->end) return a->end > b->end ? -1 : 1;
    return (int)a->comment - (int)b->comment;
}

void crystal_lsp_folds(const void* root, int line_count, const CrystalFoldOps* ops, void* context) {
    FoldWalk walk = {ops, context, line_count, ARRAY_INIT};
    walk_fold(&walk, root);
    int run = -1;
    for (int i = 0; i < line_count; ++i) {
        const StrView line = content(ops->line(context, (size_t)i));
        if (line.len && line.ptr[0] == '#') {
            if (run < 0) run = i;
        } else if (run >= 0) {
            if (i - run > 1) array_push(&walk.folds, ((Fold){run, i - 1, true}));
            run = -1;
        }
    }
    if (run >= 0 && line_count - run > 1) array_push(&walk.folds, ((Fold){run, line_count - 1, true}));
    if (walk.folds.len > 1) qsort(walk.folds.items, walk.folds.len, sizeof(Fold), compare_folds);
    for (size_t i = 0; i < walk.folds.len; ++i) {
        const Fold* fold = &walk.folds.items[i];
        if (i && compare_folds(fold - 1, fold) == 0) continue;
        ops->emit(context, fold->start, fold->end, fold->comment);
    }
    array_free(&walk.folds);
}
