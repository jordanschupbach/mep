#include "lisp_lsp_hover.h"

#include "lisp_lsp_cl_names.h"
#include "lisp_lsp_library_hover.h"
#include "lisp_lsp_vocab.h"
#include "lisp_reader.h"

static bool cl_package(StrView package) {
    return !package.len || sv_eq_cstr(package, "CL") || sv_eq_cstr(package, "COMMON-LISP");
}

Str lisp_lsp_first_paragraph(StrView doc) {
    Str out = {0};
    bool last_space = false;
    int newlines = 0;
    for (size_t i = 0; i < doc.len; ++i) {
        char c = doc.ptr[i];
        if (c == '\n') {
            if (++newlines >= 2 && out.len) break;
        }
        if (c == '\n' || c == ' ' || c == '\t') {
            if (!last_space && out.len) str_push(&out, ' ');
            last_space = true;
            continue;
        }
        newlines = 0;
        str_push(&out, c);
        last_space = false;
    }
    if (out.len && str_view(&out).ptr[out.len - 1] == ' ') str_truncate(&out, out.len - 1);
    return out;
}

static Str with_origin(const char *prefix, const LispBinding *b) {
    Str out = str_from_cstr(prefix);
    str_append(&out, str_view(&b->origin));
    str_push(&out, ')');
    return out;
}

Str lisp_lsp_binding_title(const LispBinding *b) {
    switch (b->kind) {
        case LISP_BIND_GLOBAL: return str_from_cstr("special variable");
        case LISP_BIND_CONSTANT: return str_from_cstr("constant");
        case LISP_BIND_GLOBAL_SYMBOL_MACRO: return str_from_cstr("global symbol macro");
        case LISP_BIND_FUNCTION: return str_from_cstr("function");
        case LISP_BIND_MACRO: return str_from_cstr("macro");
        case LISP_BIND_GENERIC: return str_from_cstr("generic function");
        case LISP_BIND_ACCESSOR:
        case LISP_BIND_STRUCT_FN:
        case LISP_BIND_PARAM: return str_from(str_view(&b->origin));
        case LISP_BIND_SETF_FN: return str_from_cstr("setf function");
        case LISP_BIND_TYPE_NAME: return with_origin("type (", b);
        case LISP_BIND_LEXICAL: return with_origin(b->special ? "special binding (" : "lexical variable (", b);
        case LISP_BIND_SYMBOL_MACRO: return with_origin("symbol macro (", b);
        case LISP_BIND_LOCAL_FUNCTION: return with_origin("local function (", b);
        case LISP_BIND_LOCAL_MACRO: return with_origin("local macro (", b);
        case LISP_BIND_BLOCK_NAME: return str_from_cstr("block name");
        case LISP_BIND_TAG_NAME: return str_from_cstr("go tag");
        case LISP_BIND_LOOP_VAR: return with_origin("loop variable (", b);
    }
    return (Str){0};
}

static Str lower(StrView name) {
    Str text = str_from(name);
    str_ascii_lower(&text);
    return text;
}

static Str heading(StrView name, StrView arguments, bool callable) {
    Str text = {0};
    if (callable) str_push(&text, '(');
    Str label = lower(name);
    str_append(&text, str_view(&label));
    str_free(&label);
    if (callable) {
        if (arguments.len) {
            str_push(&text, ' ');
            str_append(&text, arguments);
        }
        str_push(&text, ')');
    }
    str_push(&text, '\n');
    return text;
}

static Str describe_binding(const LispBinding *b) {
    StrView arguments = str_view(&b->lambda_text);
    bool callable = b->ns == LISP_SCOPE_FUNC && arguments.len;
    if (arguments.len >= 2 && arguments.ptr[0] == '(' && arguments.ptr[arguments.len - 1] == ')')
        arguments = sv_sub(arguments, 1, arguments.len - 2);
    Str text = heading(str_view(&b->name), arguments, callable);
    Str title = lisp_lsp_binding_title(b);
    str_append(&text, str_view(&title));
    str_free(&title);
    str_appendf(&text, ", %s on line %d", b->scope == 0 ? "defined" : "bound", b->range.line + 1);
    if (b->conditional) str_append_cstr(&text, " (under a feature conditional)");
    if (b->doc.len) {
        Str paragraph = lisp_lsp_first_paragraph(str_view(&b->doc));
        str_append_cstr(&text, "\n\n");
        str_append(&text, str_view(&paragraph));
        str_free(&paragraph);
    }
    return text;
}

static Str describe_cl(const LispClDecl *d) {
    Str text = heading(sv_from_cstr(d->name), sv_from_cstr(d->lambda_list), lisp_lsp_cl_is_operator(d));
    str_append_cstr(&text, "COMMON-LISP ");
    for (const char *p = d->kinds; *p; ++p) str_push(&text, *p == ',' ? '/' : *p == '-' ? ' ' : *p);
    const LispLspVocabEntry *v = lisp_lsp_find_vocab(sv_from_cstr(d->name));
    if (v) {
        str_append_cstr(&text, "\n\n");
        str_append_cstr(&text, v->doc);
    }
    if (d->doc[0]) {
        str_append_cstr(&text, v ? "\n\nSBCL: " : "\n\n");
        str_append_cstr(&text, d->doc);
    }
    return text;
}

