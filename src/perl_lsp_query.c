#include "perl_lsp_query.h"

#include <string.h>

#include "perl_lsp_docs.h"
#include "pl_dialect.h"
#include "tree_sitter/api.h"

typedef ARRAY(StrView) LineViews;
typedef ARRAY(const PerlLspFile *) Files;

struct PerlLspDocument {
    Str source;
    LineViews lines;
    TSTree *tree;
    PerlLspFile file;
    PerlLspAssignments assignments;
    bool prolog;
};

PerlLspDocument *perl_lsp_analyze(const StrView *lines, size_t count, StrView path) {
    PerlLspDocument *doc = calloc(1, sizeof(*doc));
    if (!doc) abort();
    if (!count) {
        array_push(&doc->lines, SV_LIT(""));
    } else {
        for (size_t i = 0; i < count; ++i) {
            if (i) str_push(&doc->source, '\n');
            str_append(&doc->source, lines[i]);
        }
        array_reserve(&doc->lines, count);
        size_t offset = 0;
        for (size_t i = 0; i < count; ++i) {
            array_push(&doc->lines, sv_sub(str_view(&doc->source), offset, lines[i].len));
            offset += lines[i].len + 1;
        }
    }
    const StrView source = str_view(&doc->source);
    doc->prolog = !sv_ends_with(path, SV_LIT(".pm")) && !strcmp(pl_dialect(source), "prolog");
    doc->tree = perl_lsp_parse(source);
    doc->file = perl_lsp_file_declarations(path, source, doc->prolog ? NULL : doc->tree);
    if (!doc->prolog) doc->assignments = perl_lsp_collect_assignments(doc->tree, source);
    return doc;
}

void perl_lsp_document_free(PerlLspDocument *doc) {
    if (!doc) return;
    perl_lsp_file_free(&doc->file);
    perl_lsp_assignments_free(&doc->assignments);
    if (doc->tree) ts_tree_delete(doc->tree);
    array_free(&doc->lines);
    str_free(&doc->source);
    free(doc);
}

const StrView *perl_lsp_document_lines(const PerlLspDocument *doc, size_t *count) {
    *count = doc->lines.len;
    return doc->lines.items;
}

bool perl_lsp_is_prolog(const PerlLspDocument *doc) { return doc->prolog; }

static Files context_files(const PerlLspDocument *doc) {
    Files files = ARRAY_INIT;
    if (doc) array_push(&files, &doc->file);
    const size_t count = perl_lsp_workspace_file_count();
    for (size_t i = 0; i < count; ++i) {
        const PerlLspFile *file = perl_lsp_workspace_file_at(i);
        if (doc && doc->file.real.len && sv_eq(str_view(&file->real), str_view(&doc->file.real))) continue;
        array_push(&files, file);
    }
    return files;
}

static PerlLspTypeContext context(const PerlLspDocument *doc, const Files *files, int line) {
    const PerlDecl *package = doc ? perl_lsp_declaration_at(&doc->file.symbols, PERL_DECL_PACKAGE, line) : NULL;
    return (PerlLspTypeContext){
        doc ? &doc->file : NULL, doc ? &doc->assignments : NULL,
        files->items, files->len, package ? str_view(&package->name) : SV_LIT("main"),
    };
}

static bool has_line(const PerlLspDocument *doc, int line) {
    return line >= 0 && (size_t)line < doc->lines.len;
}

static TSNode node_at(const PerlLspDocument *doc, int line, int column) {
    TSNode node = {0};
    if (has_line(doc, line)) perl_lsp_node_at(doc->tree, doc->lines.items[line], line, column, &node);
    return node;
}

static PerlLspRange range_of(TSNode node) {
    const TSPoint first = ts_node_start_point(node), last = ts_node_end_point(node);
    return (PerlLspRange){(int)first.row, (int)first.column, (int)last.row, (int)last.column};
}

Str perl_lsp_documentation(const PerlLspDocument *doc, StrView name) {
    const int last = doc ? (int)doc->lines.len - 1 : 0;
    Files files = context_files(doc);
    const PerlLspTypeContext ctx = context(doc, &files, last);
    Str markdown = perl_lsp_doc_for(&ctx, name, last);
    array_free(&files);
    return markdown;
}

static StrView kind_word(const PerlDecl *decl) {
    switch (decl->kind) {
        case PERL_DECL_PACKAGE: return decl->is_class ? SV_LIT("class") : SV_LIT("package");
        case PERL_DECL_SUB: return decl->is_method ? SV_LIT("method") : SV_LIT("sub");
        case PERL_DECL_CONSTANT: return SV_LIT("constant");
    }
    return SV_LIT("");
}

