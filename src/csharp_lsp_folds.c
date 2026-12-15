#include "csharp_lsp_folds.h"

#include "base/array.h"
#include "base/map.h"
#include "csharp_green_walk.h"
#include "csharp_syntax_metadata.h"
#include "csharp_text_span.h"

#define K(name) CS_SYNTAX_KIND_##name

typedef struct {
    CsTreeReadOps nodes;
    int (*line_of)(const void* context, int position);
    StrView (*line)(const void* context, size_t line);
    unsigned usings;
} CsLspFoldOps;

typedef struct {
    const CsLspFoldOps* ops;
    const void* context;
    size_t line_count;
    CsLspFoldRecords* output;
    IntMap seen;
    ARRAY(int) regions;
    int comment_start;
    int comment_end;
} FoldState;

static int line_of(const FoldState* state, int position) {
    return state->ops->line_of(state->context, position);
}

static void add_fold(FoldState* state, int start, int end, const char* kind) {
    if (end <= start) return;
    uint64_t key = ((uint64_t)(uint32_t)start << 32) | (uint32_t)end;
    bool added;
    intmap_put(&state->seen, key, &added);
    if (added) array_push(state->output, ((CsLspFoldRecord){start, end, kind}));
}

static void flush_comments(FoldState* state) {
    if (state->comment_start >= 0) add_fold(state, state->comment_start, state->comment_end, "comment");
    state->comment_start = -1;
    state->comment_end = -1;
}

static void visit_trivia(FoldState* state, const CsGreenNode* trivia, int start) {
    CsSyntaxKind kind = trivia->kind;
    if (kind == K(SingleLineCommentTrivia)) {
        int line = line_of(state, start);
        if (state->comment_start >= 0 && line == state->comment_end + 1) state->comment_end = line;
        else {
            flush_comments(state);
            state->comment_start = line;
            state->comment_end = line;
        }
        return;
    }
    if (kind == K(WhitespaceTrivia) || kind == K(EndOfLineTrivia)) return;
    flush_comments(state);

    switch (kind) {
    case K(MultiLineCommentTrivia):
    case K(SingleLineDocumentationCommentTrivia):
    case K(MultiLineDocumentationCommentTrivia): {
        int end = start + trivia->full_width;
        int last = line_of(state, end);
        if (kind == K(SingleLineDocumentationCommentTrivia) && last > 0) {
            last = line_of(state, end > start ? end - 1 : start);
        }
        add_fold(state, line_of(state, start), last, "comment");
        break;
    }
    case K(RegionDirectiveTrivia):
        array_push(&state->regions, line_of(state, start));
        break;
    case K(EndRegionDirectiveTrivia):
        if (state->regions.len) {
            int opening = array_pop(&state->regions);
            add_fold(state, opening, line_of(state, start), "region");
        }
        break;
    default:
        break;
    }
}

static void visit_trivia_list(FoldState* state, const CsGreenNode* trivia, int position) {
    if (!trivia) return;
    if (trivia->type != CS_GREEN_LIST) {
        visit_trivia(state, trivia, position);
        return;
    }
    for (int i = 0; i < trivia->slot_count; ++i) {
        const CsGreenNode* item = trivia->slots[i];
        visit_trivia(state, item, position);
        position += item->full_width;
    }
}

static bool foldable(CsSyntaxKind kind) {
    switch (kind) {
    case K(ClassDeclaration):
    case K(StructDeclaration):
    case K(InterfaceDeclaration):
    case K(RecordDeclaration):
    case K(RecordStructDeclaration):
    case K(EnumDeclaration):
    case K(DelegateDeclaration):
    case K(ExtensionBlockDeclaration):
    case K(NamespaceDeclaration):
    case K(MethodDeclaration):
    case K(ConstructorDeclaration):
    case K(DestructorDeclaration):
    case K(OperatorDeclaration):
    case K(ConversionOperatorDeclaration):
    case K(PropertyDeclaration):
    case K(IndexerDeclaration):
    case K(EventDeclaration):
    case K(LocalFunctionStatement):
    case K(Block):
    case K(AccessorList):
    case K(SwitchStatement):
    case K(SwitchExpression):
    case K(ObjectInitializerExpression):
    case K(CollectionInitializerExpression):
    case K(ArrayInitializerExpression):
    case K(WithInitializerExpression):
    case K(AnonymousObjectCreationExpression):
    case K(CollectionExpression):
    case K(ArgumentList):
    case K(ParameterList):
    case K(InterpolatedStringExpression):
    case K(SwitchSection):
        return true;
    default:
        return false;
    }
}

