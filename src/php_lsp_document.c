#include "php_lsp_document.h"

#include <stdlib.h>

#include "base/mem.h"
#include "php_lsp_type.h"
#include "tree_sitter/api.h"

PhpLspDocument *php_lsp_document_new(const StrView *lines, size_t count, StrView path) {
    PhpLspDocument *doc = xcalloc(1, sizeof *doc);
    const PhpWorkspacePath resolved = php_lsp_workspace_path(path);
    doc->file.path = resolved.path;
    doc->file.real = resolved.real;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&doc->text, '\n');
        str_append(&doc->text, lines[i]);
    }
    doc->line_count = count ? count : 1;
    doc->lines = xcalloc(doc->line_count, sizeof *doc->lines);
    const char *source = str_cstr(&doc->text);
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        doc->lines[i] = (StrView){source + offset, lines[i].len};
        offset += lines[i].len + 1;
    }
    if (!count) doc->lines[0] = SV_LIT("");
    doc->tokens = php_lex(str_view(&doc->text), false);
    doc->line_starts = xcalloc(doc->line_count + 1, sizeof *doc->line_starts);
    php_lsp_index_lines(&doc->tokens, doc->line_starts, doc->line_count + 1);
    doc->tree = php_lsp_parse(str_view(&doc->text));
    php_lsp_extract(str_view(&doc->text), &doc->tokens, &doc->file.symbols);
    return doc;
}

void php_lsp_document_free(PhpLspDocument *doc) {
    if (!doc) return;
    php_lsp_indexed_file_free(&doc->file);
    if (doc->tree) ts_tree_delete(doc->tree);
    php_tokens_free(&doc->tokens);
    free(doc->line_starts);
    free(doc->lines);
    str_free(&doc->text);
    free(doc);
}

typedef ARRAY(const PhpIndexedFile *) SearchFiles;

/* The open document shadows its indexed copy. The files own the returned paths. */
static SearchFiles search_files(const PhpLspDocument *doc) {
    SearchFiles files = ARRAY_INIT;
    const size_t count = php_lsp_index_file_count();
    array_reserve(&files, count + (doc != NULL));
    if (doc) array_push(&files, &doc->file);
    for (size_t i = 0; i < count; ++i) {
        const PhpIndexedFile *file = php_lsp_index_file_at(i);
        if (doc && doc->file.real.len && sv_eq(str_view(&file->real), str_view(&doc->file.real))) continue;
        array_push(&files, file);
    }
    return files;
}

static PhpTypeContext query_context(const PhpLspDocument *doc, SearchFiles files) {
    return (PhpTypeContext){
        .tokens = &doc->tokens, .line_starts = doc->line_starts, .line_count = doc->line_count + 1,
        .document = &doc->file, .files = files.items, .file_count = files.len,
    };
}

static int document_token(const PhpLspDocument *doc, int line, int column) {
    bool inside = false;
    return php_lsp_token_at(&doc->tokens, doc->line_starts, doc->line_count + 1, line, column, &inside);
}

Str php_lsp_document_doc(const PhpLspDocument *doc, StrView name) {
    SearchFiles files = search_files(doc);
    Str result = php_lsp_documentation(files.items, files.len, name);
    array_free(&files);
    return result;
}

PhpSyntaxDiagnostics php_lsp_document_diagnostics(const PhpLspDocument *doc) {
    return php_lsp_syntax_diagnostics(doc->tree, doc->lines, doc->line_count);
}

PhpSyntaxFolds php_lsp_document_folds(const PhpLspDocument *doc) {
    return php_lsp_folds(&doc->tokens);
}

PhpCompletions php_lsp_document_completions(const PhpLspDocument *doc, int line, int column) {
    if (line < 0 || (size_t)line >= doc->line_count) return (PhpCompletions){0};
    SearchFiles files = search_files(doc);
    PhpCompletions items = php_lsp_complete(query_context(doc, files), doc->lines[line], line, column);
    array_free(&files);
    return items;
}

Str php_lsp_document_hover(const PhpLspDocument *doc, int line, int column, PhpLspRange *range) {
    SearchFiles files = search_files(doc);
    Str text = php_lsp_hover(query_context(doc, files), line, column, range);
    array_free(&files);
    return text;
}

PhpSignature php_lsp_document_signature(const PhpLspDocument *doc, int line, int column) {
    SearchFiles files = search_files(doc);
    const PhpTypeContext ctx = query_context(doc, files);
    PhpSignature result = php_lsp_signature(&ctx, line, column);
    array_free(&files);
    return result;
}

size_t php_lsp_document_definitions(const PhpLspDocument *doc, int line, int column, PhpDefinition *out, size_t capacity) {
    SearchFiles files = search_files(doc);
    const size_t count = php_lsp_definitions(query_context(doc, files), line, column, out, capacity);
    array_free(&files);
    return count;
}

PhpReferences php_lsp_document_references(const PhpLspDocument *doc, int line, int column) {
    const PhpTypeContext ctx = query_context(doc, (SearchFiles){0});
    return php_lsp_references(&ctx, document_token(doc, line, column));
}

StrView php_lsp_document_prepare_rename(const PhpLspDocument *doc, int line, int column, PhpLspRange *range) {
    return php_lsp_prepare_rename(&doc->tokens, document_token(doc, line, column), range);
}

PhpTextEdits php_lsp_document_rename(const PhpLspDocument *doc, int line, int column, StrView name, Str *error) {
    const PhpTypeContext ctx = query_context(doc, (SearchFiles){0});
    return php_lsp_rename(&ctx, document_token(doc, line, column), name, error);
}

size_t php_lsp_document_symbol_count(const PhpLspDocument *doc) {
    return doc->file.symbols.declarations.len;
}

bool php_lsp_document_outline_at(const PhpLspDocument *doc, size_t index, PhpOutline *out) {
    if (index >= php_lsp_document_symbol_count(doc)) return false;
    *out = php_lsp_outline_row(&doc->file.symbols.declarations.items[index]);
    return true;
}

bool php_lsp_document_symbol_at(const PhpLspDocument *doc, size_t index, PhpSymbol *out) {
    if (index >= php_lsp_document_symbol_count(doc)) return false;
    php_lsp_symbol(&doc->file.symbols.declarations.items[index], out);
    return true;
}

PhpLspDocument *php_lsp_document_from_text(StrView source, StrView path) {
    ARRAY(StrView) lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&source, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    PhpLspDocument *doc = php_lsp_document_new(lines.items, lines.len, path);
    array_free(&lines);
    return doc;
}