PerlOutlineRows perl_lsp_outline(const PerlLspDocument *doc) {
    PerlOutlineRows rows = ARRAY_INIT;
    const PerlDecls *file = &doc->file.symbols;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PerlDecl *decl = &file->declarations.items[i];
        const PerlOutlineRow row = {
            kind_word(decl), str_view(&decl->name), str_view(&decl->qualified), str_view(&decl->signature),
            perl_lsp_doc_summary(decl), decl->selection.line, decl->depth,
        };
        array_push(&rows, row);
    }
    return rows;
}

void perl_lsp_outline_free(PerlOutlineRows *rows) {
    for (size_t i = 0; i < rows->len; ++i) str_free(&rows->items[i].summary);
    array_free(rows);
}

static int symbol_kind(const PerlDecl *decl) {
    switch (decl->kind) {
        case PERL_DECL_PACKAGE: return decl->is_class ? 5 : 4;
        case PERL_DECL_CONSTANT: return 14;
        case PERL_DECL_SUB:
            if (sv_eq_cstr(str_view(&decl->name), "new")) return 9;
            return decl->is_method ? 6 : 12;
    }
    return 12;
}

PerlSymbols perl_lsp_symbols(const PerlLspDocument *doc) {
    PerlSymbols symbols = ARRAY_INIT;
    const PerlDecls *file = &doc->file.symbols;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PerlDecl *decl = &file->declarations.items[i];
        const PerlSymbol symbol = {
            str_view(&decl->name), decl->kind == PERL_DECL_PACKAGE ? SV_LIT("") : str_view(&decl->signature),
            symbol_kind(decl), decl->range, decl->selection, decl->parent,
        };
        array_push(&symbols, symbol);
    }
    return symbols;
}

void perl_lsp_symbols_free(PerlSymbols *symbols) { array_free(symbols); }

PerlSyntaxDiagnostics perl_lsp_diagnostics(const PerlLspDocument *doc) {
    if (!doc->tree || doc->prolog) return (PerlSyntaxDiagnostics)ARRAY_INIT;
    return perl_lsp_syntax_diagnostics(doc->tree, str_view(&doc->source), doc->lines.items, doc->lines.len);
}

PerlSyntaxFolds perl_lsp_folds(const PerlLspDocument *doc) {
    return doc->prolog || !doc->tree ? (PerlSyntaxFolds)ARRAY_INIT : perl_lsp_syntax_folds(doc->tree);
}

void perl_lsp_folds_free(PerlSyntaxFolds *folds) { array_free(folds); }

PerlCompletions perl_lsp_complete_at(const PerlLspDocument *doc, int line, int column) {
    if (doc->prolog || !has_line(doc, line)) return (PerlCompletions)ARRAY_INIT;
    Files files = context_files(doc);
    const PerlLspTypeContext ctx = context(doc, &files, line);
    const int first = line > 6 ? line - 6 : 0;
    PerlCompletions result = perl_lsp_completions(&ctx, doc->tree, str_view(&doc->source), doc->lines.items + first,
                                                (size_t)(line - first + 1), doc->lines.len, line, column);
    array_free(&files);
    return result;
}

static void free_target(PerlLspTarget *target) {
    str_free(&target->name);
    str_free(&target->receiver);
}

PerlHover perl_lsp_hover(const PerlLspDocument *doc, int line, int column) {
    PerlHover hover = {0};
    if (doc->prolog) return hover;
    const TSNode node = node_at(doc, line, column);
    if (ts_node_is_null(node)) return hover;
    Files files = context_files(doc);
    const PerlLspTypeContext ctx = context(doc, &files, line);
    PerlLspTarget target = perl_lsp_target(&ctx, node, str_view(&doc->source), line);
    if (target.kind != PERL_TARGET_NONE) {
        hover.range = range_of(node);
        hover.text = perl_lsp_hover_text(&ctx, target.kind, str_view(&target.name), str_view(&target.receiver),
                                        target.receiver_is_class, node, line);
    }
    free_target(&target);
    array_free(&files);
    return hover;
}

PerlSignatureHelp perl_lsp_signature(const PerlLspDocument *doc, int line, int column) {
    if (doc->prolog || !has_line(doc, line)) return (PerlSignatureHelp){0};
    Str text = STR_INIT;
    for (int i = line > 12 ? line - 12 : 0; i < line; ++i) {
        str_append(&text, doc->lines.items[i]);
        str_push(&text, ' ');
    }
    str_append(&text, sv_sub(doc->lines.items[line], 0, column > 0 ? (size_t)column : 0));
    Files files = context_files(doc);
    const PerlLspTypeContext ctx = context(doc, &files, line);
    PerlSignatureHelp help = perl_lsp_signature_at(&ctx, str_view(&text), line);
    array_free(&files);
    str_free(&text);
    return help;
}

