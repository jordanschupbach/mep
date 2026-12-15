#include "prolog_lsp_decl.h"

#include <ctype.h>

static Str predicate_key(StrView name, int arity) {
    Str key = str_from(name);
    str_appendf(&key, "/%d", arity);
    return key;
}

static Str compact(StrView text, size_t limit) {
    Str out = {0};
    bool space = false;
    for (size_t i = 0; i < text.len; ++i) {
        const unsigned char c = (unsigned char)text.ptr[i];
        if (isspace(c)) {
            space = out.len != 0;
        } else {
            if (space) str_push(&out, ' ');
            space = false;
            str_push(&out, (char)c);
        }
    }
    if (out.len > limit) {
        while (limit && ((unsigned char)out.ptr[limit] & 0xc0) == 0x80) --limit;
        str_truncate(&out, limit);
        str_append_cstr(&out, "…");
    }
    return out;
}

static void extract_clause(PrologDeclarations *file, StrView text, TSNode node) {
    PrologPredicateClause clause;
    if (!prolog_lsp_predicate_clause(text, node, &clause)) return;
    bool added;
    const int index = prolog_predicate_index_group(&file->lookup, str_view(&clause.key), clause.qualifier.len != 0,
                                                   (int)file->predicates.len, &added);
    array_push(&file->order, ((PrologClauseOrder){clause.key, clause.first}));
    clause.key = (Str){0};
    if (added) {
        const PrologPredicate p = {
            .name = clause.name, .qualifier = clause.qualifier, .head = compact(clause.head, 160),
            .arity = clause.arity, .line = clause.line, .col = clause.col, .end_col = clause.end_col,
            .doc_block = -1, .dcg = clause.dcg,
        };
        array_push(&file->predicates, p);
        clause.name = (Str){0};
        clause.qualifier = (Str){0};
    }
    PrologPredicate *p = &file->predicates.items[index];
    array_push(&p->spans, ((PrologClauseSpan){clause.first, clause.last}));
    if (clause.last > p->end_line) p->end_line = clause.last;
    prolog_lsp_predicate_clause_free(&clause);
}

static StrList indicator_list(StrView text, TSNode node) {
    StrList keys = {0};
    PrologNodes items = prolog_node_list_items(node);
    for (size_t i = 0; i < items.len; ++i) {
        Str name = {0};
        int arity;
        if (prolog_node_indicator(text, items.items[i], &name, &arity)) {
            str_appendf(&name, "/%d", arity);
            strlist_push(&keys, str_view(&name));
        }
        str_free(&name);
    }
    prolog_nodes_free(&items);
    return keys;
}

static void extract_module(PrologDeclarations *file, StrView text, const PrologNodes *args, PrologDirectiveRow *row) {
    const TSNode module = args->items[0];
    if (prolog_node_is(module, "atom")) {
        str_free(&file->module);
        file->module = prolog_lsp_unquote_atom(prolog_node_text(text, module));
    }
    file->module_line = row->line;
    if (args->len >= 2) {
        StrList exports = indicator_list(text, args->items[1]);
        for (size_t i = 0; i < exports.len; ++i) {
            const StrView key = str_view(&exports.items[i]);
            strlist_push(&file->exports, key);
            strmap_put(&file->lookup.exports, key, NULL);
        }
        strlist_free(&exports);
    }
    str_free(&row->text);
    row->text = str_printf(":- module(%s, [...]).", str_cstr(&file->module));
}

static void append_import(PrologDeclarations *file, StrView text, StrView kind, TSNode spec) {
    PrologImport import = {0};
    prolog_lsp_import_spec(text, spec, &import.library, &import.path);
    if (!import.library.len && !import.path.len) {
        str_free(&import.library);
        str_free(&import.path);
        return;
    }
    import.kind = str_from(kind);
    import.spec = compact(prolog_node_text(text, spec), SV_NPOS);
    const TSPoint start = ts_node_start_point(spec), end = ts_node_end_point(spec);
    import.line = (int)start.row;
    import.col = (int)start.column;
    import.end_col = end.row == start.row ? (int)end.column : import.col;
    array_push(&file->imports, import);
}

static void selective_import(PrologDeclarations *file, StrView text, StrView kind, TSNode spec,
                             const PrologDirective *directive) {
    append_import(file, text, kind, spec);
    if (!directive->selective || directive->args.len < 2 || !file->imports.len) return;
    PrologImport *import = &file->imports.items[file->imports.len - 1];
    import->selective = true;
    StrList keys = indicator_list(text, directive->args.items[1]);
    for (size_t i = 0; i < keys.len; ++i) strlist_push(&import->only, str_view(&keys.items[i]));
    strlist_free(&keys);
}

static void extract_declaration(PrologDeclarations *file, StrView text, StrView kind, TSNode spec) {
    PrologNodes items = prolog_node_comma_items(text, spec);
    for (size_t i = 0; i < items.len; ++i) {
        Str name = {0};
        int arity;
        TSNode atom;
        if (prolog_node_indicator(text, items.items[i], &name, &arity) ||
            (sv_eq_cstr(kind, "meta_predicate") && prolog_node_callable(text, items.items[i], &name, &arity, &atom))) {
            str_appendf(&name, "/%d", arity);
            prolog_predicate_index_declare(&file->lookup, str_view(&name), kind);
        }
        str_free(&name);
    }
    prolog_nodes_free(&items);
}

