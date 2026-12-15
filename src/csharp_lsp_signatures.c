#include "csharp_lsp_signatures.h"

#include "base/array.h"
#include "csharp_green_walk.h"
#include "csharp_syntax_metadata.h"

#define K(name) CS_SYNTAX_KIND_##name

typedef struct {
    CsTreeReadOps nodes;
    unsigned open_paren;
    unsigned open_bracket;
    unsigned close_paren;
    unsigned close_bracket;
    unsigned arguments;
    unsigned expression;
    unsigned name;
    unsigned identifier;
    unsigned type;
} CsLspCallOps;

static const CsLspCallOps call_ops = {
    {cs_tree_positioned_view, cs_tree_positioned_child},
    CS_FIELD_OpenParenToken,
    CS_FIELD_OpenBracketToken,
    CS_FIELD_CloseParenToken,
    CS_FIELD_CloseBracketToken,
    CS_FIELD_Arguments,
    CS_FIELD_Expression,
    CS_FIELD_Name,
    CS_FIELD_Identifier,
    CS_FIELD_Type,
};

static CsTreeFieldRange range(const CsLspCallOps* ops, const void* node, unsigned field) {
    CsTreeNodeView view = ops->nodes.view(node);
    return cs_tree_field_range(view.green, field, view.child_count);
}

static const void* get_token(const CsLspCallOps* ops, const void* node, unsigned paren, unsigned bracket) {
    CsTreeFieldRange token = range(ops, node, paren);
    if (!token.count) token = range(ops, node, bracket);
    return token.count ? ops->nodes.child(node, token.first) : NULL;
}

static const void* field(const CsLspCallOps* ops, const void* node, unsigned id) {
    if (!node) return NULL;
    CsTreeFieldRange found = range(ops, node, id);
    return found.count ? ops->nodes.child(node, found.first) : NULL;
}

static void classify_call(const CsLspCallOps* ops, const void* list, CsLspCallPosition* call) {
    const void* node = ops->nodes.view(list).parent;
    if (!node) return;
    switch (ops->nodes.view(node).green->kind) {
        case K(InvocationExpression): {
            const void* target = field(ops, node, ops->expression);
            if (!target) return;
            call->target = target;
            switch (ops->nodes.view(target).green->kind) {
                case K(SimpleMemberAccessExpression):
                    call->kind = CS_LSP_CALL_MEMBER;
                    call->receiver = field(ops, target, ops->expression);
                    call->identifier = field(ops, field(ops, target, ops->name), ops->identifier);
                    break;
                case K(IdentifierName):
                case K(GenericName):
                    call->kind = CS_LSP_CALL_NAME;
                    call->identifier = field(ops, target, ops->identifier);
                    break;
            }
            break;
        }
        case K(ObjectCreationExpression):
            call->kind = CS_LSP_CALL_CONSTRUCTOR;
            call->target = field(ops, node, ops->type);
            break;
        case K(ElementAccessExpression):
            call->kind = CS_LSP_CALL_INDEXER;
            call->receiver = field(ops, node, ops->expression);
            break;
    }
}

static int token_end(CsTreeNodeView token) {
    return token.position + token.green->full_width - cs_green_trivia_width(token.green, true);
}

static CsLspCallPosition call_position(const CsLspCallOps* ops, const void* token, int position) {
    CsLspCallPosition call = {0};
    for (const void* node = token; node;) {
        CsTreeNodeView view = ops->nodes.view(node);
        if (view.green->kind == K(ArgumentList) || view.green->kind == K(BracketedArgumentList)) {
            const void* open = get_token(ops, node, ops->open_paren, ops->open_bracket);
            const void* close = get_token(ops, node, ops->close_paren, ops->close_bracket);
            if (open && position >= token_end(ops->nodes.view(open))) {
                if (close) {
                    CsTreeNodeView closing = ops->nodes.view(close);
                    int start = closing.position + cs_green_trivia_width(closing.green, false);
                    if ((closing.green->flags & CS_GREEN_NOT_MISSING) && position > start) {
                        node = view.parent;
                        continue;
                    }
                }
                classify_call(ops, node, &call);
                CsTreeFieldRange arguments = range(ops, node, ops->arguments);
                for (size_t i = 0; i < arguments.count; ++i) {
                    CsTreeNodeView argument = ops->nodes.view(ops->nodes.child(node, arguments.first + i));
                    if (argument.green->type != CS_GREEN_TOKEN) ++call.count;
                    else if (argument.green->kind == K(CommaToken) && token_end(argument) <= position) ++call.active;
                }
                break;
            }
        }
        node = view.parent;
    }
    return call;
}

static StrView left_trim(StrView parameter) {
    size_t spaces = 0;
    while (spaces < parameter.len && parameter.ptr[spaces] == ' ') ++spaces;
    return sv_tail(parameter, spaces);
}

