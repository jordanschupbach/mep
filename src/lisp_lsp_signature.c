#include "lisp_lsp_signature.h"

#include "lisp_lsp_hover.h"
#include "lisp_lsp_lambda.h"
#include "lisp_lsp_library_doc.h"
#include "lisp_lsp_vocab.h"
#include "lisp_reader.h"

typedef enum ParamKind { REQUIRED, OPTIONAL, REST, KEY, AUX } ParamKind;
typedef struct Param {
    ParamKind kind;
    Str key;
} Param;
typedef ARRAY(Param) Params;

static bool before(int line, int col, int other_line, int other_col) {
    return line < other_line || (line == other_line && col < other_col);
}

static int enclosing_list(const LispReaderTree *tree, int line, int col) {
    int best = -1;
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const LispReaderNode *n = &tree->nodes.items[i];
        if (n->kind != LISP_READER_LIST) continue;
        LispReaderRange r = n->range;
        if (before(line, col, r.line, r.col + 1)) continue;
        if (!before(line, col, r.end_line, r.end_col) &&
            (line != r.end_line || col != r.end_col || r.end_col == 0)) continue;
        if (best < 0) {
            best = (int)i;
        } else {
            LispReaderRange previous = tree->nodes.items[best].range;
            if (before(previous.line, previous.col, r.line, r.col)) best = (int)i;
        }
    }
    return best;
}

int lisp_lsp_enclosing_operator(const LispReaderTree *tree, int line, int col, int *list) {
    int id = enclosing_list(tree, line, col);
    if (list) *list = id;
    if (id < 0) return -1;
    const LispReaderIndices *kids = &tree->nodes.items[id].kids;
    if (!kids->len || tree->nodes.items[kids->items[0]].kind != LISP_READER_SYMBOL) return -1;
    return kids->items[0];
}

int lisp_lsp_typed_arguments(const LispReaderTree *tree, int list, int line, int col) {
    const LispReaderIndices *kids = &tree->nodes.items[list].kids;
    int count = 0;
    for (size_t i = 1; i < kids->len; ++i) {
        LispReaderRange range = tree->nodes.items[kids->items[i]].range;
        if (before(range.line, range.col, line, col)) ++count;
    }
    return count;
}

static Str keyword_name(StrView spelling) {
    LispReaderTree tree = lisp_reader_read(&spelling, 1);
    Str name = {0};
    if (tree.top.len) {
        name = str_from(lisp_lsp_lambda_keyword(&tree, lisp_lsp_analysis_reader_node, tree.top.items[0]));
    }
    lisp_reader_tree_free(&tree);
    return name;
}

static Params signature_params(StrView lambda, StrList *labels) {
    StrList entries = lisp_lsp_lambda_split(lambda);
    Params params = {0};
    ParamKind mode = REQUIRED;
    bool skip = false;
    for (size_t i = 0; i < entries.len; ++i) {
        if (skip) {
            skip = false;
            continue;
        }
        StrView entry = str_view(&entries.items[i]);
        if (entry.len && entry.ptr[0] == '&') {
            Str upper = str_from(entry);
            str_ascii_upper(&upper);
            StrView marker = str_view(&upper);
            if (sv_eq_cstr(marker, "&OPTIONAL")) mode = OPTIONAL;
            else if (sv_eq_cstr(marker, "&REST") || sv_eq_cstr(marker, "&BODY")) mode = REST;
            else if (sv_eq_cstr(marker, "&KEY")) mode = KEY;
            else if (sv_eq_cstr(marker, "&AUX")) mode = AUX;
            else if (sv_eq_cstr(marker, "&WHOLE") || sv_eq_cstr(marker, "&ENVIRONMENT")) skip = true;
            str_free(&upper);
            continue;
        }
        if (mode == AUX) continue;
        Param param = {.kind = mode};
        if (mode == KEY) param.key = keyword_name(entry);
        array_push(&params, param);
        strlist_push(labels, entry);
    }
    strlist_free(&entries);
    return params;
}

static int parameter_index(const Params *params, ParamKind kind, int nth) {
    for (size_t i = 0; i < params->len; ++i) {
        if (params->items[i].kind == kind && nth-- == 0) return (int)i;
    }
    return -1;
}

