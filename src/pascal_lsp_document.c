#include "pascal_lsp_document.h"

#include <tree_sitter/api.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "embed/lsp/pascal_system.pas.h"

extern const TSLanguage *tree_sitter_pascal(void);

static PascalLspFile *make_file(const PascalTokens *tokens, const PascalTokenIndices *code,
                               StrView path, StrView real, bool builtin, bool want_locals) {
    PascalLspFile *file = xcalloc(1, sizeof(*file));
    file->path = str_from(path);
    file->real = str_from(real);
    file->extracted = pascal_decl_extract(tokens, code, want_locals);
    pascal_decl_index_init(&file->index);
    const PascalDeclarations *decls = &file->extracted.declarations;
    for (size_t i = 0; i < decls->len; ++i) {
        const PascalDeclaration *decl = &decls->items[i];
        pascal_decl_index_add(&file->index, str_view(&decl->lname), str_view(&decl->container), (int)i);
    }
    file->view = (PascalResolveFile){decls, &file->index, str_view(&file->extracted.unit), builtin};
    return file;
}

static PascalLspFile *source_file(StrView source, StrView path, StrView real, bool builtin) {
    PascalLexResult lex;
    pascal_lex(source, &lex);
    PascalTokenIndices code = pascal_lsp_index_code_tokens(&lex.tokens, NULL);
    PascalLspFile *file = make_file(&lex.tokens, &code, path, real, builtin, false);
    array_free(&code);
    pascal_lex_free(&lex);
    return file;
}

PascalLspFile *pascal_lsp_read_file(StrView path, StrView real) {
    Str filename = str_from(path), source = STR_INIT;
    PascalLspFile *file = NULL;
    if (fs_read_file(str_cstr(&filename), &source)) {
        file = source_file(str_view(&source), path, real, false);
    }
    str_free(&source);
    str_free(&filename);
    return file;
}

void pascal_lsp_file_free(PascalLspFile *file) {
    if (!file) return;
    pascal_decl_index_free(&file->index);
    pascal_decl_extract_free(&file->extracted);
    str_free(&file->path);
    str_free(&file->real);
    free(file);
}

static PascalLspFile *system_file;

static void init_system_file(void) {
    system_file = source_file(sv_from_cstr(kEmbed_lsp_pascal_system_pas), SV_LIT(""), SV_LIT(""), true);
}

const PascalLspFile *pascal_lsp_system_file(void) {
    static Once once = ONCE_INIT;
    once_run(&once, init_system_file);
    return system_file;
}

PascalLspDocument *pascal_lsp_analyze(const StrView *lines, size_t count, StrView path, StrView real) {
    PascalLspDocument *doc = xcalloc(1, sizeof(*doc));
    doc->line_count = count ? count : 1;
    doc->lines = xcalloc(doc->line_count, sizeof(*doc->lines));
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) total += lines[i].len + (i != 0);
    str_reserve(&doc->text, total);
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&doc->text, '\n');
        str_append(&doc->text, lines[i]);
    }
    const char *source = str_cstr(&doc->text);
    size_t offset = 0;
    for (size_t i = 0; i < doc->line_count; ++i) {
        const size_t len = i < count ? lines[i].len : 0;
        doc->lines[i] = sv_make(source + offset, len);
        offset += len + 1;
    }
    pascal_lex(str_view(&doc->text), &doc->lex);
    doc->reverse = xcalloc(doc->lex.tokens.len, sizeof(*doc->reverse));
    doc->code = pascal_lsp_index_code_tokens(&doc->lex.tokens, doc->reverse);
    doc->first_tokens = xcalloc(doc->line_count + 1, sizeof(*doc->first_tokens));
    pascal_lsp_index_lines(&doc->lex.tokens, doc->first_tokens, doc->line_count + 1);
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_pascal());
    doc->tree = ts_parser_parse_string(parser, NULL, source, (uint32_t)doc->text.len);
    ts_parser_delete(parser);
    doc->file = make_file(&doc->lex.tokens, &doc->code, path, real, false, true);
    return doc;
}

void pascal_lsp_document_free(PascalLspDocument *doc) {
    if (!doc) return;
    pascal_lsp_file_free(doc->file);
    if (doc->tree) ts_tree_delete(doc->tree);
    array_free(&doc->code);
    pascal_lex_free(&doc->lex);
    free(doc->reverse);
    free(doc->first_tokens);
    free(doc->lines);
    str_free(&doc->text);
    free(doc);
}

int pascal_lsp_name_at(const PascalLspDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line > doc->line_count) return -1;
    bool inside;
    const int token = pascal_lsp_token_at(&doc->lex.tokens, doc->first_tokens[line], line, col, &inside);
    if (token < 0 || doc->lex.tokens.items[token].kind != PASCAL_IDENTIFIER) return -1;
    return doc->reverse[token];
}

void pascal_lsp_document_completion_cursor(const PascalLspDocument *doc, int line, int col,
                                           PascalCompletionCursor *cursor, int *receiver) {
    *receiver = -1;
    if (line < 0 || (size_t)line >= doc->line_count) {
        *cursor = (PascalCompletionCursor){.suppressed = true};
        return;
    }
    *cursor = pascal_lsp_completion_cursor(&doc->lex.tokens, doc->first_tokens[line], doc->lines[line], line, col);
    if (cursor->dot_token >= 0) *receiver = doc->reverse[cursor->dot_token] - 1;
}