static void split_parameters(StrView list, StrList* output) {
    if (list.len < 2) return;
    StrView inner = sv_sub(list, 1, list.len - 2);
    int depth = 0;
    bool quoted = false;
    size_t start = 0;
    for (size_t i = 0; i < inner.len; ++i) {
        char ch = inner.ptr[i];
        if (ch == '"') quoted = !quoted;
        if (quoted) continue;
        if (ch == '<' || ch == '(' || ch == '[' || ch == '{') ++depth;
        if (ch == '>' || ch == ')' || ch == ']' || ch == '}') --depth;
        if (ch == ',' && depth == 0) {
            strlist_push(output, left_trim(sv_sub(inner, start, i - start)));
            start = i + 1;
        }
    }
    StrView tail = left_trim(sv_tail(inner, start));
    if (tail.len) strlist_push(output, tail);
}

static void build_signatures(const void* context, size_t count, CsLspCallPosition call,
                             CsLspSignatureView (*view)(const void*, size_t), CsLspSignatureRows* result) {
    const size_t required = (size_t)(call.count > call.active + 1 ? call.count : call.active + 1);
    size_t first_raw_count = 0;
    for (size_t i = 0; i < count; ++i) {
        CsLspSignatureView candidate = view(context, i);
        bool constructor = sv_eq_cstr(candidate.kind, "constructor");
        bool indexer = sv_eq_cstr(candidate.kind, "indexer");
        if (call.kind == CS_LSP_CALL_CONSTRUCTOR && !constructor) continue;
        if (call.kind == CS_LSP_CALL_INDEXER && !indexer) continue;
        if (!constructor && !indexer && !sv_eq_cstr(candidate.kind, "method")) continue;
        CsLspSignatureRow signature = {0};
        split_parameters(candidate.parameters, &signature.parameters);
        if (!result->len) first_raw_count = signature.parameters.len;
        if (candidate.extension && signature.parameters.len &&
            (candidate.bcl || sv_starts_with(str_view(&signature.parameters.items[0]), SV_LIT("this ")))) {
            str_free(&signature.parameters.items[0]);
            array_remove(&signature.parameters, 0);
        }
        if (!constructor) {
            str_append(&signature.label, candidate.type);
            str_append_cstr(&signature.label, " ");
        }
        str_append(&signature.label, candidate.name);
        str_append_cstr(&signature.label, "(");
        for (size_t j = 0; j < signature.parameters.len; ++j) {
            if (j) str_append_cstr(&signature.label, ", ");
            str_append(&signature.label, str_view(&signature.parameters.items[j]));
        }
        str_append_cstr(&signature.label, ")");
        str_append(&signature.documentation, candidate.documentation);
        if (signature.parameters.len >= required && result->active_signature == 0 &&
            (!result->len || first_raw_count < required)) {
            result->active_signature = (int)result->len;
        }
        array_push(result, signature);
    }
}

static CsLspSignatureView local_candidate(const void* context, size_t index) {
    (void)index;
    return *(const CsLspSignatureView*)context;
}

static bool local_function_signature(const CsParsedTree* tree, const CsLspBindings* bindings,
                                     CsLspCallPosition call, CsLspSignatureRows* result) {
    if (call.kind != CS_LSP_CALL_NAME) return false;
    int symbol = cs_lsp_binding_find(bindings, call.identifier);
    if (symbol < 0) return false;
    CsLspLocalBindingView binding = cs_lsp_binding_at(bindings, (size_t)symbol);
    if (binding.declaration.kind != CS_LSP_LOCAL_LOCAL_FUNCTION) return false;

    Str parameters = STR_INIT;
    const CsPositionedNode* list = field(&call_ops, binding.declaration.declaration, CS_FIELD_ParameterList);
    if (list) {
        const CsGreenText source = {tree->source.text, tree->source.length};
        cs_lsp_doc_source_text(source, list, &parameters);
    } else {
        str_append_cstr(&parameters, "()");
    }
    CsLspSignatureView candidate = {
        .name = binding.name, .kind = SV_LIT("method"), .parameters = str_view(&parameters),
    };
    build_signatures(&candidate, 1, call, local_candidate, result);
    str_free(&parameters);
    return true;
}

void cs_lsp_signatures_at(const CsParsedTree* tree, int line, int column, const CsLspBindings* bindings,
                         const CsLspSignatureQueryOps* ops, void* context, CsLspSignatureRows* result) {
    int position = cs_source_offset_of(&tree->source.index, line, column);
    const void* token = cs_tree_find_token(&cs_tree_token_reader, tree->tokens.data, tree->tokens.count,
                                           position > 0 ? position - 1 : 0, false);
    CsLspCallPosition call = call_position(&call_ops, token, position);
    if (call.kind == CS_LSP_CALL_NONE) return;
    result->active_parameter = call.active;
    if (local_function_signature(tree, bindings, call, result)) return;

    Str name = STR_INIT;
    cs_lsp_doc_token_value(call.identifier ? call.identifier->green : NULL, &name);
    size_t count = ops->lookup(context, call, str_view(&name));
    build_signatures(context, count, call, ops->candidate, result);
    str_free(&name);
}

void cs_lsp_free_signatures(CsLspSignatureRows* result) {
    for (size_t i = 0; i < result->len; ++i) {
        str_free(&result->items[i].label);
        str_free(&result->items[i].documentation);
        strlist_free(&result->items[i].parameters);
    }
    array_free(result);
}
