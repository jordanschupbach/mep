#include "prolog_lsp_navigation.h"

#include "prolog_lsp_help.h"

static void add_location(PrologLocations *out, StrView path, PrologRange range) {
    array_push(out, ((PrologLocation){str_from(path), range}));
}

static const PrologPredicate *find_predicate(const PrologFile *file, StrView key) {
    const int index = prolog_predicate_index_find(&file->native.lookup, key);
    return index < 0 ? NULL : &file->native.predicates.items[index];
}

static void add_builtin_definition(PrologLocations *out, const PrologResolved *resolved, StrView name, int arity,
                                   PrologModuleLoader load_module) {
    if (!load_module || !resolved->builtins.len) return;
    Str key = str_from(name);
    str_appendf(&key, "/%d", arity);
    for (size_t i = 0; i < resolved->builtins.len; ++i) {
        const StrView module = sv_from_cstr(resolved->builtins.items[i]->module);
        if (sv_eq_cstr(module, "system")) continue;
        const PrologFile *file = load_module(module);
        const PrologPredicate *p = file ? find_predicate(file, str_view(&key)) : NULL;
        if (p) {
            add_location(out, str_view(&file->path), (PrologRange){p->line, p->col, p->line, p->end_col});
            break;
        }
    }
    str_free(&key);
}

PrologLocations prolog_lsp_definitions(const PrologLspDocument *doc, int line, int col,
                                      PrologLibraryRoot library_root, PrologModuleLoader load_module) {
    PrologLocations out = ARRAY_INIT;
    if (line < 0 || (size_t)line >= doc->source.line_count) return out;
    const PrologDeclarations *decls = &doc->decls->native;
    for (size_t i = 0; i < decls->imports.len; ++i) {
        const PrologImport *import = &decls->imports.items[i];
        if (import->line != line || col < import->col || col > import->end_col) continue;
        const StrView root = library_root && import->library.len ? library_root() : SV_LIT("");
        PrologFiles files = prolog_lsp_import_files(doc, import, root);
        if (files.len) {
            const PrologFile *file = files.items[0];
            const int row = file->native.module_line < 0 ? 0 : file->native.module_line;
            add_location(&out, str_view(&file->path), (PrologRange){row, 0, row, 0});
        }
        prolog_lsp_index_files_free(&files);
        return out;
    }

    const TSNode node = prolog_lsp_document_node(doc, line, col);
    if (prolog_node_is(node, "variable_term")) {
        PrologNodes vars = prolog_lsp_variable_occurrences(&doc->source, node);
        if (vars.len) add_location(&out, SV_LIT(""), prolog_lsp_node_range(vars.items[0]));
        prolog_nodes_free(&vars);
        return out;
    }

    PrologFoundOccurrence occurrence;
    if (prolog_lsp_occurrence_at(&doc->source, node, &occurrence)) {
        const StrView name = str_view(&occurrence.name);
        PrologResolved targets = prolog_lsp_resolve(doc, name, occurrence.arity, str_view(&occurrence.qualifier),
                                                   load_module);
        for (size_t i = 0; i < targets.refs.len; ++i) {
            const PrologResolvedRef ref = targets.refs.items[i];
            const PrologPredicate *p = &ref.file->native.predicates.items[ref.index];
            const StrView path = ref.file == doc->decls ? SV_LIT("") : str_view(&ref.file->path);
            add_location(&out, path, (PrologRange){p->line, p->col, p->line, p->end_col});
        }
        if (!out.len) add_builtin_definition(&out, &targets, name, occurrence.arity, load_module);
        prolog_lsp_resolved_free(&targets);
    }
    prolog_lsp_occurrence_free(&occurrence);
    return out;
}

void prolog_lsp_locations_free(PrologLocations *locations) {
    for (size_t i = 0; i < locations->len; ++i) str_free(&locations->items[i].path);
    array_free(locations);
}

static bool defines_occurrence(const PrologFile *file, const PrologFoundOccurrence *occurrence) {
    const StrView name = str_view(&occurrence->name);
    const StrView qualifier = str_view(&occurrence->qualifier);
    Str key = str_from(name);
    str_appendf(&key, "/%d", occurrence->arity);
    const bool unqualified = find_predicate(file, str_view(&key)) != NULL;
    str_free(&key);
    if (unqualified) return true;
    for (size_t i = 0; i < file->native.predicates.len; ++i) {
        const PrologPredicate *p = &file->native.predicates.items[i];
        if (p->arity == occurrence->arity && sv_eq(str_view(&p->qualifier), qualifier) &&
            sv_eq(str_view(&p->name), name)) return true;
    }
    return false;
}

static void rename_target(const PrologLspDocument *doc, TSNode node, PrologRenameTarget *target) {
    *target = (PrologRenameTarget){0};
    if (prolog_node_is(node, "variable_term")) {
        const StrView name = prolog_node_text(str_view(&doc->source.text), node);
        if (!sv_eq_cstr(name, "_"))
            *target = (PrologRenameTarget){str_from(name), prolog_lsp_node_range(node), true};
        return;
    }
    PrologFoundOccurrence occurrence;
    if (prolog_lsp_occurrence_at(&doc->source, node, &occurrence) && defines_occurrence(doc->decls, &occurrence)) {
        *target = (PrologRenameTarget){occurrence.name, prolog_lsp_node_range(occurrence.node), true};
        occurrence.name = (Str){0};
    }
    prolog_lsp_occurrence_free(&occurrence);
}

void prolog_lsp_prepare_rename(const PrologLspDocument *doc, int line, int col, PrologRenameTarget *target) {
    rename_target(doc, prolog_lsp_document_node(doc, line, col), target);
}

