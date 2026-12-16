#ifndef MEP_INDEXED_LSP_H
#define MEP_INDEXED_LSP_H

// Shared interface for the Ada, Dart, Scheme and Swift language servers. Each binary
// links one analyzer. A document owns its source and any workspace snapshots
// it references. Results borrow the document and the caller's request arena.
#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

typedef struct IndexedWorkspace IndexedWorkspace;
typedef struct IndexedDocument IndexedDocument;
typedef enum { INDEXED_ADA, INDEXED_DART, INDEXED_SCHEME, INDEXED_SWIFT } IndexedLanguage;
extern const IndexedLanguage indexed_language;
extern const char indexed_name[];

typedef struct {
    int line, col, end_line, end_col;
} IndexedRange;
typedef struct {
    StrView kind, name, qualified, signature, summary;
    int line, depth;
} IndexedOutlineRow;
typedef struct {
    IndexedRange range;
    int severity;
    StrView code, message;
    bool unnecessary, deprecated;
} IndexedDiagnostic;
typedef struct {
    StrView label, insert_text;
    int kind;
    StrView detail, documentation;
    int replace_start, replace_end;
} IndexedCompletion;
typedef struct {
    bool found;
    StrView text;
    IndexedRange range;
} IndexedHover;
typedef ARRAY(StrView) IndexedStrings;
typedef struct {
    bool found;
    StrView label;
    IndexedStrings params;
    StrView documentation;
    int active_param;
} IndexedSignature;
typedef struct {
    StrView path;
    IndexedRange range;
} IndexedLocation;
typedef struct {
    IndexedRange range;
    bool is_definition;
} IndexedReference;
typedef struct {
    IndexedRange range;
    StrView new_text;
} IndexedEdit;
typedef struct {
    bool found;
    IndexedRange range;
    StrView placeholder;
} IndexedRenameTarget;
typedef struct {
    StrView name, detail;
    int kind;
    IndexedRange range, selection;
    int parent;
} IndexedSymbol;
typedef struct {
    int start_line, end_line;
    StrView kind;
} IndexedFold;
typedef ARRAY(IndexedOutlineRow) IndexedOutline;
typedef ARRAY(IndexedDiagnostic) IndexedDiagnostics;
typedef ARRAY(IndexedCompletion) IndexedCompletions;
typedef ARRAY(IndexedLocation) IndexedLocations;
typedef ARRAY(IndexedReference) IndexedReferences;
typedef ARRAY(IndexedEdit) IndexedEdits;
typedef ARRAY(IndexedSymbol) IndexedSymbols;
typedef ARRAY(IndexedFold) IndexedFolds;

typedef struct {
    Arena *arena;
    const IndexedDocument *doc;
    int line, col;
} IndexedQuery;
IndexedWorkspace *indexed_workspace_new(void);
void indexed_workspace_free(IndexedWorkspace *ws);
void indexed_set_workspace(IndexedWorkspace *ws, const StrList *roots);
void indexed_index_file(IndexedWorkspace *ws, StrView path);
size_t indexed_index_size(const IndexedWorkspace *ws);
IndexedDocument *indexed_analyze(IndexedWorkspace *ws, StrView source, StrView path);
void indexed_document_free(IndexedDocument *doc);
Str indexed_doc_for(IndexedWorkspace *ws, StrView name, const IndexedDocument *doc);
IndexedOutline indexed_outline(IndexedQuery q);
IndexedDiagnostics indexed_diagnostics(IndexedQuery q);
IndexedDiagnostics indexed_lint(Arena *arena, StrView source, StrView path, bool *ran);
IndexedCompletions indexed_completions(IndexedQuery q);
IndexedHover indexed_hover(IndexedQuery q);
IndexedSignature indexed_signature(IndexedQuery q);
IndexedLocations indexed_definition(IndexedQuery q);
IndexedReferences indexed_references(IndexedQuery q);
IndexedRenameTarget indexed_prepare_rename(IndexedQuery q);
IndexedEdits indexed_rename(IndexedQuery q, StrView name, Str *error);
IndexedSymbols indexed_symbols(IndexedQuery q);
IndexedFolds indexed_folds(IndexedQuery q);

// Formatting is optional. Range formatting is advertised by Swift and Scheme.
typedef struct {
    bool (*available)(void);
    IndexedEdits (*edits)(Arena *arena, StrView source, StrView path, int indent, int first, int last, Str *error);
    Str (*text)(StrView source, StrView path, int indent, int *error_line, Str *error);
} IndexedFormatter;
extern const IndexedFormatter indexed_formatter;

#endif