static void extract_directive(PrologDeclarations *file, StrView text, TSNode node) {
    PrologDirective directive;
    prolog_lsp_directive(text, node, &directive);
    if (ts_node_is_null(directive.body)) {
        prolog_lsp_directive_free(&directive);
        return;
    }
    Str summary = compact(prolog_node_text(text, directive.body), 120);
    PrologDirectiveRow row = {
        .kind = directive.name, .text = str_printf(":- %s.", str_cstr(&summary)),
        .line = (int)ts_node_start_point(node).row, .end_line = (int)ts_node_end_point(node).row,
    };
    directive.name = (Str){0};
    str_free(&summary);
    const StrView kind = str_view(&row.kind);
    const PrologNodes *args = &directive.args;
    if (directive.kind == PROLOG_DIRECTIVE_MODULE && !file->module.len) {
        extract_module(file, text, args, &row);
    } else if (directive.kind == PROLOG_DIRECTIVE_CONSULT) {
        for (size_t i = 0; i < args->len; ++i) append_import(file, text, kind, args->items[i]);
    } else if (directive.kind == PROLOG_DIRECTIVE_IMPORT) {
        const TSNode first = args->items[0];
        if (prolog_node_is(first, "list_notation")) {
            PrologNodes specs = prolog_node_list_items(first);
            for (size_t i = 0; i < specs.len; ++i) selective_import(file, text, kind, specs.items[i], &directive);
            prolog_nodes_free(&specs);
        } else {
            selective_import(file, text, kind, first, &directive);
        }
    } else if (directive.kind == PROLOG_DIRECTIVE_DECLARE) {
        for (size_t i = 0; i < args->len; ++i) extract_declaration(file, text, kind, args->items[i]);
    }
    array_push(&file->directives, row);
    prolog_lsp_directive_free(&directive);
}

static void index_docs(PrologDeclarations *file) {
    for (size_t i = 0; i < file->blocks.len; ++i) {
        const PrologDocBlock *block = &file->blocks.items[i];
        if (block->module_doc && !file->module_doc.len) {
            str_set(&file->module_doc, str_view(&block->body));
            str_set(&file->module_title, str_view(&block->title));
        }
        for (size_t j = 0; j < block->modes.len; ++j) {
            Str name = {0};
            int arity;
            bool dcg;
            if (prolog_lsp_parse_mode(str_view(&block->modes.items[j]), &name, &arity, &dcg)) {
                str_appendf(&name, "/%d", arity);
                prolog_predicate_index_add_doc(&file->lookup, str_view(&name), (int)i);
            }
            str_free(&name);
        }
    }
}

void prolog_lsp_extract_declarations(StrView source, const TSTree *tree, PrologDeclarations *out) {
    *out = (PrologDeclarations){.module_line = -1};
    prolog_predicate_index_init(&out->lookup);
    ARRAY(StrView) lines = ARRAY_INIT;
    StrView rest = source, line;
    while (sv_split_next(&rest, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    out->blocks = prolog_lsp_scan_docs(lines.items, lines.len);
    index_docs(out);
    TSTreeCursor cursor = ts_tree_cursor_new(ts_tree_root_node(tree));
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            const TSNode node = ts_tree_cursor_current_node(&cursor);
            if (prolog_node_is(node, "clause_term")) extract_clause(out, source, node);
            else if (prolog_node_is(node, "directive_term")) extract_directive(out, source, node);
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
    for (size_t i = 0; i < out->predicates.len; ++i) {
        PrologPredicate *p = &out->predicates.items[i];
        const StrView name = str_view(&p->name);
        Str key = predicate_key(name, p->arity);
        if (!p->qualifier.len) {
            prolog_predicate_index_add_name(&out->lookup, name, (int)i);
            p->exported = strmap_has(&out->lookup.exports, str_view(&key));
        }
        p->doc_block = prolog_predicate_index_doc(&out->lookup, str_view(&key));
        if (p->doc_block < 0)
            p->doc_block = prolog_lsp_adjacent_doc(&out->blocks, lines.items, lines.len, p->spans.items[0].first, name);
        str_free(&key);
    }
    array_free(&lines);
}

void prolog_lsp_declarations_free(PrologDeclarations *file) {
    str_free(&file->module);
    str_free(&file->module_doc);
    str_free(&file->module_title);
    strlist_free(&file->exports);
    for (size_t i = 0; i < file->predicates.len; ++i) {
        PrologPredicate *p = &file->predicates.items[i];
        str_free(&p->name);
        str_free(&p->qualifier);
        str_free(&p->head);
        array_free(&p->spans);
    }
    for (size_t i = 0; i < file->imports.len; ++i) {
        PrologImport *import = &file->imports.items[i];
        str_free(&import->kind);
        str_free(&import->spec);
        str_free(&import->library);
        str_free(&import->path);
        strlist_free(&import->only);
    }
    for (size_t i = 0; i < file->directives.len; ++i) {
        str_free(&file->directives.items[i].kind);
        str_free(&file->directives.items[i].text);
    }
    for (size_t i = 0; i < file->order.len; ++i) str_free(&file->order.items[i].key);
    array_free(&file->predicates);
    array_free(&file->imports);
    array_free(&file->directives);
    array_free(&file->order);
    prolog_lsp_doc_blocks_free(&file->blocks);
    prolog_predicate_index_free(&file->lookup);
}

PrologPredicateDoc prolog_lsp_predicate_doc(const PrologDeclarations *file, const PrologPredicate *p) {
    const StrView name = str_view(&p->name);
    Str key = predicate_key(name, p->arity);
    const PrologPredicateDoc doc = {
        .name = name, .head = str_view(&p->head), .qualifier = str_view(&p->qualifier),
        .module = str_view(&file->module), .clause_count = p->spans.len, .arity = p->arity, .dcg = p->dcg,
        .exported = strmap_has(&file->lookup.exports, str_view(&key)),
        .declaration = prolog_predicate_index_declaration(&file->lookup, str_view(&key)),
        .block = p->doc_block < 0 ? NULL : &file->blocks.items[p->doc_block],
    };
    str_free(&key);
    return doc;
}
