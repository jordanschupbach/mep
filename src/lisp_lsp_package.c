#include "lisp_lsp_package.h"

static const LispReaderNode *at(const LispReaderTree *tree, int index) {
    return &tree->nodes.items[index];
}

static const LispReaderNode *child(const LispReaderTree *tree, const LispReaderNode *node, size_t i) {
    return at(tree, node->kids.items[i]);
}

static StrView designator(const LispReaderNode *node) {
    if (node->kind == LISP_READER_SYMBOL || node->kind == LISP_READER_STRING) return str_view(&node->name);
    return SV_LIT("");
}

static bool cl_package(StrView name) {
    return sv_eq_cstr(name, "CL") || sv_eq_cstr(name, "COMMON-LISP");
}

static bool cl_operator(const LispReaderNode *node) {
    StrView package = str_view(&node->package);
    return !package.len || cl_package(package);
}

// SBCL's CL-USER also uses SB-EXT and friends, so a script in cl-user can
// call these unqualified. Listed rather than guessed so a script that
// calls `(exit)` is not told `exit` is undefined.
static const char *const sbcl_user_names[] = {
    "EXIT", "QUIT", "GC", "POSIX-GETENV", "POSIX-ENVIRON", "RUN-PROGRAM", "PROCESS-OUTPUT", "PROCESS-EXIT-CODE",
    "PROCESS-INPUT", "PROCESS-WAIT", "PROCESS-CLOSE", "SAVE-LISP-AND-DIE", "WITHOUT-PACKAGE-LOCKS",
    "DEFGLOBAL", "DEFINE-HASH-TABLE-TEST", "TRULY-THE", "ADD-PACKAGE-LOCAL-NICKNAME", "STRING-TO-OCTETS",
    "OCTETS-TO-STRING", "NATIVE-NAMESTRING", "PARSE-NATIVE-NAMESTRING", "*POSIX-ARGV*", "*RUNTIME-PATHNAME*",
    "*CORE-PATHNAME*", "DISABLE-DEBUGGER", "ENABLE-DEBUGGER", "MUFFLE-CONDITIONS", "DEFINE-ALIEN-ROUTINE",
    "WITH-ALIEN", "ALIEN-FUNCALL", "LOAD-SHARED-OBJECT", "BACKTRACE", "PRINT-BACKTRACE", "ATOMIC-INCF",
    "COMPARE-AND-SWAP", "WORD", "SEQ",
};

static bool package_options(const LispReaderTree *tree, const LispReaderNode *form, bool cl_only, StrMap *known) {
    for (size_t i = 2; i < form->kids.len; ++i) {
        const LispReaderNode *opt = child(tree, form, i);
        if (opt->kind != LISP_READER_LIST || !opt->kids.len) continue;
        StrView name = str_view(&child(tree, opt, 0)->name);
        if (sv_eq_cstr(name, "USE")) {
            for (size_t j = 1; j < opt->kids.len; ++j)
                if (!cl_package(designator(child(tree, opt, j)))) cl_only = false;
        } else if (sv_eq_cstr(name, "MIX") || sv_eq_cstr(name, "REEXPORT") ||
                   sv_eq_cstr(name, "USE-REEXPORT") || sv_eq_cstr(name, "MIX-REEXPORT")) {
            cl_only = false;
        } else {
            size_t start = opt->kids.len;
            if (sv_eq_cstr(name, "SHADOW")) start = 1;
            if (sv_eq_cstr(name, "IMPORT-FROM") || sv_eq_cstr(name, "SHADOWING-IMPORT-FROM")) start = 2;
            for (size_t j = start; j < opt->kids.len; ++j)
                strmap_put(known, designator(child(tree, opt, j)), NULL);
        }
    }
    return cl_only;
}

LispPackageContext lisp_lsp_package_context(const LispReaderTree *tree) {
    LispPackageContext context = {0};
    strmap_init(&context.extra_known, 1);
    StrMap defined;
    strmap_init(&defined, sizeof(bool));
    StrView current = SV_LIT("");
    bool conflicting = false;
    for (size_t i = 0; i < tree->top.len; ++i) {
        const LispReaderNode *form = at(tree, tree->top.items[i]);
        if (form->kind != LISP_READER_LIST || !form->kids.len) continue;
        const LispReaderNode *head = child(tree, form, 0);
        if (head->kind != LISP_READER_SYMBOL) continue;
        StrView op = str_view(&head->name);
        if (sv_eq_cstr(op, "IN-PACKAGE") && form->kids.len > 1) {
            StrView name = designator(child(tree, form, 1));
            if (!current.len) current = name;
            else if (!sv_eq(current, name)) conflicting = true;
        } else if (sv_find(op, SV_LIT("READTABLE"), 0) != SV_NPOS || sv_find(op, SV_LIT("SYNTAX"), 0) != SV_NPOS) {
            context.custom_readtable = true;
        } else if ((sv_eq_cstr(op, "DEFPACKAGE") || sv_eq_cstr(op, "DEFINE-PACKAGE")) && form->kids.len > 1) {
            bool cl_only = sv_eq_cstr(op, "DEFPACKAGE") || cl_operator(head);
            bool *slot = strmap_put(&defined, designator(child(tree, form, 1)), NULL);
            *slot = package_options(tree, form, cl_only, &context.extra_known);
        }
    }
    if (!conflicting) {
        if (!current.len || sv_eq_cstr(current, "CL-USER") || sv_eq_cstr(current, "COMMON-LISP-USER")) {
            for (size_t i = 0; i < sizeof(sbcl_user_names) / sizeof(*sbcl_user_names); ++i)
                strmap_put(&context.extra_known, sv_from_cstr(sbcl_user_names[i]), NULL);
            context.names_known = context.cl_user = true;
        } else {
            const bool *cl_only = strmap_get(&defined, current);
            context.names_known = cl_only && *cl_only;
        }
    }
    strmap_free(&defined);
    return context;
}

