#include "haskell_lsp.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/mem.h"
#include "haskell_lsp_docs.h"
#include "haskell_lsp_workspace.h"

struct HaskellLspCore {
    HaskellWorkspace workspace;
    HaskellStdIndex stdlib;
};

struct HaskellLspDocument {
    Str text, path, real;
    HaskellNames lines;
    HaskellSyntax syntax;
    HaskellCodeTokens code;
    HaskellFileDecls file;
};

typedef struct IndexedFile {
    HaskellFileDecls file;
    Arena metadata;
} IndexedFile;

static StrView retain(Arena *arena, StrView view) {
    if (!view.len) return (StrView){0};
    return sv_make(arena_strndup(arena, view.ptr, view.len), view.len);
}

static void *index_extract(StrView path, StrView real, StrView text, size_t *declarations) {
    (void)real;
    IndexedFile *indexed = xcalloc(1, sizeof(*indexed));
    arena_init(&indexed->metadata);
    HaskellTokens tokens = haskell_lex(text);
    HaskellCodeTokens code = haskell_code_tokens(&tokens);
    indexed->file = haskell_extract_file(text, (HaskellExtractInput){&tokens, &code}, false);
    HaskellFileDecls *file = &indexed->file;
    file->path = retain(&indexed->metadata, path);
    file->module = retain(&indexed->metadata, file->module);
    for (size_t i = 0; i < file->imports.len; i++) {
        HaskellParsedImport *import = &file->imports.items[i];
        import->module = retain(&indexed->metadata, import->module);
        import->alias = retain(&indexed->metadata, import->alias);
        for (size_t j = 0; j < import->names.len; j++) import->names.items[j] = retain(&indexed->metadata, import->names.items[j]);
    }
    for (size_t i = 0; i < file->reexports.len; i++) {
        HaskellReexport *entry = &file->reexports.items[i];
        entry->qualifier = retain(&indexed->metadata, entry->qualifier);
        entry->name = retain(&indexed->metadata, entry->name);
    }
    *declarations = file->table.declarations.len;
    haskell_code_tokens_free(&code);
    haskell_tokens_free(&tokens);
    return indexed;
}

static void index_release(void *payload) {
    IndexedFile *indexed = payload;
    haskell_file_decls_free(&indexed->file);
    arena_free(&indexed->metadata);
    free(indexed);
}

HaskellLspCore *haskell_core_new(void) {
    HaskellLspCore *core = xcalloc(1, sizeof(*core));
    core->stdlib = haskell_std_index();
    haskell_workspace_init(&core->workspace, index_extract, index_release);
    return core;
}

void haskell_core_free(HaskellLspCore *core) {
    if (!core) return;
    haskell_workspace_free(&core->workspace);
    haskell_std_index_free(&core->stdlib);
    free(core);
}

void haskell_core_set_workspace(HaskellLspCore *core, StrView extra, const StrView *roots, size_t count) {
    haskell_workspace_reset(&core->workspace, extra, roots, count);
}

void haskell_core_index_file(HaskellLspCore *core, StrView path) { haskell_workspace_update(&core->workspace, path); }
size_t haskell_core_index_size(const HaskellLspCore *core) { return core->workspace.declarations; }

HaskellCoreDocument *haskell_core_analyze(const StrView *lines, size_t count, StrView path) {
    HaskellCoreDocument *doc = xcalloc(1, sizeof(*doc));
    if (path.len) {
        doc->path = haskell_workspace_path(path);
        doc->real = haskell_workspace_real_path(str_view(&doc->path));
    }
    size_t total = count;
    for (size_t i = 0; i < count; i++) total += lines[i].len;
    str_reserve(&doc->text, total);
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&doc->text, '\n');
        str_append(&doc->text, lines[i]);
    }
    // Store the supplied line boundaries even when a caller passes embedded newlines.
    size_t offset = 0;
    for (size_t i = 0; i < count; i++) {
        array_push(&doc->lines, sv_sub(str_view(&doc->text), offset, lines[i].len));
        offset += lines[i].len + 1;
    }
    if (!count) array_push(&doc->lines, SV_LIT(""));
    StrView text = str_view(&doc->text);
    doc->syntax = haskell_syntax_parse(text);
    doc->code = haskell_code_tokens(&doc->syntax.tokens);
    doc->file = haskell_extract_file(text, (HaskellExtractInput){&doc->syntax.tokens, &doc->code}, true);
    doc->file.path = str_view(&doc->path);
    return doc;
}

void haskell_core_document_free(HaskellCoreDocument *doc) {
    if (!doc) return;
    haskell_file_decls_free(&doc->file);
    haskell_code_tokens_free(&doc->code);
    haskell_syntax_free(&doc->syntax);
    array_free(&doc->lines);
    str_free(&doc->text);
    str_free(&doc->path);
    str_free(&doc->real);
    free(doc);
}

typedef ARRAY(const HaskellFileDecls *) QueryFiles;

static void add_indexed(const void *payload, void *context) {
    const IndexedFile *indexed = payload;
    QueryFiles *files = context;
    array_push(files, &indexed->file);
}

static QueryFiles query_files(const HaskellLspCore *core, const HaskellCoreDocument *doc) {
    QueryFiles files = {0};
    if (doc) array_push(&files, &doc->file);
    haskell_workspace_visit(&core->workspace, doc ? str_view(&doc->real) : (StrView){0}, add_indexed, &files);
    return files;
}

static HaskellLookup query(const HaskellLspCore *core, const QueryFiles *files) {
    return (HaskellLookup){files->items, files->len, &core->stdlib};
}