static int active_parameter(const LispReaderTree *tree, int list, int line, int col, const Params *params) {
    const LispReaderIndices *kids = &tree->nodes.items[list].kids;
    int arg = 0, cursor_arg = -1;
    for (size_t i = 1; i < kids->len; ++i) {
        LispReaderRange range = tree->nodes.items[kids->items[i]].range;
        if (before(line, col, range.line, range.col)) break;
        if (!before(range.end_line, range.end_col, line, col)) {
            cursor_arg = (int)i;
            arg = (int)i - 1;
            break;
        }
        arg = (int)i;
    }
    int required = 0, optional = 0;
    for (size_t i = 0; i < params->len; ++i) {
        if (params->items[i].kind == REQUIRED) ++required;
        if (params->items[i].kind == OPTIONAL) ++optional;
    }
    if (arg < required) return parameter_index(params, REQUIRED, arg);
    if (arg < required + optional) return parameter_index(params, OPTIONAL, arg - required);

    // The keyword itself and its following value select the same parameter.
    int relative = arg - required - optional;
    int key_arg = relative % 2 == 1 ? arg : cursor_arg;
    if (key_arg >= 0) {
        const LispReaderNode *node = &tree->nodes.items[kids->items[key_arg]];
        if (node->kind == LISP_READER_SYMBOL && sv_eq_cstr(str_view(&node->package), "KEYWORD")) {
            StrView prefix = sv_from_cstr(str_cstr(&node->name));
            for (size_t i = 0; i < params->len; ++i) {
                const Param *p = &params->items[i];
                if (p->kind == KEY && p->key.len && sv_starts_with(str_view(&p->key), prefix)) return (int)i;
            }
        }
    }
    return parameter_index(params, REST, 0);
}

LispSignatureParams lisp_lsp_signature_params(const LispReaderTree *tree, int list, int line, int col, StrView lambda) {
    LispSignatureParams result = {0};
    Params params = signature_params(lambda, &result.params);
    result.active = active_parameter(tree, list, line, col, &params);
    for (size_t i = 0; i < params.len; ++i) str_free(&params.items[i].key);
    array_free(&params);
    return result;
}

static LispOperatorSignature library_signature(const LispReaderTree *tree, const LispLibView *view,
                                               const LispLibraryRefs *refs, StrView pkg, int node, int arg_count) {
    StrView name = str_view(&tree->nodes.items[node].name);
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
    const LispLibSourceDef *def = NULL;
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *candidate = defs.items[i];
        if (candidate->kind == LISP_LIB_FUNCTION || candidate->kind == LISP_LIB_MACRO) {
            def = candidate;
            break;
        }
    }
    if (!def) {
        LispLibMethodChoice choice = lisp_lib_choose_method(view, refs, tree, pkg, name, node);
        def = choice.method && choice.method->doc.len ? choice.method : choice.generic ? choice.generic : choice.method;
        strlist_free(&choice.others);
    }
    if (!def) return (LispOperatorSignature){0};

    Str lower = str_from(name);
    str_ascii_lower(&lower);
    StrView doc = str_view(&def->doc);
    StrList signatures = lisp_lib_doc_signatures(doc, str_view(&lower));
    str_free(&lower);
    StrView lambda = str_view(&def->lambda_list);
    if (signatures.len) lambda = str_view(&signatures.items[0]);
    for (size_t i = 0; i < signatures.len; ++i) {
        StrView candidate = str_view(&signatures.items[i]);
        LispLspLambdaShape shape = lisp_lsp_lambda_text(candidate);
        bool fits = shape.rest || shape.key || shape.required + shape.optional >= arg_count;
        strlist_free(&shape.keys);
        if (fits) {
            lambda = candidate;
            break;
        }
    }
    LispOperatorSignature out = {true, str_from(lambda), lisp_lsp_first_paragraph(doc)};
    strlist_free(&signatures);
    return out;
}

static bool cl_package(StrView pkg) {
    return !pkg.len || sv_eq_cstr(pkg, "CL") || sv_eq_cstr(pkg, "COMMON-LISP");
}

