#include "r_format_ast.h"

#include "base/mem.h"

RFNode *r_format_node_new(RFNodeKind kind, StrView text) {
    RFNode *node = xcalloc(1, sizeof(*node));
    node->kind = kind;
    node->text = str_from(text);
    return node;
}

static void comments_free(RFComments *comments) {
    for (size_t i = 0; i < comments->len; ++i) str_free(&comments->items[i].text);
    array_free(comments);
}

void r_format_node_free(RFNode *node) {
    if (!node) return;
    for (size_t i = 0; i < node->kids.len; ++i) r_format_node_free(node->kids.items[i]);
    for (size_t i = 0; i < node->args.len; ++i) {
        RFArg *arg = &node->args.items[i];
        r_format_node_free(arg->name);
        r_format_node_free(arg->value);
        comments_free(&arg->leading);
        str_free(&arg->trailing);
    }
    array_free(&node->args);
    array_free(&node->kids);
    comments_free(&node->leading);
    comments_free(&node->tail);
    str_free(&node->text);
    str_free(&node->trailing);
    str_free(&node->op_trailing);
    free(node);
}

void r_format_node_add_child(RFNode *node, RFNode *child) {
    array_push(&node->kids, child);
}

void r_format_node_add_arg(RFNode *node, RFNode *name, RFNode *value, StrView trailing) {
    RFArg arg = {.name = name, .value = value, .trailing = str_from(trailing)};
    array_push(&node->args, arg);
}

void r_format_add_comment(RFComments *comments, StrView text, int blanks) {
    RFComment comment = {str_from(text), blanks};
    array_push(comments, comment);
}

void r_format_normalize_assignment(RFNode *node) {
    while (node->kind == RF_BINARY && node->kids.len == 2 && sv_eq_cstr(str_view(&node->text), "=")) {
        str_set(&node->text, SV_LIT("<-"));
        node = node->kids.items[1];
    }
}

void r_format_hoist_comments(RFNode *node) {
    RFNode *inner = node;
    while (inner->kind == RF_BINARY && inner->kids.len) inner = inner->kids.items[0];
    if (inner == node || !inner->leading.len) return;
    comments_free(&node->leading);
    node->leading = inner->leading;
    inner->leading = (RFComments){0};
    node->blanks = inner->blanks;
}
