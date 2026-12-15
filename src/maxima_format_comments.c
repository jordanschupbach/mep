#include "maxima_format_comments.h"

typedef ARRAY(int) NodeIds;

static int gap(int line, int previous_end) {
    return previous_end < 0 || line <= previous_end ? 0 : line - previous_end - 1;
}

static bool code_before(const MxFormatLines *lines, int line, int column) {
    if (line < 0 || (size_t)line >= lines->len) return false;
    const StrView text = lines->items[line];
    const size_t limit = (size_t)column < text.len ? (size_t)column : text.len;
    for (size_t i = 0; i < limit; ++i)
        if (text.ptr[i] != ' ' && text.ptr[i] != '\t' && text.ptr[i] != '\r') return true;
    return false;
}

static StrView normalize_comment(MxFormatCommentPlan *plan, StrView raw, MxFormatLines *lines, Str *scratch) {
    mx_format_split_lines(raw, lines);
    str_clear(scratch);
    for (size_t i = 0; i < lines->len; ++i) {
        if (i) str_push(scratch, '\n');
        StrView line = lines->items[i];
        while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t' || line.ptr[line.len - 1] == '\r'))
            --line.len;
        str_append(scratch, line);
    }
    if (!scratch->len) return (StrView){0};
    return sv_make(arena_strndup(&plan->text, scratch->ptr, scratch->len), scratch->len);
}

static void trail(MxFormatStatement *owner, MxFormatComment comment) {
    if (!owner->trailing.len && !owner->after.len && sv_find_char(comment.text, '\n', 0) == SV_NPOS)
        owner->trailing = comment.text;
    else
        array_push(&owner->after, comment);
}

static bool at_or_after(int line, int col, MxLexRange range) {
    return line != range.line ? line > range.line : col >= range.col;
}

// Preorder keeps the outermost construct first when nodes start together.
static void collect_nodes(const MxDocument *doc, int index, NodeIds *out) {
    if (index < 0) return;
    array_push(out, index);
    const MxAstNode *node = &doc->nodes.items[index];
    for (size_t i = 0; i < node->kids.len; ++i) collect_nodes(doc, node->kids.items[i], out);
    for (size_t i = 0; i < node->args.len; ++i) collect_nodes(doc, node->args.items[i].value, out);
}

static bool mark_deep(const MxDocument *doc, int index, MxFormatCommentPlan *plan) {
    if (index < 0) return false;
    const MxAstNode *node = &doc->nodes.items[index];
    bool deep = false;
    for (size_t i = 0; i < node->kids.len; ++i) deep |= mark_deep(doc, node->kids.items[i], plan);
    for (size_t i = 0; i < node->args.len; ++i) deep |= mark_deep(doc, node->args.items[i].value, plan);
    MxFormatNodeComments *comments = &plan->nodes.items[index];
    comments->deep = deep;
    return deep || comments->leading.len;
}

static int next_node(const MxDocument *doc, const NodeIds *nodes, MxLexRange comment) {
    int best = -1;
    for (size_t i = 0; i < nodes->len; ++i) {
        const int index = nodes->items[i];
        const MxLexRange range = doc->nodes.items[index].range;
        if (range.line < comment.end_line || (range.line == comment.end_line && range.col < comment.end_col) ||
            !at_or_after(range.line, range.col, comment)) continue;
        if (best < 0 || !at_or_after(range.line, range.col, doc->nodes.items[best].range)) best = index;
    }
    return best;
}

void mx_format_comment_plan_free(MxFormatCommentPlan *plan) {
    for (size_t i = 0; i < plan->statements.len; ++i) {
        array_free(&plan->statements.items[i].leading);
        array_free(&plan->statements.items[i].after);
    }
    for (size_t i = 0; i < plan->nodes.len; ++i) array_free(&plan->nodes.items[i].leading);
    array_free(&plan->statements);
    array_free(&plan->nodes);
    array_free(&plan->tail);
    arena_free(&plan->text);
}

void mx_format_plan_comments(const MxDocument *doc, const MxFormatLines *lines, MxFormatCommentPlan *out) {
    MxFormatCommentPlan plan = {0};
    arena_init(&plan.text);
    array_resize(&plan.nodes, doc->nodes.len);
    for (size_t i = 0; i < doc->statements.len; ++i) {
        const MxAstStatement statement = doc->statements.items[i];
        if (statement.node >= 0) array_push(&plan.statements, ((MxFormatStatement){.statement = statement}));
    }

    MxFormatLines comment_lines = {0};
    NodeIds nodes = {0};
    Str scratch = {0};
    const MxLexComment *comments = doc->tokens.comments.items;
    const size_t count = doc->tokens.comments.len;
    size_t next = 0;
    int previous_end = -1;
    for (size_t i = 0; i < plan.statements.len; ++i) {
        MxFormatStatement *statement = &plan.statements.items[i];
        const MxLexRange range = statement->statement.range;
        while (next < count && comments[next].range.line < range.line) {
            const MxLexComment c = comments[next++];
            MxFormatComment attached = {normalize_comment(&plan, c.text, &comment_lines, &scratch),
                                         gap(c.range.line, previous_end)};
            MxFormatStatement *owner = NULL;
            if (code_before(lines, c.range.line, c.range.col)) {
                for (size_t j = 0; j < plan.statements.len; ++j)
                    if (plan.statements.items[j].statement.range.end_line == c.range.line) owner = &plan.statements.items[j];
            }
            if (owner) trail(owner, attached);
            else array_push(&statement->leading, attached);
            previous_end = c.range.end_line;
        }
        const int leading_end = previous_end;
        array_clear(&nodes);
        if (next < count && at_or_after(range.end_line, range.end_col, comments[next].range))
            collect_nodes(doc, statement->statement.node, &nodes);
        while (next < count && at_or_after(range.end_line, range.end_col, comments[next].range)) {
            const MxLexComment c = comments[next++];
            const MxFormatComment attached = {normalize_comment(&plan, c.text, &comment_lines, &scratch), 0};
            const int best = next_node(doc, &nodes, c.range);
            if (best >= 0) array_push(&plan.nodes.items[best].leading, attached);
            else trail(statement, attached);
            previous_end = c.range.end_line;
        }
        if (nodes.len) mark_deep(doc, statement->statement.node, &plan);
        statement->blanks_before = statement->leading.len ? statement->leading.items[0].blanks_before : gap(range.line, previous_end);
        if (statement->leading.len) statement->blanks_after_leading = gap(range.line, leading_end);
        if (range.end_line > previous_end) previous_end = range.end_line;
    }
    for (; next < count; ++next) {
        const MxLexComment c = comments[next];
        const MxFormatComment attached = {normalize_comment(&plan, c.text, &comment_lines, &scratch),
                                         gap(c.range.line, previous_end)};
        if (plan.statements.len && array_last(&plan.statements).statement.range.end_line == c.range.line &&
            code_before(lines, c.range.line, c.range.col)) trail(&array_last(&plan.statements), attached);
        else array_push(&plan.tail, attached);
        previous_end = c.range.end_line;
    }

    str_free(&scratch);
    array_free(&nodes);
    array_free(&comment_lines);
    mx_format_comment_plan_free(out);
    *out = plan;
}
