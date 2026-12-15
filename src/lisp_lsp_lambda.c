#include "lisp_lsp_lambda.h"

#include "lisp_reader.h"

StrView lisp_lsp_lambda_keyword(const void *tree, LispAnalysisNodeAt at, int index) {
    LispAnalysisNode spec = at(tree, index);
    if (spec.kind == LISP_READER_LIST && spec.count) {
        spec = at(tree, spec.children[0]);
        if (spec.kind == LISP_READER_LIST && spec.count) spec = at(tree, spec.children[0]);
    }
    return spec.kind == LISP_READER_SYMBOL ? spec.name : SV_LIT("");
}

LispLspLambdaShape lisp_lsp_lambda_node(const void *tree, LispAnalysisNodeAt at, int index) {
    LispLspLambdaShape shape = {0};
    LispAnalysisNode list = at(tree, index);
    if (list.kind != LISP_READER_LIST) return shape;

    enum ParameterState { REQUIRED, OPTIONAL, REST, KEY, AUX, SKIP };
    enum ParameterState state = REQUIRED, previous = REQUIRED;
    for (size_t i = 0; i < list.count; ++i) {
        if (list.dotted && i + 1 == list.count) {
            shape.rest = true;
            break;
        }
        LispAnalysisNode entry = at(tree, list.children[i]);
        StrView name = entry.name;
        if (entry.kind == LISP_READER_SYMBOL && name.len && name.ptr[0] == '&') {
            if (sv_eq_cstr(name, "&OPTIONAL")) state = OPTIONAL;
            else if (sv_eq_cstr(name, "&REST") || sv_eq_cstr(name, "&BODY")) {
                shape.rest = true;
                state = REST;
            } else if (sv_eq_cstr(name, "&KEY")) {
                shape.key = true;
                state = KEY;
            } else if (sv_eq_cstr(name, "&ALLOW-OTHER-KEYS")) shape.allow_other_keys = true;
            else if (sv_eq_cstr(name, "&AUX")) state = AUX;
            else if (sv_eq_cstr(name, "&WHOLE") || sv_eq_cstr(name, "&ENVIRONMENT")) {
                previous = state;
                state = SKIP;
            } else {
                // Implementation-specific keywords make the remaining arguments uncertain.
                shape.rest = true;
                state = AUX;
            }
            continue;
        }
        switch (state) {
            case REQUIRED: ++shape.required; break;
            case OPTIONAL: ++shape.optional; break;
            case REST: break;
            case KEY: {
                StrView key = lisp_lsp_lambda_keyword(tree, at, list.children[i]);
                if (key.len) strlist_push(&shape.keys, key);
                break;
            }
            case AUX: break;
            case SKIP: state = previous; break;
        }
    }
    return shape;
}

LispAnalysisNode lisp_lsp_analysis_reader_node(const void *value, int index) {
    const LispReaderTree *tree = value;
    if (index < 0 || (size_t)index >= tree->nodes.len) return (LispAnalysisNode){0};
    const LispReaderNode *node = &tree->nodes.items[index];
    return (LispAnalysisNode){node->kind, str_view(&node->name), node->kids.items, node->kids.len, node->dotted};
}

LispLspLambdaShape lisp_lsp_lambda_text(StrView text) {
    Str wrapped = str_from_cstr("(");
    str_append(&wrapped, text);
    str_push(&wrapped, ')');
    StrView line = str_view(&wrapped);
    LispReaderTree tree = lisp_reader_read(&line, 1);
    LispLspLambdaShape shape = {0};
    if (tree.top.len) shape = lisp_lsp_lambda_node(&tree, lisp_lsp_analysis_reader_node, tree.top.items[0]);
    lisp_reader_tree_free(&tree);
    str_free(&wrapped);
    return shape;
}

StrList lisp_lsp_lambda_split(StrView text) {
    StrList parts = {0};
    size_t start = 0;
    ptrdiff_t depth = 0;
    bool in_string = false;
    for (size_t i = 0; i < text.len; ++i) {
        char ch = text.ptr[i];
        if (in_string) {
            if (ch == '\\' && i + 1 < text.len) ++i;
            else if (ch == '"') in_string = false;
            continue;
        }
        if (ch == '"') in_string = true;
        else if (ch == '(') ++depth;
        else if (ch == ')') --depth;
        else if ((ch == ' ' || ch == '\t' || ch == '\n') && depth <= 0) {
            if (start < i) strlist_push(&parts, sv_sub(text, start, i - start));
            start = i + 1;
        }
    }
    if (start < text.len) strlist_push(&parts, sv_tail(text, start));
    return parts;
}