static CsTextSpan span_of(CsTreeNodeView view) {
    return (CsTextSpan){view.position + cs_green_trivia_width(view.green, false),
                        view.position + view.green->full_width - cs_green_trivia_width(view.green, true)};
}

static void visit_foldable(FoldState* state, CsTreeNodeView view) {
    CsTextSpan span = span_of(view);
    int start = line_of(state, span.start);
    int end = line_of(state, span.end);
    if (view.green->kind == K(Block) && view.parent) {
        CsTreeNodeView parent = state->ops->nodes.view(view.parent);
        if (parent.green->kind != K(Block)) {
            int parent_line = line_of(state, span_of(parent).start);
            if (parent_line < start) start = parent_line;
        }
    }
    // Leave a closing delimiter at the start of its line visible.
    if (end > start && (size_t)end < state->line_count) {
        StrView line = state->ops->line(state->context, (size_t)end);
        size_t i = 0;
        while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
        if (i < line.len && (line.ptr[i] == '}' || line.ptr[i] == ')' || line.ptr[i] == ']')) --end;
    }
    add_fold(state, start, end, "");
}

static void walk_node(FoldState* state, const void* node) {
    CsTreeNodeView view = state->ops->nodes.view(node);
    const CsGreenNode* green = view.green;
    if (green->type == CS_GREEN_TOKEN) {
        visit_trivia_list(state, green->leading, view.position);
        if ((green->flags & CS_GREEN_NOT_MISSING) && green->full_width > 0) flush_comments(state);
        int trailing = view.position + (green->leading ? green->leading->full_width : 0) + (int)green->text.size;
        visit_trivia_list(state, green->trailing, trailing);
        return;
    }

    if (foldable(green->kind)) visit_foldable(state, view);
    const CsTreeReadOps* ops = &state->ops->nodes;
    if (green->kind == K(CompilationUnit) || green->kind == K(NamespaceDeclaration) ||
        green->kind == K(FileScopedNamespaceDeclaration)) {
        CsTreeFieldRange usings = cs_tree_field_range(green, state->ops->usings, view.child_count);
        if (usings.count >= 2) {
            CsTextSpan first = span_of(ops->view(ops->child(node, usings.first)));
            CsTextSpan last = span_of(ops->view(ops->child(node, usings.first + usings.count - 1)));
            add_fold(state, line_of(state, first.start), line_of(state, last.end), "imports");
        }
    }
    for (size_t i = 0; i < view.child_count; ++i) walk_node(state, ops->child(node, i));
}

static int compare_folds(const void* a, const void* b) {
    const CsLspFoldRecord* left = a;
    const CsLspFoldRecord* right = b;
    if (left->start_line != right->start_line) return left->start_line < right->start_line ? -1 : 1;
    return (left->end_line < right->end_line) - (left->end_line > right->end_line);
}

static void collect_folds(const CsLspFoldOps* ops, const void* context, const void* root,
                          size_t line_count, CsLspFoldRecords* output) {
    FoldState state = {.ops = ops, .context = context, .line_count = line_count, .output = output,
                       .comment_start = -1, .comment_end = -1};
    intmap_init(&state.seen, sizeof(bool));
    walk_node(&state, root);
    flush_comments(&state);
    if (output->len > 1) qsort(output->items, output->len, sizeof(*output->items), compare_folds);
    intmap_free(&state.seen);
    array_free(&state.regions);
}

void cs_lsp_free_folds(CsLspFoldRecords* folds) {
    array_free(folds);
}

typedef struct {
    const CsSourceIndex* positions;
    const void* lines;
    StrView (*line)(const void*, size_t);
} FoldDocument;

static int fold_line_of(const void* context, int position) {
    const FoldDocument* doc = context;
    int line, column;
    cs_source_line_col(doc->positions, position, &line, &column);
    return line;
}

static StrView fold_line(const void* context, size_t line) {
    const FoldDocument* doc = context;
    return doc->line(doc->lines, line);
}

void cs_lsp_document_folds(const CsParsedTree* tree, const void* context, size_t line_count,
                           StrView (*line)(const void*, size_t), CsLspFoldRecords* output) {
    const FoldDocument doc = {&tree->source.index, context, line};
    const CsLspFoldOps ops = {cs_tree_node_reader, fold_line_of, fold_line, CS_FIELD_Usings};
    collect_folds(&ops, &doc, tree->root, line_count, output);
}
