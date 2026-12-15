// Extracts ASDF system definitions and source components without evaluating forms.
#include "lisp_lsp_library_asd.h"

#include "lisp_reader.h"
#include "lisp_lsp_library_path.h"

static const LispReaderNode *node_at(const LispReaderTree *tree, int index) {
    static const LispReaderNode missing = {0};
    return index >= 0 && (size_t)index < tree->nodes.len ? &tree->nodes.items[index] : &missing;
}

static const LispReaderNode *child(const LispReaderTree *tree, const LispReaderNode *node, size_t index) {
    return node_at(tree, node->kids.items[index]);
}

static const LispReaderNode *unquote(const LispReaderTree *tree, const LispReaderNode *node) {
    while (node->kind == LISP_READER_QUOTE && node->kids.len) node = child(tree, node, 0);
    return node;
}

static StrView designator(const LispReaderTree *tree, const LispReaderNode *node) {
    node = unquote(tree, node);
    if (node->kind == LISP_READER_STRING || node->kind == LISP_READER_SYMBOL) return str_view(&node->name);
    return SV_LIT("");
}

static Str lower_designator(const LispReaderTree *tree, const LispReaderNode *node) {
    Str name = str_from(designator(tree, node));
    str_ascii_lower(&name);
    return name;
}

static void collect_components(const LispReaderTree *tree, const LispReaderNode *list, const LispLibPath *base,
                               StrList *files, int depth) {
    list = unquote(tree, list);
    if (list->kind != LISP_READER_LIST || depth > 8) return;
    for (size_t i = 0; i < list->kids.len; ++i) {
        const LispReaderNode *component = child(tree, list, i);
        if (component->kind != LISP_READER_LIST || component->kids.len < 2) continue;
        const LispReaderNode *kind = child(tree, component, 0);
        StrView type = str_view(&kind->name);
        const LispReaderNode *arg = child(tree, component, 1);
        StrView pathname = SV_LIT("");
        int sub = -1;
        for (size_t j = 2; j + 1 < component->kids.len; j += 2) {
            const LispReaderNode *key = child(tree, component, j);
            const LispReaderNode *value = child(tree, component, j + 1);
            if (sv_eq_cstr(str_view(&key->name), "PATHNAME") && value->kind == LISP_READER_STRING)
                pathname = str_view(&value->name);
            if (sv_eq_cstr(str_view(&key->name), "COMPONENTS")) sub = component->kids.items[j + 1];
        }

        Str name = {0};
        if (!pathname.len) {
            if (arg->kind == LISP_READER_SYMBOL) {
                name = lower_designator(tree, arg);
                pathname = str_view(&name);
            } else {
                pathname = designator(tree, arg);
            }
        }
        if (sv_eq_cstr(type, "FILE") || sv_eq_cstr(type, "CL-SOURCE-FILE")) {
            array_push(files, lisp_lib_path_source_file(base, pathname));
        } else if (sv_eq_cstr(type, "MODULE") && sub >= 0) {
            LispLibPath directory = lisp_lib_path_join(base, pathname);
            collect_components(tree, node_at(tree, sub), &directory, files, depth + 1);
            str_free(&directory.text);
        }
        str_free(&name);
    }
}

LispAsdSystems lisp_lib_parse_asd(const StrView *lines, size_t count, StrView asd_path) {
    LispAsdSystems result = {0};
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispLibPath base = lisp_lib_path_from(lisp_lib_path_parent(asd_path));
    for (size_t i = 0; i < tree.top.len; ++i) {
        const LispReaderNode *form = node_at(&tree, tree.top.items[i]);
        if (form->kind != LISP_READER_LIST || form->kids.len < 2) continue;
        const LispReaderNode *head = child(&tree, form, 0);
        if (head->kind != LISP_READER_SYMBOL || !sv_eq_cstr(str_view(&head->name), "DEFSYSTEM")) continue;

        LispAsdSystem system = {.name = lower_designator(&tree, child(&tree, form, 1))};
        if (!system.name.len) {
            str_free(&system.name);
            continue;
        }

        LispLibPath directory = {0};
        const LispLibPath *system_base = &base;
        int components = -1;
        for (size_t j = 2; j + 1 < form->kids.len; j += 2) {
            const LispReaderNode *option = child(&tree, form, j);
            const LispReaderNode *value = child(&tree, form, j + 1);
            StrView key = str_view(&option->name);
            if (sv_eq_cstr(key, "PATHNAME") && value->kind == LISP_READER_STRING) {
                str_free(&directory.text);
                directory = lisp_lib_path_join(&base, str_view(&value->name));
                system_base = &directory;
            }
            if (sv_eq_cstr(key, "COMPONENTS")) components = form->kids.items[j + 1];
            if (sv_eq_cstr(key, "DEPENDS-ON") && value->kind == LISP_READER_LIST) {
                for (size_t k = 0; k < value->kids.len; ++k) {
                    Str dep = lower_designator(&tree, child(&tree, value, k));
                    if (dep.len) array_push(&system.depends_on, dep);
                    else str_free(&dep);
                }
            }
        }
        if (components >= 0)
            collect_components(&tree, node_at(&tree, components), system_base, &system.files, 0);
        str_free(&directory.text);
        array_push(&result, system);
    }
    str_free(&base.text);
    lisp_reader_tree_free(&tree);
    return result;
}

void lisp_lib_asd_free(LispAsdSystems *systems) {
    for (size_t i = 0; i < systems->len; ++i) {
        LispAsdSystem *system = &systems->items[i];
        str_free(&system->name);
        strlist_free(&system->files);
        strlist_free(&system->depends_on);
    }
    array_free(systems);
}
