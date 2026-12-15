// Reads declarations and documentation from Common Lisp library source.
#include "lisp_lsp_library_source.h"

#include "lisp_reader.h"

typedef struct Indexer {
    const StrView *lines;
    size_t count;
    const LispReaderTree *tree;
    LispLibSource *out;
    StrView current;
} Indexer;

static const LispReaderNode *node_at(const Indexer *index, int node) {
    static const LispReaderNode empty = {0};
    if (node < 0 || (size_t)node >= index->tree->nodes.len) return &empty;
    return &index->tree->nodes.items[node];
}

static StrView designator(const Indexer *index, int node) {
    const LispReaderNode *n = node_at(index, node);
    while (n->kind == LISP_READER_QUOTE && n->kids.len) n = node_at(index, n->kids.items[0]);
    if (n->kind == LISP_READER_SYMBOL || n->kind == LISP_READER_STRING) return str_view(&n->name);
    return SV_LIT("");
}

static StrView head_name(const Indexer *index, const LispReaderNode *form) {
    if (form->kind != LISP_READER_LIST || !form->kids.len) return SV_LIT("");
    const LispReaderNode *head = node_at(index, form->kids.items[0]);
    return head->kind == LISP_READER_SYMBOL ? str_view(&head->name) : SV_LIT("");
}

static bool symbol_named(const LispReaderNode *n, const char *name) {
    StrView package = str_view(&n->package);
    return n->kind == LISP_READER_SYMBOL && !n->uninterned &&
           (!package.len || sv_eq_cstr(package, "CL") || sv_eq_cstr(package, "COMMON-LISP")) &&
           sv_eq_cstr(str_view(&n->name), name);
}

static bool is_keyword(const LispReaderNode *n) {
    return n->kind == LISP_READER_SYMBOL && sv_eq_cstr(str_view(&n->package), "KEYWORD");
}

static bool blank(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r';
}

static StrView trim(StrView text) {
    while (text.len && blank(text.ptr[0])) {
        ++text.ptr;
        --text.len;
    }
    while (text.len && blank(text.ptr[text.len - 1])) --text.len;
    return text;
}

static Str source_text(const Indexer *index, LispReaderRange range, size_t limit) {
    Str out = {0};
    for (int row = range.line; row <= range.end_line && row >= 0 && (size_t)row < index->count; ++row) {
        StrView line = index->lines[row];
        size_t from = row == range.line ? (size_t)range.col : 0;
        size_t to = row == range.end_line ? (size_t)range.end_col : line.len;
        if (to > line.len) to = line.len;
        StrView piece = to > from ? sv_sub(line, from, to - from) : SV_LIT("");
        if (row != range.line) {
            piece = trim(piece);
            if (piece.len) str_push(&out, ' ');
        }
        str_append(&out, piece);
        if (out.len > limit) {
            str_truncate(&out, limit);
            str_append_cstr(&out, " ...");
            break;
        }
    }
    return out;
}

static Str inner_text(const Indexer *index, const LispReaderNode *list) {
    Str text = source_text(index, list->range, 4000);
    StrView view = str_view(&text);
    if (view.len >= 2 && view.ptr[0] == '(' && view.ptr[view.len - 1] == ')')
        view = sv_sub(view, 1, view.len - 2);
    str_set(&text, trim(view));
    return text;
}

