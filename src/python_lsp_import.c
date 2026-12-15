#include "python_lsp_import.h"

static StrView dotted_prefix(StrView path, PyPos start, PyPos pos) {
    if (pos.line != start.line || pos.col < start.col || (size_t)(pos.col - start.col) > path.len) {
        return (StrView){0};
    }
    size_t dot = sv_find_char(path, '.', (size_t)(pos.col - start.col));
    return sv_sub(path, 0, dot);
}

static bool on_alias(const PyNode *alias, PyPos pos) {
    StrView name = str_view(&alias->str_value);
    if (!name.len) return false;
    PyPos start = {alias->end.line, alias->end.col - (int)name.len};
    return dotted_prefix(name, start, pos).len != 0;
}

static void find_import(const PyNode *node, PyPos pos, Str *out) {
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *alias = node->kids.items[i];
        StrView name = str_view(&alias->name);
        StrView hit = dotted_prefix(name, alias->name_pos, pos);
        if (!hit.len && on_alias(alias, pos)) hit = name;
        if (hit.len) {
            str_set(out, hit);
            return;
        }
    }
}

static void find_from_import(const PyNode *node, const StrView *lines, size_t count, PyPos pos, Str *out) {
    StrView module = str_view(&node->name);
    if (!module.len || module.ptr[0] == '.') return;
    if (node->start.line >= 0 && (size_t)node->start.line < count) {
        StrView line = lines[node->start.line];
        size_t at = sv_find(line, module, (size_t)node->start.col + 4);
        if (at != SV_NPOS) {
            PyPos start = {node->start.line, (int)at};
            StrView hit = dotted_prefix(module, start, pos);
            if (hit.len) {
                str_set(out, hit);
                return;
            }
        }
    }
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *alias = node->kids.items[i];
        StrView name = str_view(&alias->name);
        if (sv_eq_cstr(name, "*")) continue;
        if (dotted_prefix(name, alias->name_pos, pos).len || on_alias(alias, pos)) {
            str_set(out, module);
            str_push(out, '.');
            str_append(out, name);
            return;
        }
    }
}

static void walk(const PyNode *node, const StrView *lines, size_t count, PyPos pos, Str *out) {
    if (!node || out->len) return;
    if (node->kind == PY_NODE_IMPORT) {
        find_import(node, pos, out);
    } else if (node->kind == PY_NODE_IMPORT_FROM) {
        find_from_import(node, lines, count, pos, out);
    } else {
        const PyNodeArray *groups[] = {&node->body, &node->orelse, &node->finalbody, &node->handlers};
        for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
            const PyNodeArray *children = groups[i];
            for (size_t j = 0; j < children->len; ++j) walk(children->items[j], lines, count, pos, out);
        }
    }
}

Str python_lsp_import_target(const PyNode *module, const StrView *lines, size_t count, PyPos pos) {
    Str target = STR_INIT;
    walk(module, lines, count, pos, &target);
    return target;
}