static Str describe_vocab(StrView name, const LispLspVocabEntry *entry, const char *kind) {
    Str text = lower(name);
    str_appendf(&text, " (%s)\n%s\n\n%s", kind, entry->detail, entry->doc);
    return text;
}

static bool in_loop(const LispReaderTree *tree, int node) {
    int parent = tree->nodes.items[node].parent;
    if (parent < 0) return false;
    const LispReaderNode *p = &tree->nodes.items[parent];
    if (p->kind != LISP_READER_LIST || !p->kids.len || p->kids.items[0] == node) return false;
    const LispReaderNode *op = &tree->nodes.items[p->kids.items[0]];
    return op->kind == LISP_READER_SYMBOL && !op->uninterned && cl_package(str_view(&op->package)) &&
           sv_eq_cstr(str_view(&op->name), "LOOP");
}

static Str library_hover(const LispReaderTree *tree, int node, StrView path, bool on_prefix) {
    LispLibQuery query = lisp_lib_query(tree, path);
    Str result = {0};
    const LispReaderNode *n = &tree->nodes.items[node];
    const LispLibSourcePackage *pkg = lisp_lib_symbol_package(query.view, &query.refs, n);
    if (pkg) {
        StrView name = str_view(&pkg->name);
        result = on_prefix ? lisp_lib_package_hover(query.view, &query.refs, name, str_view(&n->package))
                           : lisp_lib_symbol_hover(query.view, &query.refs, tree, name, node);
    }
    lisp_lib_query_free(&query);
    return result;
}

static Str binding_hover(const LispReaderTree *tree, const StrView *lines, size_t count, int node, bool other_package) {
    LispBindingIndex index = lisp_lsp_binding_index(tree, lines, count);
    int id = lisp_scope_occurrence_at(&index.scopes, node);
    int binding = -1;
    if (id >= 0) {
        const LispOccurrence *occ = &index.scopes.occurrences.items[id];
        binding = occ->binding;
        if (binding < 0 && occ->ns == LISP_SCOPE_DATA && !other_package) {
            binding = lisp_scope_global_by_name(&index.scopes, index.bindings.items, lisp_lsp_binding_name_at,
                                                str_view(&tree->nodes.items[node].name));
        }
    }
    Str result = binding >= 0 ? describe_binding(&index.bindings.items[binding]) : (Str){0};
    lisp_lsp_binding_index_free(&index);
    return result;
}

static void hover_symbol(LispDocumentHover *out, const LispReaderTree *tree, const StrView *lines, size_t count,
                         int node, int line, int col, StrView path) {
    const LispReaderNode *n = &tree->nodes.items[node];
    StrView name = str_view(&n->name), pkg = str_view(&n->package);
    const LispLspVocabEntry *v = in_loop(tree, node) ? lisp_lsp_find_loop_keyword(name) : NULL;
    if (v) {
        out->text = describe_vocab(name, v, "loop keyword");
        return;
    }
    v = name.len && name.ptr[0] == '&' ? lisp_lsp_find_vocab(name) : NULL;
    if (v) {
        out->text = describe_vocab(name, v, "lambda-list keyword");
        return;
    }
    if (sv_eq_cstr(pkg, "KEYWORD")) {
        out->text = str_from_cstr(":");
        Str label = lower(name);
        str_append(&out->text, str_view(&label));
        str_free(&label);
        str_append_cstr(&out->text, "\nkeyword: a symbol in the KEYWORD package, which evaluates to itself.");
        return;
    }
    bool other_package = !cl_package(pkg) && !n->uninterned;
    if (other_package) {
        bool on_prefix = col < n->name_col && line == n->range.line;
        out->text = library_hover(tree, node, path, on_prefix);
        if (out->text.len) {
            out->markdown = true;
            return;
        }
        str_free(&out->text);
    }
    out->text = binding_hover(tree, lines, count, node, other_package);
    if (out->text.len) return;
    const LispClDecl *d = cl_package(pkg) ? lisp_lsp_find_cl(str_cstr(&n->name)) : NULL;
    if (d) {
        out->text = describe_cl(d);
        return;
    }
    if (!pkg.len && !n->uninterned) {
        out->text = library_hover(tree, node, path, false);
        out->markdown = out->text.len > 0;
    }
}

LispDocumentHover lisp_lsp_hover(const StrView *lines, size_t count, int line, int col, StrView path) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispDocumentHover out = {0};
    int node = lisp_scope_symbol_at(&tree, line, col);
    if (node >= 0) {
        out.range = tree.nodes.items[node].range;
        hover_symbol(&out, &tree, lines, count, node, line, col, path);
        out.found = out.text.len > 0;
    }
    lisp_reader_tree_free(&tree);
    return out;
}