static HaskellExtractInput input(const HaskellCoreDocument *doc) {
    return (HaskellExtractInput){&doc->syntax.tokens, &doc->code};
}

static int name_at(const HaskellCoreDocument *doc, int line, int col) {
    int index = haskell_token_at(&doc->syntax.tokens, line, col);
    if (index < 0) return -1;
    HaskellTokenKind kind = doc->syntax.tokens.items[index].kind;
    return kind == HS_TOK_VAR_ID || kind == HS_TOK_CON_ID || kind == HS_TOK_VAR_SYM || kind == HS_TOK_CON_SYM ? index : -1;
}

Str haskell_core_doc_for(const HaskellLspCore *core, const HaskellCoreDocument *doc, StrView name) {
    QueryFiles files = query_files(core, doc);
    Str out = haskell_doc_for(query(core, &files), doc != NULL, name);
    array_free(&files);
    return out;
}

HaskellOutline haskell_core_outline(const HaskellCoreDocument *doc) {
    return haskell_outline(&doc->file.table, doc->file.module.len != 0);
}

HaskellSyntaxDiags haskell_core_diagnostics(const HaskellCoreDocument *doc) {
    return haskell_syntax_diagnostics(&doc->syntax, doc->lines.items, doc->lines.len);
}

HaskellSymbols haskell_core_symbols(const HaskellCoreDocument *doc) {
    return haskell_symbols(&doc->file.table, doc->lines.items, doc->lines.len);
}

HaskellSyntaxFolds haskell_core_folds(const HaskellCoreDocument *doc) {
    size_t count = doc->file.imports.len;
    int first = count ? doc->file.imports.items[0].line : -1;
    int last = count ? doc->file.imports.items[count - 1].line : -1;
    return haskell_syntax_folds(&doc->syntax, first, last);
}

HaskellCoreHover haskell_core_hover(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col) {
    HaskellCoreHover out = {0};
    int token = name_at(doc, line, col);
    if (token < 0) return out;
    QueryFiles files = query_files(core, doc);
    HaskellNameRange range;
    int end_line;
    out.text = haskell_hover_markdown(query(core, &files), &doc->syntax.tokens, (size_t)token, line, col, &range, &end_line);
    out.range = (HaskellSymbolRange){range.line, range.col, end_line, range.end_col};
    array_free(&files);
    return out;
}

HaskellCompletions haskell_core_complete(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line >= doc->lines.len) return (HaskellCompletions){0};
    QueryFiles files = query_files(core, doc);
    HaskellCompletions out = haskell_complete(query(core, &files), &doc->syntax.tokens, doc->lines.items[line], line, col);
    array_free(&files);
    return out;
}

HaskellSignatureHelp haskell_core_signature(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line >= doc->lines.len) return (HaskellSignatureHelp){0};
    QueryFiles files = query_files(core, doc);
    HaskellSignatureHelp out = haskell_signature_at(query(core, &files), input(doc), line, col);
    array_free(&files);
    return out;
}

HaskellDefinitions haskell_core_definitions(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col) {
    int token = name_at(doc, line, col);
    if (token < 0) return (HaskellDefinitions){0};
    QueryFiles files = query_files(core, doc);
    HaskellDefinitions out = haskell_definitions(query(core, &files), &doc->syntax.tokens, (size_t)token, line, col);
    array_free(&files);
    return out;
}

HaskellReferences haskell_core_references(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col) {
    int token = name_at(doc, line, col);
    if (token < 0) return (HaskellReferences){0};
    QueryFiles files = query_files(core, doc);
    HaskellReferences out = haskell_references(query(core, &files), input(doc), (size_t)token);
    array_free(&files);
    return out;
}

HaskellRenameSite haskell_core_rename_site(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col) {
    int token = name_at(doc, line, col);
    if (token < 0) return (HaskellRenameSite){0};
    QueryFiles files = query_files(core, doc);
    HaskellRenameSite out = haskell_rename_site(query(core, &files), &doc->syntax.tokens, (size_t)token);
    array_free(&files);
    return out;
}

HaskellReferences haskell_core_rename(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col,
                                     StrView name, Str *error) {
    HaskellReferences out = {0};
    str_clear(error);
    int token = name_at(doc, line, col);
    QueryFiles files = query_files(core, doc);
    HaskellLookup lookup = query(core, &files);
    HaskellRenameSite site = token < 0 ? (HaskellRenameSite){0} : haskell_rename_site(lookup, &doc->syntax.tokens, (size_t)token);
    if (!site.name.len) {
        str_append_cstr(error, "nothing to rename here (declared outside this file?)");
    } else if (!haskell_rename_valid(site.name, name)) {
        str_append_cstr(error, isupper((unsigned char)site.name.ptr[0]) ?
                       "not a Haskell constructor/type name: " : "not a Haskell variable name: ");
        str_append(error, name);
    } else {
        out = haskell_references(lookup, input(doc), (size_t)token);
    }
    array_free(&files);
    return out;
}

Str haskell_core_format_diagnostic(StrView path, int line, int col, int severity, StrView code, StrView message) {
    const char *kind = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    Str out = str_from(path);
    str_appendf(&out, ":%d:%d: %s: ", line + 1, col + 1, kind);
    str_append(&out, message);
    str_append_cstr(&out, " [");
    str_append(&out, code);
    str_push(&out, ']');
    return out;
}

bool haskell_core_diagnostic_fails(int severity) { return severity == 1 || severity == 2; }
