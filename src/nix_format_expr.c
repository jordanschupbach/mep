#include "nix_format_expr.h"

#include "base/array.h"

typedef enum Fixity { APPLY, PREFIX, POSTFIX, INFIX_LEFT, INFIX_ONCE, INFIX_RIGHT } Fixity;

typedef struct Level {
    Fixity fixity;
    NixFmtTokenKind ops[4];
    size_t count;
} Level;

// nixfmt's operator table, strongest first.
static const Level levels[] = {
    {APPLY, {0}, 0},
    {PREFIX, {NIX_FMT_TOK_MINUS}, 1},
    {POSTFIX, {NIX_FMT_TOK_QUESTION}, 1},
    {INFIX_RIGHT, {NIX_FMT_TOK_CONCAT}, 1},
    {INFIX_LEFT, {NIX_FMT_TOK_MUL, NIX_FMT_TOK_DIV}, 2},
    {INFIX_LEFT, {NIX_FMT_TOK_PLUS, NIX_FMT_TOK_MINUS}, 2},
    {PREFIX, {NIX_FMT_TOK_NOT}, 1},
    {INFIX_RIGHT, {NIX_FMT_TOK_UPDATE}, 1},
    {INFIX_ONCE, {NIX_FMT_TOK_LESS, NIX_FMT_TOK_GREATER, NIX_FMT_TOK_LESS_EQUAL, NIX_FMT_TOK_GREATER_EQUAL}, 4},
    {INFIX_ONCE, {NIX_FMT_TOK_EQUAL, NIX_FMT_TOK_UNEQUAL}, 2},
    {INFIX_LEFT, {NIX_FMT_TOK_AND}, 1},
    {INFIX_LEFT, {NIX_FMT_TOK_OR}, 1},
    {INFIX_LEFT, {NIX_FMT_TOK_IMPLIES}, 1},
    {INFIX_LEFT, {NIX_FMT_TOK_PIPE_FORWARD}, 1},
    {INFIX_RIGHT, {NIX_FMT_TOK_PIPE_BACKWARD}, 1},
};

static const NixFmtLeaf *read_op(const NixFmtExprReader *reader, const Level *level) {
    for (size_t i = 0; i < level->count; ++i) {
        const NixFmtLeaf *op = reader->op(reader->context, level->ops[i]);
        if (op) return op;
    }
    return NULL;
}

static const NixFmtExpr *level_expr(const NixFmtExprReader *reader, int k);

static const NixFmtExpr *level_term(const NixFmtExprReader *reader, int k) {
    const Level *level = &levels[k];
    void *ctx = reader->context;
    reader->save(ctx);
    ARRAY(const NixFmtLeaf *) prefix = ARRAY_INIT;
    if (level->fixity == PREFIX) {
        const NixFmtLeaf *op;
        while ((op = read_op(reader, level))) array_push(&prefix, op);
    }
    const NixFmtExpr *term = level_expr(reader, k - 1);
    reader->finish(ctx, term != NULL);
    if (term) {
        for (size_t i = prefix.len; i > 0; --i)
            term = reader->reduce(ctx, NIX_FMT_PREFIX, term, prefix.items[i - 1], NULL, (NixFmtSelectors){0});

        if (level->fixity == POSTFIX) {
            reader->save(ctx);
            const NixFmtLeaf *op = read_op(reader, level);
            const NixFmtSelectors selectors = op ? reader->selectors(ctx) : (NixFmtSelectors){0};
            reader->finish(ctx, !op || selectors.count != 0);
            if (selectors.count) term = reader->reduce(ctx, NIX_FMT_MEMBER_CHECK, term, op, NULL, selectors);
        }
    }
    array_free(&prefix);
    return term;
}

typedef struct InfixStep {
    const NixFmtExpr *left;
    const NixFmtLeaf *op;
} InfixStep;

static const NixFmtExpr *level_expr(const NixFmtExprReader *reader, int k) {
    void *ctx = reader->context;
    if (k < 0) return reader->term(ctx);
    const Level *level = &levels[k];
    const NixFmtExpr *left = level_term(reader, k);
    if (!left || level->fixity == PREFIX || level->fixity == POSTFIX) return left;
    if (level->fixity == APPLY) {
        const NixFmtExpr *right;
        while ((right = level_term(reader, k))) left = reader->reduce(ctx, NIX_FMT_APPLY, left, NULL, right, (NixFmtSelectors){0});
        return left;
    }

    ARRAY(InfixStep) steps = ARRAY_INIT;
    do {
        reader->save(ctx);
        const NixFmtLeaf *op = read_op(reader, level);
        const NixFmtExpr *right = op ? level_term(reader, k) : NULL;
        reader->finish(ctx, !op || right);
        if (!right) break;
        if (level->fixity == INFIX_RIGHT) {
            array_push(&steps, ((InfixStep){left, op}));
            left = right;
        } else {
            left = reader->reduce(ctx, NIX_FMT_INFIX, left, op, right, (NixFmtSelectors){0});
        }
    } while (level->fixity != INFIX_ONCE);
    for (size_t i = steps.len; i > 0; --i) {
        const InfixStep step = steps.items[i - 1];
        left = reader->reduce(ctx, NIX_FMT_INFIX, step.left, step.op, left, (NixFmtSelectors){0});
    }
    array_free(&steps);
    return left;
}

const NixFmtExpr *nixfmt_parse_operators(const NixFmtExprReader *reader) {
    return level_expr(reader, (int)(sizeof(levels) / sizeof(levels[0])) - 1);
}