PrologTextEdits prolog_lsp_rename(const PrologLspDocument *doc, int line, int col, StrView name, Str *error) {
    PrologTextEdits edits = ARRAY_INIT;
    const TSNode node = prolog_lsp_document_node(doc, line, col);
    PrologRenameTarget target;
    rename_target(doc, node, &target);
    str_free(&target.placeholder);
    if (!target.found) {
        str_append_cstr(error, "nothing to rename here (a variable or a predicate this file defines)");
        return edits;
    }
    Str spelling = prolog_lsp_rename_spelling(name, prolog_node_is(node, "variable_term"), error);
    if (spelling.len) {
        PrologReferences refs = prolog_lsp_source_references(&doc->source, node, str_view(&doc->decls->native.module));
        for (size_t i = 0; i < refs.len; ++i) {
            const PrologTextEdit edit = {str_from(str_view(&spelling)), prolog_lsp_node_range(refs.items[i].node)};
            array_push(&edits, edit);
        }
        prolog_lsp_references_free(&refs);
    }
    str_free(&spelling);
    return edits;
}

void prolog_lsp_text_edits_free(PrologTextEdits *edits) {
    for (size_t i = 0; i < edits->len; ++i) str_free(&edits->items[i].text);
    array_free(edits);
}

static Str variable_hover(const PrologLspDocument *doc, TSNode node, int line) {
    const StrView name = prolog_node_text(str_view(&doc->source.text), node);
    if (sv_eq_cstr(name, "_")) return (Str){0};
    const TSNode clause = prolog_top_level_at(doc->source.tree, ts_node_start_byte(node));
    PrologNodes vars = prolog_lsp_variable_occurrences(&doc->source, node);
    const size_t count = vars.len;
    prolog_nodes_free(&vars);
    const int start = ts_node_is_null(clause) ? line : (int)ts_node_start_point(clause).row;
    Str markdown = str_from_cstr("```prolog\n");
    str_append(&markdown, name);
    str_appendf(&markdown, "\n```\n\nVariable of the clause at line %d (%zu %s).",
                start + 1, count, count == 1 ? "occurrence: a singleton" : "occurrences");
    return markdown;
}

static Str import_hover(const PrologLspDocument *doc, const PrologImport *import, PrologLibraryRoot library_root) {
    const StrView root = library_root && import->library.len ? library_root() : SV_LIT("");
    PrologFiles files = prolog_lsp_import_files(doc, import, root);
    Str markdown = {0};
    if (files.len) {
        const PrologFile *file = files.items[0];
        if (file->native.module.len) markdown = prolog_lsp_module_help(doc, str_view(&file->native.module));
        if (!markdown.len) {
            str_free(&markdown);
            markdown = str_printf("```prolog\n%s\n```\n\n*%s*", str_cstr(&import->spec), str_cstr(&file->path));
        }
    }
    prolog_lsp_index_files_free(&files);
    if (!markdown.len && import->library.len) {
        str_free(&markdown);
        markdown = prolog_lsp_module_help(doc, str_view(&import->library));
    }
    return markdown;
}

static Str qualifier_hover(const PrologLspDocument *doc, TSNode node) {
    const StrView text = str_view(&doc->source.text);
    const size_t end = ts_node_end_byte(node);
    if (end >= text.len || text.ptr[end] != ':' || !prolog_node_is(node, "atom")) return (Str){0};
    Str atom = prolog_lsp_unquote_atom(prolog_node_text(text, node));
    Str markdown = prolog_lsp_module_help(doc, str_view(&atom));
    str_free(&atom);
    return markdown;
}

Str prolog_lsp_hover(const PrologLspDocument *doc, int line, int col, PrologLibraryRoot library_root,
                     PrologModuleLoader load_module, PrologRange *range) {
    *range = (PrologRange){0};
    const TSNode node = prolog_lsp_document_node(doc, line, col);
    if (ts_node_is_null(node)) return (Str){0};
    if (prolog_node_is(node, "variable_term")) {
        Str markdown = variable_hover(doc, node, line);
        if (markdown.len) *range = prolog_lsp_node_range(node);
        return markdown;
    }

    const PrologDeclarations *file = &doc->decls->native;
    for (size_t i = 0; i < file->imports.len; ++i) {
        const PrologImport *import = &file->imports.items[i];
        if (import->line != line || col < import->col || col > import->end_col) continue;
        Str markdown = import_hover(doc, import, library_root);
        if (markdown.len) *range = (PrologRange){line, import->col, line, import->end_col};
        return markdown;
    }

    PrologFoundOccurrence occurrence;
    if (!prolog_lsp_occurrence_at(&doc->source, node, &occurrence)) {
        prolog_lsp_occurrence_free(&occurrence);
        Str markdown = qualifier_hover(doc, node);
        if (markdown.len) *range = prolog_lsp_node_range(node);
        return markdown;
    }

    const StrView name = str_view(&occurrence.name);
    PrologResolved targets = prolog_lsp_resolve(doc, name, occurrence.arity, str_view(&occurrence.qualifier),
                                               load_module);
    Str markdown = !targets.refs.len && !targets.builtins.len && occurrence.arity == 0
                   ? prolog_lsp_module_help(doc, name) : prolog_lsp_resolved_help(&targets, 4);
    if (markdown.len) *range = prolog_lsp_node_range(occurrence.node);
    prolog_lsp_resolved_free(&targets);
    prolog_lsp_occurrence_free(&occurrence);
    return markdown;
}