static void add_system_names(const LispReaderTree *tree, const LispReaderNode *node, StrMap *systems) {
    if (node->kind == LISP_READER_QUOTE && node->kids.len) {
        add_system_names(tree, child(tree, node, 0), systems);
    } else if (node->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < node->kids.len; ++i) add_system_names(tree, child(tree, node, i), systems);
    } else {
        StrView name = designator(node);
        if (!name.len) return;
        Str lower = str_from(name);
        str_ascii_lower(&lower);
        strmap_put(systems, str_view(&lower), NULL);
        str_free(&lower);
    }
}

static void collect_package_refs(const LispReaderTree *tree, const LispReaderNode *form, LispLibraryRefs *refs) {
    for (size_t i = 2; i < form->kids.len; ++i) {
        const LispReaderNode *opt = child(tree, form, i);
        if (opt->kind != LISP_READER_LIST || !opt->kids.len) continue;
        StrView name = str_view(&child(tree, opt, 0)->name);
        if (sv_eq_cstr(name, "USE")) {
            for (size_t j = 1; j < opt->kids.len; ++j) {
                StrView package = designator(child(tree, opt, j));
                if (!package.len || cl_package(package)) continue;
                strlist_push(&refs->uses, package);
                strmap_put(&refs->packages, package, NULL);
            }
        } else if (sv_eq_cstr(name, "LOCAL-NICKNAMES")) {
            for (size_t j = 1; j < opt->kids.len; ++j) {
                const LispReaderNode *pair = child(tree, opt, j);
                if (pair->kind != LISP_READER_LIST || pair->kids.len != 2) continue;
                StrView nickname = designator(child(tree, pair, 0));
                StrView target = designator(child(tree, pair, 1));
                if (!nickname.len || !target.len) continue;
                Str *binding = strmap_put(&refs->local_nicknames, nickname, NULL);
                str_set(binding, target);
                strmap_put(&refs->packages, target, NULL);
            }
        }
    }
}

LispLibraryRefs lisp_lsp_library_refs(const LispReaderTree *tree) {
    LispLibraryRefs refs = {0};
    strmap_init(&refs.packages, 1);
    strmap_init(&refs.systems, 1);
    strmap_init(&refs.local_nicknames, sizeof(Str));
    for (size_t i = 0; i < tree->top.len; ++i) {
        const LispReaderNode *form = at(tree, tree->top.items[i]);
        if (form->kind != LISP_READER_LIST || form->kids.len < 2) continue;
        StrView op = str_view(&child(tree, form, 0)->name);
        if (sv_eq_cstr(op, "DEFPACKAGE") || sv_eq_cstr(op, "DEFINE-PACKAGE")) collect_package_refs(tree, form, &refs);
    }
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const LispReaderNode *node = &tree->nodes.items[i];
        if (node->kind == LISP_READER_SYMBOL) {
            StrView package = str_view(&node->package);
            if (package.len && !sv_eq_cstr(package, "KEYWORD") && !node->uninterned &&
                !strmap_has(&refs.local_nicknames, package)) strmap_put(&refs.packages, package, NULL);
            continue;
        }
        if (node->kind != LISP_READER_LIST || node->kids.len < 2) continue;
        const LispReaderNode *head = child(tree, node, 0);
        if (head->kind != LISP_READER_SYMBOL) continue;
        StrView op = str_view(&head->name);
        if (sv_eq_cstr(op, "LOAD-SYSTEM") || sv_eq_cstr(op, "QUICKLOAD") || sv_eq_cstr(op, "REQUIRE-SYSTEM") ||
            (sv_eq_cstr(op, "REQUIRE") && cl_operator(head))) {
            for (size_t j = 1; j < node->kids.len; ++j) {
                const LispReaderNode *arg = child(tree, node, j);
                if (arg->kind == LISP_READER_SYMBOL && sv_eq_cstr(str_view(&arg->package), "KEYWORD")) break;
                add_system_names(tree, arg, &refs.systems);
            }
        } else if ((sv_eq_cstr(op, "OOS") || sv_eq_cstr(op, "OPERATE")) && node->kids.len > 2) {
            add_system_names(tree, child(tree, node, 2), &refs.systems);
        }
    }
    return refs;
}

void lisp_lsp_library_refs_free(LispLibraryRefs *refs) {
    for (size_t i = 0; i < strmap_len(&refs->local_nicknames); ++i)
        str_free(strmap_value_at(&refs->local_nicknames, i));
    strmap_free(&refs->local_nicknames);
    strmap_free(&refs->packages);
    strmap_free(&refs->systems);
    strlist_free(&refs->uses);
}

typedef ARRAY(StrView) ReferenceNames;

static ReferenceNames sorted_names(const StrMap *map) {
    ReferenceNames names = {0};
    size_t count = strmap_len(map);
    if (!count) return names;
    size_t *order = strmap_sorted_order(map);
    array_reserve(&names, count);
    for (size_t i = 0; i < count; ++i) array_push(&names, strmap_key_at(map, order[i]));
    free(order);
    return names;
}

LispLibCachedIndex *lisp_lsp_library_for_refs(StrView path, const LispLibraryRefs *refs) {
    if (!strmap_len(&refs->packages) && !strmap_len(&refs->systems)) return NULL;
    ReferenceNames packages = sorted_names(&refs->packages), systems = sorted_names(&refs->systems);
    LispLibCachedIndex *entry = lisp_lib_library_for(path, packages.items, packages.len, systems.items, systems.len);
    array_free(&packages);
    array_free(&systems);
    return entry;
}
