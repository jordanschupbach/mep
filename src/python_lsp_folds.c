#include "python_lsp_folds.h"

#include "base/sort.h"

static void add_suite(int header, const PyNodeArray *body, PythonFolds *out) {
    if (!body->len) return;
    int end = body->items[body->len - 1]->end.line;
    if (end > header) array_push(out, ((PythonFold){header, end, ""}));
}

static void fold_suite(const PyNodeArray *body, PythonFolds *out) {
    for (size_t i = 0; i < body->len; ++i) {
        const PyNode *stmt = body->items[i];
        switch (stmt->kind) {
        case PY_NODE_FUNCTION_DEF:
        case PY_NODE_CLASS_DEF:
        case PY_NODE_FOR:
        case PY_NODE_WHILE:
        case PY_NODE_IF:
        case PY_NODE_WITH:
        case PY_NODE_MATCH:
        case PY_NODE_TRY:
            break;
        default:
            continue;
        }
        // A multiline header folds from its last line.
        int header = stmt->body.len ? stmt->body.items[0]->start.line - 1 : stmt->start.line;
        if (header < stmt->start.line) header = stmt->start.line;
        add_suite(header, &stmt->body, out);
        fold_suite(&stmt->body, out);
        const PyNodeArray *branches[] = {&stmt->orelse, &stmt->finalbody};
        for (size_t j = 0; j < sizeof(branches) / sizeof(branches[0]); ++j) {
            const PyNodeArray *branch = branches[j];
            if (!branch->len) continue;
            add_suite(branch->items[0]->start.line - 1, branch, out);
            fold_suite(branch, out);
        }
        for (size_t j = 0; j < stmt->handlers.len; ++j) {
            const PyNode *handler = stmt->handlers.items[j];
            add_suite(handler->start.line, &handler->body, out);
            fold_suite(&handler->body, out);
        }
        if (stmt->kind == PY_NODE_MATCH) {
            for (size_t j = 0; j < stmt->body.len; ++j) {
                const PyNode *clause = stmt->body.items[j];
                add_suite(clause->start.line, &clause->body, out);
                fold_suite(&clause->body, out);
            }
        }
    }
}

static void fold_imports(const PyNodeArray *body, PythonFolds *out) {
    int start = -1, end = -1;
    for (size_t i = 0; i < body->len; ++i) {
        const PyNode *stmt = body->items[i];
        if (stmt->kind == PY_NODE_IMPORT || stmt->kind == PY_NODE_IMPORT_FROM) {
            if (start < 0) start = stmt->start.line;
            end = stmt->end.line;
        } else if (start >= 0) {
            break;
        }
    }
    if (start >= 0 && end > start) array_push(out, ((PythonFold){start, end, "imports"}));
}

static void fold_comments(const PythonComments *comments, PythonFolds *out) {
    for (size_t i = 0; i < comments->len;) {
        const PythonComment *start = &comments->items[i];
        if (!start->own_line) {
            ++i;
            continue;
        }
        size_t end = i;
        while (end + 1 < comments->len && comments->items[end + 1].own_line &&
               comments->items[end + 1].line == comments->items[end].line + 1) ++end;
        if (end > i) array_push(out, ((PythonFold){start->line, comments->items[end].line, "comment"}));
        i = end + 1;
    }
}

static int compare_folds(const void *a, const void *b, void *context) {
    (void)context;
    const PythonFold *left = a, *right = b;
    if (left->start_line != right->start_line) return left->start_line < right->start_line ? -1 : 1;
    return (right->end_line > left->end_line) - (right->end_line < left->end_line);
}

PythonFolds python_lsp_folds(const PythonParseResult *parse) {
    PythonFolds out = {0};
    fold_suite(&parse->module->body, &out);
    fold_imports(&parse->module->body, &out);
    fold_comments(&parse->lex.comments, &out);
    for (size_t i = 0; i < parse->lex.tokens.len; ++i) {
        const PythonToken *token = &parse->lex.tokens.items[i];
        if (token->kind == PY_TOKEN_STRING && token->end.line > token->start.line) {
            array_push(&out, ((PythonFold){token->start.line, token->end.line, ""}));
        }
    }
    sort_stable(out.items, out.len, sizeof(*out.items), compare_folds, NULL);
    size_t keep = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (!keep || compare_folds(&out.items[keep - 1], &out.items[i], NULL)) out.items[keep++] = out.items[i];
    }
    out.len = keep;
    return out;
}

void python_lsp_folds_free(PythonFolds *folds) { array_free(folds); }
