#ifndef MEP_D_LSP_H
#define MEP_D_LSP_H

// The analysis half of mep's own D language server (the wire half is
// d_lsp_server.c, the `mep-d-lsp` binary; the `d_ls` entry
// in builtin_lua.c's mep.lsp_servers spawns it). Everything here is a pure
// function of the document text, so the whole server is testable without a
// client (d_lsp_test.c). Positions are 0-based lines and 0-based byte
// columns (`positionEncoding: "utf-8"`).
//
// Every list and value returned below is
// owned by the caller: release it with its d_lsp_*_free function.

#include "base/array.h"
#include "base/str.h"

typedef struct DLspDocument DLspDocument;

typedef struct DLspRange {
    int line, col, end_line, end_col;
} DLspRange;

/** @brief Parses and analyses a document (copying `lines`); every query below runs on the result. */
DLspDocument *d_lsp_analyze(const StrView *lines, size_t count);
void d_lsp_document_free(DLspDocument *doc);

// --- Diagnostics ------------------------------------------------------------------

typedef enum DLspSeverity {
    D_LSP_SEVERITY_ERROR = 1,
    D_LSP_SEVERITY_WARNING = 2,
    D_LSP_SEVERITY_INFORMATION = 3,
    D_LSP_SEVERITY_HINT = 4,
} DLspSeverity;

typedef struct DLspDiagnostic {
    DLspRange range;
    DLspSeverity severity;
    Str code;  // stable id: syntax-error, ...
    Str message;
    bool unnecessary;  // LSP DiagnosticTag.Unnecessary
    bool deprecated;   // LSP DiagnosticTag.Deprecated
} DLspDiagnostic;

typedef ARRAY(DLspDiagnostic) DLspDiagnosticList;