LispOperatorSignature lisp_lsp_operator_signature(const LispReaderTree *tree, const LispBindingIndex *index,
                                                 const LispLibView *view, const LispLibraryRefs *refs,
                                                 int node, int arg_count) {
    const LispReaderNode *op = &tree->nodes.items[node];
    const LispLibSourcePackage *pkg = lisp_lib_symbol_package(view, refs, op);
    if (pkg) return library_signature(tree, view, refs, str_view(&pkg->name), node, arg_count);

    int occurrence = lisp_scope_occurrence_at(&index->scopes, node);
    int binding = occurrence >= 0 ? index->scopes.occurrences.items[occurrence].binding : -1;
    if (binding >= 0) {
        const LispBinding *b = &index->bindings.items[binding];
        StrView lambda = str_view(&b->lambda_text);
        if (b->ns != LISP_SCOPE_FUNC || !lambda.len) return (LispOperatorSignature){0};
        if (lambda.len >= 2 && lambda.ptr[0] == '(' && lambda.ptr[lambda.len - 1] == ')')
            lambda = sv_sub(lambda, 1, lambda.len - 2);
        return (LispOperatorSignature){true, str_from(lambda), lisp_lsp_first_paragraph(str_view(&b->doc))};
    }
    if (!cl_package(str_view(&op->package))) return (LispOperatorSignature){0};
    const LispClDecl *d = lisp_lsp_find_cl(str_cstr(&op->name));
    if (!d || !lisp_lsp_cl_is_operator(d)) return (LispOperatorSignature){0};
    const LispLspVocabEntry *v = lisp_lsp_find_vocab(sv_from_cstr(d->name));
    return (LispOperatorSignature){true, str_from_cstr(d->lambda_list), str_from_cstr(v ? v->doc : d->doc)};
}

static LispDocumentSignature signature_at(const LispReaderTree *tree, const LispBindingIndex *index,
                                          int node, int list, int line, int col, StrView path) {
    LispDocumentSignature out = {.parameters.active = -1};
    const LispReaderNode *op = &tree->nodes.items[node];
    StrView pkg = str_view(&op->package);
    LispLibQuery query = {0};
    if (!cl_package(pkg)) query = lisp_lib_query(tree, path);
    int arg_count = lisp_lsp_typed_arguments(tree, list, line, col) + 1;
    LispOperatorSignature source = lisp_lsp_operator_signature(tree, index, query.view, &query.refs, node, arg_count);
    if (!source.found && !pkg.len && !query.view) {
        query = lisp_lib_query(tree, path);
        if (query.view) source = lisp_lsp_operator_signature(tree, index, query.view, &query.refs, node, arg_count);
    }
    if (source.found) {
        out.found = true;
        out.documentation = source.documentation;
        Str label = str_from(str_view(lisp_lib_symbol_package(query.view, &query.refs, op) ? &op->text : &op->name));
        str_ascii_lower(&label);
        out.label = str_from_cstr("(");
        str_append(&out.label, str_view(&label));
        if (source.lambda.len) {
            str_push(&out.label, ' ');
            str_append(&out.label, str_view(&source.lambda));
        }
        str_push(&out.label, ')');
        str_free(&label);
        out.parameters = lisp_lsp_signature_params(tree, list, line, col, str_view(&source.lambda));
    }
    str_free(&source.lambda);
    lisp_lib_query_free(&query);
    return out;
}

LispDocumentSignature lisp_lsp_signature(const StrView *lines, size_t count, int line, int col, StrView path) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispDocumentSignature out = {.parameters.active = -1};
    int list;
    int op = lisp_lsp_enclosing_operator(&tree, line, col, &list);
    if (op >= 0 && !lisp_reader_range_contains(tree.nodes.items[op].range, line, col)) {
        LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
        out = signature_at(&tree, &index, op, list, line, col, path);
        lisp_lsp_binding_index_free(&index);
    }
    lisp_reader_tree_free(&tree);
    return out;
}

void lisp_lsp_signature_free(LispDocumentSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->parameters.params);
}
