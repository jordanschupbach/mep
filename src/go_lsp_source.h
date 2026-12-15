#ifndef MEP_GO_LSP_SOURCE_H
#define MEP_GO_LSP_SOURCE_H

#include "base/array.h"
#include "go_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspSourceLine {
    size_t offset, length;
} GoLspSourceLine;

typedef struct GoLspSource {
    Str text;
    GoLspSourceLine *lines;
    size_t count;
    GoParseResult parse;
} GoLspSource;

typedef struct GoLspSourceRange {
    int line, col, end_line, end_col;
} GoLspSourceRange;

typedef struct GoLspRef {
    GoAstPos pos;
    int len;
    int sym;  // -1 when unresolved in this file
    bool write, decl;
    GoAstIdent *ident;
    GoAstNode *selector_base;
    int scope;
} GoLspRef;

typedef ARRAY(GoLspRef) GoLspRefArray;

typedef struct GoLspImport {
    GoAstImportSpec *spec;
    Str path;
    Str name;      // explicit, the package's own name, or a guess
    bool certain;  // explicit or known standard-library name
    int sym;
} GoLspImport;

typedef ARRAY(GoLspImport) GoLspImports;

/** @brief Replaces out with lines joined by newlines, with no final newline added. */
void go_lsp_join_lines(const StrView *lines, size_t count, Str *out);
/** @brief Initializes an owned source and parse result from borrowed line text. */
void go_lsp_source_init(GoLspSource *source, const StrView *lines, size_t count);
void go_lsp_source_free(GoLspSource *source);
StrView go_lsp_source_line(const GoLspSource *source, size_t line);
GoAstPos go_lsp_source_pos(const GoLspSource *source, int line, int col);
StrView go_lsp_source_slice(const GoLspSource *source, GoAstPos from, GoAstPos to);
int go_lsp_source_physical_line(const GoLspSource *source, GoAstPos pos);
GoLspSourceRange go_lsp_source_range(const GoLspSource *source, GoAstPos from, GoAstPos to);
GoLspSourceRange go_lsp_syntax_range(const GoLspSource *source, const GoParseError *error);
void go_lsp_refs_free(GoLspRefArray *refs);
void go_lsp_ref_push(GoLspRefArray *refs, GoLspRef ref);
/** @brief Orders references by source position, preserving insertion order at ties. */
void go_lsp_refs_sort(GoLspRefArray *refs);
/** @brief Finds the last reference starting at or before pos if it still covers pos. */
const GoLspRef *go_lsp_ref_at(const GoLspRef *refs, size_t count, GoAstPos pos);

void go_lsp_imports_free(GoLspImports *imports);
/** @brief Records the import, or returns NULL if its path cannot be unquoted.
 * The returned entry is valid until the array grows or is freed.
 */
GoLspImport *go_lsp_import_push(GoLspImports *imports, GoAstImportSpec *spec);
/** @brief Whether the import introduces a qualified package name in file scope. */
bool go_lsp_import_binds(const GoLspImport *import);

/** @brief Checks filename suffixes and leading build directives against the vocabulary's host. */
bool go_lsp_builds_on_host(const GoAstFile *file, StrView path);

bool go_lsp_is_universe(StrView name);
/** @brief Returns the package name borrowed from the standard-library vocabulary. */
StrView go_lsp_std_package_name(StrView path);
void go_lsp_guess_import_name(StrView path, bool *certain, Str *out);

#ifdef __cplusplus
}
#endif
#endif