static Str return_type(StrView doc) {
    const StrView arrow = SV_LIT("\xe2\x86\x92");
    StrView line;
    while (sv_split_next(&doc, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        StrView marker = arrow;
        size_t at = sv_find(line, marker, 0);
        if (at == SV_NPOS) {
            marker = SV_LIT("->");
            at = sv_find(line, marker, 0);
        }
        if (at == SV_NPOS || !sv_starts_with(trim(line), SV_LIT("("))) continue;
        StrView word = trim(sv_tail(line, at + marker.len));
        Str result = str_from(sv_sub(word, 0, sv_find_any(word, " \t,;", 0)));
        for (size_t i = 0; i < result.len; ++i) {
            char ch = result.ptr[i];
            if (ch >= 'a' && ch <= 'z') result.ptr[i] = (char)(ch - 'a' + 'A');
        }
        return result;
    }
    return (Str){0};
}

static void free_package(LispLibSourcePackage *package) {
    str_free(&package->name);
    strlist_free(&package->nicknames);
    strlist_free(&package->uses);
    strmap_free(&package->exports);
    str_free(&package->doc);
}

static void free_def(LispLibSourceDef *def) {
    str_free(&def->name);
    str_free(&def->package);
    str_free(&def->lambda_list);
    str_free(&def->doc);
    str_free(&def->specializer);
    strlist_free(&def->supers);
    str_free(&def->value);
    str_free(&def->returns);
}

static LispLibSourcePackage *find_package(Indexer *index, StrView name) {
    for (size_t i = 0; i < index->out->packages.len; ++i) {
        LispLibSourcePackage *p = &index->out->packages.items[i];
        if (sv_eq(str_view(&p->name), name)) return p;
        for (size_t j = 0; j < p->nicknames.len; ++j)
            if (sv_eq(str_view(&p->nicknames.items[j]), name)) return p;
    }
    return NULL;
}

static void def_package(Indexer *index, const LispReaderNode *f);
static void export_symbols(Indexer *index, const LispReaderNode *f);
static void def_function(Indexer *index, const LispReaderNode *f, LispLibSourceKind kind);
static void def_generic(Indexer *index, const LispReaderNode *f);
static void def_method(Indexer *index, const LispReaderNode *f, size_t name_at, const LispLibSourceDef *generic);
static void def_class(Indexer *index, const LispReaderNode *f, LispLibSourceKind kind);
static void def_struct(Indexer *index, const LispReaderNode *f);
static void def_type(Indexer *index, const LispReaderNode *f);
static void def_variable(Indexer *index, const LispReaderNode *f, LispLibSourceKind kind);

static void index_form(Indexer *index, int node, int depth) {
    const LispReaderNode *f = node_at(index, node);
    if (f->conditional || f->kind != LISP_READER_LIST || (f->kids.len == 0) || depth > 4) return;
    StrView op = head_name(index, f);
    if (!op.len) return;
    if (sv_eq_cstr(op, "PROGN") || sv_eq_cstr(op, "EVAL-WHEN")) {
        for (size_t i = sv_eq_cstr(op, "PROGN") ? 1 : 2; i < f->kids.len; i++) index_form(index, f->kids.items[i], depth + 1);
    } else if (sv_eq_cstr(op, "IN-PACKAGE") && f->kids.len > 1) {
        StrView name = designator(index, f->kids.items[1]);
        if (name.len) index->current = sv_eq_cstr(name, "CL-USER") ? SV_LIT("COMMON-LISP-USER") : name;
    } else if (sv_eq_cstr(op, "DEFPACKAGE") || sv_eq_cstr(op, "DEFINE-PACKAGE")) {
        def_package(index, f);
    } else if (sv_eq_cstr(op, "EXPORT") && f->kids.len > 1) {
        export_symbols(index, f);
    } else if (sv_eq_cstr(op, "DEFUN") || sv_eq_cstr(op, "DEFMACRO")) {
        def_function(index, f, sv_eq_cstr(op, "DEFUN") ? LISP_LIB_FUNCTION : LISP_LIB_MACRO);
    } else if (sv_eq_cstr(op, "DEFGENERIC")) {
        def_generic(index, f);
    } else if (sv_eq_cstr(op, "DEFMETHOD")) {
        def_method(index, f, 1, NULL);
    } else if (sv_eq_cstr(op, "DEFCLASS") || sv_eq_cstr(op, "DEFINE-CONDITION")) {
        def_class(index, f, sv_eq_cstr(op, "DEFCLASS") ? LISP_LIB_CLASS : LISP_LIB_CONDITION);
    } else if (sv_eq_cstr(op, "DEFSTRUCT")) {
        def_struct(index, f);
    } else if (sv_eq_cstr(op, "DEFTYPE")) {
        def_type(index, f);
    } else if (sv_eq_cstr(op, "DEFCONSTANT") || sv_eq_cstr(op, "DEFVAR") || sv_eq_cstr(op, "DEFPARAMETER")) {
        def_variable(index, f, sv_eq_cstr(op, "DEFCONSTANT") ? LISP_LIB_CONSTANT : LISP_LIB_VARIABLE);
    }
}

static void def_package(Indexer *index, const LispReaderNode *f) {
    if (f->kids.len < 2) return;
    LispLibSourcePackage p = {0};
    strmap_init(&p.exports, 1);
    p.name = str_from(designator(index, f->kids.items[1]));
    if (!p.name.len) {
        free_package(&p);
        return;
    }
    p.line = node_at(index, f->kids.items[1])->range.line;
    for (size_t i = 2; i < f->kids.len; i++) {
        const LispReaderNode *opt = node_at(index, f->kids.items[i]);
        if (opt->kind != LISP_READER_LIST || (opt->kids.len == 0)) continue;
        StrView o = str_view(&node_at(index, opt->kids.items[0])->name);
        for (size_t j = 1; j < opt->kids.len; j++) {
            StrView v = designator(index, opt->kids.items[j]);
            if (sv_eq_cstr(o, "DOCUMENTATION") && node_at(index, opt->kids.items[j])->kind == LISP_READER_STRING) str_set(&p.doc, v);
            if (!v.len) continue;
            if (sv_eq_cstr(o, "NICKNAMES")) strlist_push(&p.nicknames, v);
            if (sv_eq_cstr(o, "USE")) strlist_push(&p.uses, v);
            if (sv_eq_cstr(o, "EXPORT")) strmap_put(&p.exports, v, NULL);
        }
    }
    LispLibSourcePackage *old = find_package(index, str_view(&p.name));
    if (old) {
        free_package(old);
        *old = p;  // a redefinition replaces it, as DEFPACKAGE does
    } else {
        array_push(&index->out->packages, p);
    }
}

static void export_symbols(Indexer *index, const LispReaderNode *f) {
    StrView pkg = index->current;
    if (f->kids.len > 2) {
        StrView named = designator(index, f->kids.items[2]);
        if (named.len) pkg = named;
    }
    LispLibSourcePackage *p = find_package(index, pkg);
    if (p == NULL) return;
    const LispReaderNode *arg = node_at(index, f->kids.items[1]);
    if (arg->kind != LISP_READER_QUOTE || (arg->kids.len == 0)) return;
    const LispReaderNode *v = node_at(index, arg->kids.items[0]);
    if (v->kind == LISP_READER_SYMBOL) strmap_put(&p->exports, str_view(&v->name), NULL);
    if (v->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < v->kids.len; ++i) {
            int k = v->kids.items[i];
            if (node_at(index, k)->kind == LISP_READER_SYMBOL) strmap_put(&p->exports, str_view(&node_at(index, k)->name), NULL);
        }
    }
}