DLspDiagnosticList d_lsp_diagnostics(const DLspDocument *doc);
void d_lsp_diagnostics_free(DLspDiagnosticList *list);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
Str d_lsp_format_diagnostic(StrView path, const DLspDiagnostic *d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool d_lsp_diagnostic_fails(const DLspDiagnostic *d);

// --- Completion / hover / signature help -------------------------------------------

typedef enum DLspKind {
    D_LSP_KIND_TEXT = 1,
    D_LSP_KIND_METHOD = 2,
    D_LSP_KIND_FUNCTION = 3,
    D_LSP_KIND_FIELD = 5,
    D_LSP_KIND_VARIABLE = 6,
    D_LSP_KIND_CLASS = 7,
    D_LSP_KIND_MODULE = 9,
    D_LSP_KIND_PROPERTY = 10,
    D_LSP_KIND_VALUE = 12,
    D_LSP_KIND_KEYWORD = 14,
    D_LSP_KIND_SNIPPET = 15,
    D_LSP_KIND_CONSTRUCTOR = 4,
    D_LSP_KIND_INTERFACE = 8,
    D_LSP_KIND_ENUM = 13,
    D_LSP_KIND_ENUM_MEMBER = 20,
    D_LSP_KIND_CONSTANT = 21,
    D_LSP_KIND_STRUCT = 22,
    D_LSP_KIND_TYPE_PARAMETER = 25,
} DLspKind;

typedef struct DLspCompletionItem {
    Str label;
    Str insert_text;
    DLspKind kind;
    Str detail;
    Str documentation;
    int replace_start, replace_end;  // byte columns on the request's line
} DLspCompletionItem;

typedef ARRAY(DLspCompletionItem) DLspCompletionItemList;

DLspCompletionItemList d_lsp_completions(const DLspDocument *doc, int line, int col);
void d_lsp_completions_free(DLspCompletionItemList *list);

typedef struct DLspHoverInfo {
    bool found;
    Str text;  // markdown
    DLspRange range;
} DLspHoverInfo;

DLspHoverInfo d_lsp_hover(const DLspDocument *doc, int line, int col);
void d_lsp_hover_free(DLspHoverInfo *value);

typedef struct DLspSignatureHelp {
    bool found;
    Str label;
    StrList params;  // substrings of label
    Str documentation;
    int active_param;
} DLspSignatureHelp;

DLspSignatureHelp d_lsp_signature_at(const DLspDocument *doc, int line, int col);
void d_lsp_signature_free(DLspSignatureHelp *value);

// --- Navigation -------------------------------------------------------------------------

typedef struct DLspLocation {
    DLspRange range;
} DLspLocation;

typedef ARRAY(DLspLocation) DLspLocationList;

DLspLocationList d_lsp_definition(const DLspDocument *doc, int line, int col);
void d_lsp_definition_free(DLspLocationList *list);

typedef struct DLspReference {
    DLspRange range;
    bool is_definition;
} DLspReference;

typedef ARRAY(DLspReference) DLspReferenceList;

DLspReferenceList d_lsp_references(const DLspDocument *doc, int line, int col);
void d_lsp_references_free(DLspReferenceList *list);

typedef struct DLspTextEdit {
    DLspRange range;
    Str new_text;
} DLspTextEdit;

typedef ARRAY(DLspTextEdit) DLspTextEditList;

void d_lsp_edits_free(DLspTextEditList *list);

typedef struct DLspRenameTarget {
    bool found;
    DLspRange range;
    Str placeholder;
} DLspRenameTarget;

DLspRenameTarget d_lsp_prepare_rename(const DLspDocument *doc, int line, int col);
void d_lsp_rename_target_free(DLspRenameTarget *value);
/** @brief The rename's edits; on failure none, and `*error` says why. */
DLspTextEditList d_lsp_rename(const DLspDocument *doc, int line, int col, StrView new_name,
                                    Str *error);

// --- Outline / folding --------------------------------------------------------------------

typedef enum DLspSymbolKind {
    D_LSP_SYMBOL_KIND_FILE = 1,
    D_LSP_SYMBOL_KIND_MODULE = 2,
    D_LSP_SYMBOL_KIND_NAMESPACE = 3,
    D_LSP_SYMBOL_KIND_CLASS = 5,
    D_LSP_SYMBOL_KIND_METHOD = 6,
    D_LSP_SYMBOL_KIND_PROPERTY = 7,
    D_LSP_SYMBOL_KIND_FIELD = 8,
    D_LSP_SYMBOL_KIND_CONSTRUCTOR = 9,
    D_LSP_SYMBOL_KIND_ENUM = 10,
    D_LSP_SYMBOL_KIND_INTERFACE = 11,
    D_LSP_SYMBOL_KIND_FUNCTION = 12,
    D_LSP_SYMBOL_KIND_VARIABLE = 13,
    D_LSP_SYMBOL_KIND_CONSTANT = 14,
    D_LSP_SYMBOL_KIND_STRING = 15,
    D_LSP_SYMBOL_KIND_NUMBER = 16,
    D_LSP_SYMBOL_KIND_BOOLEAN = 17,
    D_LSP_SYMBOL_KIND_ARRAY = 18,
    D_LSP_SYMBOL_KIND_OBJECT = 19,
    D_LSP_SYMBOL_KIND_KEY = 20,
    D_LSP_SYMBOL_KIND_NULL = 21,
    D_LSP_SYMBOL_KIND_ENUM_MEMBER = 22,
    D_LSP_SYMBOL_KIND_STRUCT = 23,
    D_LSP_SYMBOL_KIND_TYPE_PARAMETER = 26,
} DLspSymbolKind;

typedef struct DLspSymbol {
    Str name;
    Str detail;
    DLspSymbolKind kind;
    DLspRange range;
    DLspRange sel_range;
    int parent;  // index of the enclosing symbol, or -1
} DLspSymbol;

typedef ARRAY(DLspSymbol) DLspSymbolList;

DLspSymbolList d_lsp_symbols(const DLspDocument *doc);
void d_lsp_symbols_free(DLspSymbolList *list);

typedef struct DLspFold {
    int start_line, end_line;
    Str kind;  // "", "comment" or "imports"
} DLspFold;

typedef ARRAY(DLspFold) DLspFoldList;

DLspFoldList d_lsp_folds(const DLspDocument *doc);
void d_lsp_folds_free(DLspFoldList *list);

// --- Formatting ------------------------------------------------------------------------------

/** @brief The formatter as edits; none when already formatted, and on failure none plus `*error`. */
DLspTextEditList d_lsp_format(const StrView *lines, size_t count, int width, Str *error);

#endif  // MEP_D_LSP_H
