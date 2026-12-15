#include "julia_lsp_folds.h"

#include "base/map.h"

typedef ARRAY(JuliaWireFold) FoldList;

static void append_fold(FoldList *folds, IntMap *seen, const JuliaLspSource *source,
                        uint32_t begin, uint32_t end, bool keep_last, StrView kind) {
    int first, last, column;
    julia_lsp_source_position(source, begin, &first, &column);
    julia_lsp_source_position(source, end, &last, &column);
    if (keep_last) --last;
    if (last <= first) return;
    uint64_t key = ((uint64_t)(uint32_t)first << 32) | (uint32_t)last;
    bool added;
    intmap_put(seen, key, &added);
    if (added) array_push(folds, ((JuliaWireFold){first, last, kind}));
}

static bool folds_node(const JuliaLspSyntax *syntax, StrView text, const JuliaLspNode *node) {
    switch (node->k) {
    case JULIA_LSP_NODE_Function: case JULIA_LSP_NODE_Macro: case JULIA_LSP_NODE_Struct:
    case JULIA_LSP_NODE_Module: case JULIA_LSP_NODE_If: case JULIA_LSP_NODE_For: case JULIA_LSP_NODE_While:
    case JULIA_LSP_NODE_Let: case JULIA_LSP_NODE_Try: case JULIA_LSP_NODE_Do: case JULIA_LSP_NODE_Quote:
    case JULIA_LSP_NODE_Call: case JULIA_LSP_NODE_Vect: case JULIA_LSP_NODE_Tuple: case JULIA_LSP_NODE_MacroCall:
    case JULIA_LSP_NODE_Comprehension: case JULIA_LSP_NODE_String:
        return true;
    case JULIA_LSP_NODE_Block:
        if (node->parent < 0) return false;
        JuliaLspNodeKind parent = syntax->nodes.items[node->parent].k;
        return (parent == JULIA_LSP_NODE_Toplevel || parent == JULIA_LSP_NODE_Block) &&
            sv_starts_with(sv_tail(text, node->b), SV_LIT("begin"));
    case JULIA_LSP_NODE_Other:
        return node->e > node->b && (text.ptr[node->e - 1] == ']' || text.ptr[node->e - 1] == '}');
    default:
        return false;
    }
}

static void line_comment_folds(FoldList *folds, const JuliaLspSource *source) {
    int first = -1;
    for (size_t i = 0; i <= source->lines.len; ++i) {
        StrView line = julia_lsp_source_line(source, i);
        size_t nonspace = 0;
        while (nonspace < line.len && (line.ptr[nonspace] == ' ' || line.ptr[nonspace] == '\t')) ++nonspace;
        StrView body = sv_tail(line, nonspace);
        bool comment = sv_starts_with(body, SV_LIT("#")) && !sv_starts_with(body, SV_LIT("#="));
        if (comment) {
            if (first < 0) first = (int)i;
        } else if (first >= 0) {
            int last = (int)i - 1;
            if (last > first) array_push(folds, ((JuliaWireFold){first, last, SV_LIT("comment")}));
            first = -1;
        }
    }
}

static void block_comment_folds(FoldList *folds, IntMap *seen, const JuliaLspSyntax *syntax,
                                const JuliaLspSource *source, StrView text) {
    for (size_t i = 0; i + 1 < text.len; ++i) {
        if (text.ptr[i] != '#' || text.ptr[i + 1] != '=') continue;
        size_t end = i;
        int depth = 0;
        for (; end + 1 < text.len; ++end) {
            if (text.ptr[end] == '#' && text.ptr[end + 1] == '=') {
                ++depth;
                ++end;
            } else if (text.ptr[end] == '=' && text.ptr[end + 1] == '#') {
                --depth;
                ++end;
                if (!depth) break;
            }
        }
        // Do not treat comment delimiters inside string tokens as comments.
        int node = julia_lsp_syntax_node_at(syntax, (uint32_t)i);
        if (node < 0 || syntax->nodes.items[node].k != JULIA_LSP_NODE_StrLit)
            append_fold(folds, seen, source, (uint32_t)i, (uint32_t)end, false, SV_LIT("comment"));
        i = end;
    }
}

static int compare_folds(const void *left, const void *right) {
    const JuliaWireFold *a = left, *b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    return (a->end < b->end) - (a->end > b->end);
}

JuliaWireFold *julia_lsp_collect_folds(const JuliaLspSyntax *syntax, const JuliaLspSource *source,
                                     Arena *arena, size_t *count) {
    FoldList folds = ARRAY_INIT;
    IntMap seen;
    intmap_init(&seen, 1);
    StrView text = str_view(&source->text);
    for (size_t i = 0; i < syntax->nodes.len; ++i) {
        const JuliaLspNode *node = &syntax->nodes.items[i];
        if (folds_node(syntax, text, node)) append_fold(&folds, &seen, source, node->b, node->e, true, SV_LIT(""));
    }
    line_comment_folds(&folds, source);
    block_comment_folds(&folds, &seen, syntax, source, text);
    intmap_free(&seen);

    *count = folds.len;
    JuliaWireFold *result = NULL;
    if (folds.len) {
        qsort(folds.items, folds.len, sizeof(*folds.items), compare_folds);
        size_t bytes = folds.len * sizeof(*folds.items);
        result = arena_alloc(arena, bytes);
        memcpy(result, folds.items, bytes);
    }
    array_free(&folds);
    return result;
}