/** @brief Fills a definition's name and package from a name node (`foo`, `pkg:foo`, `(setf pkg:foo)`). */
static bool def_name(Indexer *index, int node, LispLibSourceDef *d) {
    const LispReaderNode *n = node_at(index, node);
    const LispReaderNode *sym = n;
    bool setf = false;
    if (n->kind == LISP_READER_LIST && n->kids.len == 2 && symbol_named(node_at(index, n->kids.items[0]), "SETF")) {
        sym = node_at(index, n->kids.items[1]);
        setf = true;
    }
    if (sym->kind != LISP_READER_SYMBOL || sym->uninterned || !sym->name.len) return false;
    if (setf) str_append_cstr(&d->name, "(SETF ");
    str_append(&d->name, str_view(&sym->name));
    if (setf) str_push(&d->name, ')');
    StrView package = sym->package.len ? str_view(&sym->package) : index->current;
    str_set(&d->package, sv_eq_cstr(package, "CL-USER") ? SV_LIT("COMMON-LISP-USER") : package);
    d->line = sym->range.line;
    d->col = sym->range.col;
    d->end_col = sym->range.end_line == sym->range.line ? sym->range.end_col : sym->range.col + 1;
    return true;
}

/** @brief The docstring of a body starting at kid `from`: a string followed by more forms, past declarations. */
static StrView body_doc(Indexer *index, const LispReaderNode *f, size_t from) {
    for (size_t i = from; i < f->kids.len; i++) {
        const LispReaderNode *k = node_at(index, f->kids.items[i]);
        if (k->kind == LISP_READER_STRING) return i + 1 < f->kids.len ? str_view(&k->name) : SV_LIT("");
        if (k->kind == LISP_READER_LIST && !(k->kids.len == 0) && symbol_named(node_at(index, k->kids.items[0]), "DECLARE")) {
            continue;
        }
        break;
    }
    return SV_LIT("");
}

static void push_def(Indexer *index, LispLibSourceDef d) {
    if (d.kind == LISP_LIB_FUNCTION || d.kind == LISP_LIB_MACRO) d.returns = return_type(str_view(&d.doc));
    array_push(&index->out->defs, d);
}

static void def_function(Indexer *index, const LispReaderNode *f, LispLibSourceKind kind) {
    if (f->kids.len < 3) return;
    LispLibSourceDef d = {0};
    d.kind = kind;
    if (!def_name(index, f->kids.items[1], &d)) return;
    const LispReaderNode *ll = node_at(index, f->kids.items[2]);
    if (ll->kind == LISP_READER_LIST) d.lambda_list = inner_text(index, ll);
    d.doc = str_from(body_doc(index, f, 3));
    push_def(index, d);
}

