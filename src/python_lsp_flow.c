#include "python_lsp_flow.h"

bool python_lsp_is_terminator(const PyNode *node) {
    return node->kind == PY_NODE_RETURN || node->kind == PY_NODE_RAISE ||
           node->kind == PY_NODE_BREAK || node->kind == PY_NODE_CONTINUE;
}

bool python_lsp_identity_unsafe(const PyNode *node) {
    switch (node->kind) {
    case PY_NODE_STR:
    case PY_NODE_F_STRING:
    case PY_NODE_NUMBER:
    case PY_NODE_LIST:
    case PY_NODE_DICT:
    case PY_NODE_SET:
        return true;
    case PY_NODE_TUPLE:
        return node->kids.len != 0;
    default:
        return false;
    }
}

bool python_lsp_mutable_default(const PyNode *node) {
    switch (node->kind) {
    case PY_NODE_LIST:
    case PY_NODE_DICT:
    case PY_NODE_SET:
    case PY_NODE_LIST_COMP:
    case PY_NODE_DICT_COMP:
    case PY_NODE_SET_COMP:
        return true;
    case PY_NODE_CALL: {
        if (!node->kids.len || node->kids.items[0]->kind != PY_NODE_NAME) return false;
        StrView callee = str_view(&node->kids.items[0]->name);
        return sv_eq_cstr(callee, "list") || sv_eq_cstr(callee, "dict") || sv_eq_cstr(callee, "set") ||
               sv_eq_cstr(callee, "bytearray") || sv_eq_cstr(callee, "collections");
    }
    default:
        return false;
    }
}