PerlLocations perl_lsp_definition(const PerlLspDocument *doc, int line, int column) {
    PerlLocations locations = ARRAY_INIT;
    if (doc->prolog) return locations;
    const TSNode node = node_at(doc, line, column);
    if (ts_node_is_null(node)) return locations;
    Files files = context_files(doc);
    const PerlLspTypeContext ctx = context(doc, &files, line);
    PerlLspTarget target = perl_lsp_target(&ctx, node, str_view(&doc->source), line);
    if (target.kind == PERL_TARGET_VARIABLE) {
        PerlLocation loc = {0};
        if (perl_lsp_variable_declaration(doc->tree, str_view(&doc->source), str_view(&target.name), line, &loc.range)) {
            array_push(&locations, loc);
        }
    } else if (target.kind != PERL_TARGET_NONE) {
        PerlLspDeclRefs refs = perl_lsp_resolve_target(&ctx, target.kind, str_view(&target.name),
                                                     str_view(&target.receiver), target.receiver_is_class, node);
        for (size_t i = 0; i < refs.len; ++i) {
            const PerlLspDeclRef ref = refs.items[i];
            PerlLocation loc = {.range = ref.file->symbols.declarations.items[ref.index].selection};
            if (ref.file != &doc->file) loc.path = str_from(str_view(&ref.file->path));
            array_push(&locations, loc);
        }
        array_free(&refs);
    }
    free_target(&target);
    array_free(&files);
    return locations;
}

void perl_lsp_locations_free(PerlLocations *locations) {
    for (size_t i = 0; i < locations->len; ++i) str_free(&locations->items[i].path);
    array_free(locations);
}

static PerlLspOccurrences occurrences(const PerlLspDocument *doc, TSNode node, int line) {
    if (ts_node_is_null(node)) return (PerlLspOccurrences)ARRAY_INIT;
    Files files = context_files(doc);
    const PerlLspTypeContext ctx = context(doc, &files, line);
    const StrView source = str_view(&doc->source);
    PerlLspTarget target = perl_lsp_target(&ctx, node, source, line);
    PerlLspOccurrences found = perl_lsp_occurrences(doc->tree, source, &doc->file, target.kind,
                                                   str_view(&target.name), line);
    free_target(&target);
    array_free(&files);
    return found;
}

PerlLspOccurrences perl_lsp_references(const PerlLspDocument *doc, int line, int column) {
    return doc->prolog ? (PerlLspOccurrences)ARRAY_INIT : occurrences(doc, node_at(doc, line, column), line);
}

void perl_lsp_occurrences_free(PerlLspOccurrences *refs) { array_free(refs); }

PerlRenameTarget perl_lsp_prepare_rename(const PerlLspDocument *doc, int line, int column) {
    PerlRenameTarget target = {0};
    if (doc->prolog) return target;
    const TSNode node = node_at(doc, line, column);
    PerlLspOccurrences refs = occurrences(doc, node, line);
    if (refs.len) {
        const uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
        target.found = true;
        target.range = range_of(node);
        if (end > start && end <= doc->source.len) target.placeholder = str_from(sv_sub(str_view(&doc->source), start, end - start));
    }
    array_free(&refs);
    return target;
}

PerlFormatEdits perl_lsp_rename(const PerlLspDocument *doc, int line, int column, StrView original, Str *error) {
    PerlFormatEdits edits = ARRAY_INIT;
    if (doc->prolog || !doc->tree) {
        str_append_cstr(error, "not a Perl document");
        return edits;
    }
    StrView name = original;
    if (name.len && name.ptr[0] && strchr("$@%&", name.ptr[0])) name = sv_tail(name, 1);
    if (!perl_lsp_valid_rename_name(name)) {
        str_append_cstr(error, "not a Perl name: ");
        str_append(error, original);
        return edits;
    }
    PerlLspOccurrences refs = perl_lsp_references(doc, line, column);
    if (!refs.len) str_append_cstr(error, "nothing to rename here");
    for (size_t i = 0; i < refs.len; ++i) {
        array_push(&edits, ((PerlFormatEdit){refs.items[i].range, str_from(name)}));
    }
    array_free(&refs);
    return edits;
}