static void def_generic(Indexer *index, const LispReaderNode *f) {
    if (f->kids.len < 3) return;
    LispLibSourceDef d = {0};
    d.kind = LISP_LIB_GENERIC;
    if (!def_name(index, f->kids.items[1], &d)) return;
    const LispReaderNode *ll = node_at(index, f->kids.items[2]);
    if (ll->kind == LISP_READER_LIST) d.lambda_list = inner_text(index, ll);
    LispReaderIndices methods = {0};
    for (size_t i = 3; i < f->kids.len; i++) {
        const LispReaderNode *opt = node_at(index, f->kids.items[i]);
        if (opt->kind != LISP_READER_LIST || opt->kids.len < 2) continue;
        const LispReaderNode *o = node_at(index, opt->kids.items[0]);
        if (!is_keyword(o)) continue;
        if (sv_eq_cstr(str_view(&o->name), "DOCUMENTATION") && node_at(index, opt->kids.items[1])->kind == LISP_READER_STRING) str_set(&d.doc, str_view(&node_at(index, opt->kids.items[1])->name));
        if (sv_eq_cstr(str_view(&o->name), "METHOD")) array_push(&methods, f->kids.items[i]);
    }
    const LispLibSourceDef generic = d;
    push_def(index, d);
    for (size_t i = 0; i < methods.len; ++i) def_method(index, node_at(index, methods.items[i]), 0, &generic);
    array_free(&methods);
}

/** @brief A defmethod (`name_at` = 1) or a defgeneric's `(:method ...)` option (`name_at` = 0). */
static void def_method(Indexer *index, const LispReaderNode *f, size_t name_at, const LispLibSourceDef *generic) {
    LispLibSourceDef d = {0};
    d.kind = LISP_LIB_METHOD;
    if (generic != NULL) {
        d.name = str_from(str_view(&generic->name));
        d.package = str_from(str_view(&generic->package));
        d.line = node_at(index, f->kids.items[0])->range.line;
        d.col = node_at(index, f->kids.items[0])->range.col;
        d.end_col = node_at(index, f->kids.items[0])->range.end_col;
    } else if (f->kids.len < 3 || !def_name(index, f->kids.items[name_at], &d)) {
        return;
    }
    size_t i = name_at + 1;
    while (i < f->kids.len && node_at(index, f->kids.items[i])->kind != LISP_READER_LIST) i++;  // qualifiers
    if (i >= f->kids.len) {
        free_def(&d);
        return;
    }
    const LispReaderNode *ll = node_at(index, f->kids.items[i]);
    d.lambda_list = inner_text(index, ll);
    for (size_t j = 0; j < ll->kids.len; ++j) {
        int p = ll->kids.items[j];
        const LispReaderNode *param = node_at(index, p);
        if (param->kind == LISP_READER_SYMBOL && param->name.len && param->name.ptr[0] == '&') break;
        if (param->kind != LISP_READER_LIST || param->kids.len != 2) continue;
        const LispReaderNode *spec = node_at(index, param->kids.items[1]);
        if (spec->kind == LISP_READER_SYMBOL) {
            str_set(&d.specializer, str_view(&spec->name));
            break;
        }
    }
    d.doc = str_from(body_doc(index, f, i + 1));
    push_def(index, d);
}

static void def_class(Indexer *index, const LispReaderNode *f, LispLibSourceKind kind) {
    if (f->kids.len < 3) return;
    LispLibSourceDef d = {0};
    d.kind = kind;
    if (!def_name(index, f->kids.items[1], &d)) return;
    const LispReaderNode *supers = node_at(index, f->kids.items[2]);
    if (supers->kind == LISP_READER_LIST) {
        for (size_t j = 0; j < supers->kids.len; ++j) {
            int s = supers->kids.items[j];
            if (node_at(index, s)->kind == LISP_READER_SYMBOL) strlist_push(&d.supers, str_view(&node_at(index, s)->name));
        }
    }
    for (size_t i = 4; i < f->kids.len; i++) {
        const LispReaderNode *opt = node_at(index, f->kids.items[i]);
        if (opt->kind == LISP_READER_LIST && opt->kids.len >= 2 &&
            sv_eq_cstr(str_view(&node_at(index, opt->kids.items[0])->name), "DOCUMENTATION") && node_at(index, opt->kids.items[1])->kind == LISP_READER_STRING) {
            str_set(&d.doc, str_view(&node_at(index, opt->kids.items[1])->name));
        }
    }
    StrView class_name = str_view(&d.name);
    push_def(index, d);
    // Slot readers and accessors.
    if (f->kids.len < 4 || node_at(index, f->kids.items[3])->kind != LISP_READER_LIST) return;
    const LispReaderNode *slots = node_at(index, f->kids.items[3]);
    for (size_t i = 0; i < slots->kids.len; ++i) {
        int s = slots->kids.items[i];
        const LispReaderNode *slot = node_at(index, s);
        if (slot->kind != LISP_READER_LIST) continue;
        StrView slot_doc = SV_LIT("");
        LispReaderIndices names = {0};
        for (size_t j = 1; j + 1 < slot->kids.len; j += 2) {
            StrView key = str_view(&node_at(index, slot->kids.items[j])->name);
            if (sv_eq_cstr(key, "DOCUMENTATION") && node_at(index, slot->kids.items[j + 1])->kind == LISP_READER_STRING) {
                slot_doc = str_view(&node_at(index, slot->kids.items[j + 1])->name);
            }
            if (sv_eq_cstr(key, "READER") || sv_eq_cstr(key, "ACCESSOR")) array_push(&names, slot->kids.items[j + 1]);
        }
        for (size_t j = 0; j < names.len; ++j) {
            int n = names.items[j];
            LispLibSourceDef a = {0};
            a.kind = LISP_LIB_ACCESSOR;
            if (!def_name(index, n, &a)) continue;
            a.lambda_list = str_from_cstr("object");
            a.specializer = str_from(class_name);
            a.doc = str_from(slot_doc);
            push_def(index, a);
        }
        array_free(&names);
    }
}

static void def_struct(Indexer *index, const LispReaderNode *f) {
    if (f->kids.len < 2) return;
    LispLibSourceDef d = {0};
    d.kind = LISP_LIB_STRUCT;
    const LispReaderNode *n = node_at(index, f->kids.items[1]);
    if (!def_name(index, n->kind == LISP_READER_LIST && !(n->kids.len == 0) ? n->kids.items[0] : f->kids.items[1], &d)) return;
    if (f->kids.len > 2 && node_at(index, f->kids.items[2])->kind == LISP_READER_STRING) str_set(&d.doc, str_view(&node_at(index, f->kids.items[2])->name));
    push_def(index, d);
}

static void def_type(Indexer *index, const LispReaderNode *f) {
    if (f->kids.len < 3) return;
    LispLibSourceDef d = {0};
    d.kind = LISP_LIB_TYPE;
    if (!def_name(index, f->kids.items[1], &d)) return;
    const LispReaderNode *ll = node_at(index, f->kids.items[2]);
    if (ll->kind == LISP_READER_LIST) d.lambda_list = inner_text(index, ll);
    d.doc = str_from(body_doc(index, f, 3));
    if (f->kids.len > 3) d.value = source_text(index, node_at(index, f->kids.items[f->kids.len - 1])->range, 300);
    push_def(index, d);
}

static void def_variable(Indexer *index, const LispReaderNode *f, LispLibSourceKind kind) {
    if (f->kids.len < 2) return;
    LispLibSourceDef d = {0};
    d.kind = kind;
    if (!def_name(index, f->kids.items[1], &d)) return;
    if (f->kids.len > 2) d.value = source_text(index, node_at(index, f->kids.items[2])->range, 120);
    if (f->kids.len > 3 && node_at(index, f->kids.items[3])->kind == LISP_READER_STRING) str_set(&d.doc, str_view(&node_at(index, f->kids.items[3])->name));
    push_def(index, d);
}

LispLibSource lisp_lib_index_source(const StrView *lines, size_t count) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispLibSource result = {0};
    Indexer index = {.lines = lines, .count = count, .tree = &tree, .out = &result,
                     .current = SV_LIT("COMMON-LISP-USER")};
    for (size_t i = 0; i < tree.top.len; ++i) index_form(&index, tree.top.items[i], 0);
    lisp_reader_tree_free(&tree);
    return result;
}

void lisp_lib_source_free(LispLibSource *source) {
    for (size_t i = 0; i < source->packages.len; ++i) free_package(&source->packages.items[i]);
    for (size_t i = 0; i < source->defs.len; ++i) free_def(&source->defs.items[i]);
    array_free(&source->packages);
    array_free(&source->defs);
}
