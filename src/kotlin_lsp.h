#ifndef MEP_KOTLIN_LSP_H
#define MEP_KOTLIN_LSP_H

// Analysis for mep-kotlin-lsp. Positions are zero-based UTF-8 byte columns.

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KtLspDocument KtLspDocument;

typedef struct KtLspRange {
    int line, col, end_line, end_col;
} KtLspRange;

typedef enum KtLspSeverity {
    KT_LSP_SEVERITY_ERROR = 1,
    KT_LSP_SEVERITY_WARNING = 2,
    KT_LSP_SEVERITY_INFORMATION = 3,
    KT_LSP_SEVERITY_HINT = 4,
} KtLspSeverity;

typedef struct KtLspDiagnostic {
    KtLspRange range;
    KtLspSeverity severity;
    Str code;  // stable id: syntax-error, ...
    Str message;
    bool unnecessary;  // LSP DiagnosticTag.Unnecessary
    bool deprecated;  // LSP DiagnosticTag.Deprecated
} KtLspDiagnostic;

typedef enum KtLspKind {
    KT_LSP_KIND_TEXT = 1,
    KT_LSP_KIND_METHOD = 2,
    KT_LSP_KIND_FUNCTION = 3,
    KT_LSP_KIND_FIELD = 5,
    KT_LSP_KIND_VARIABLE = 6,
    KT_LSP_KIND_CLASS = 7,
    KT_LSP_KIND_MODULE = 9,
    KT_LSP_KIND_PROPERTY = 10,
    KT_LSP_KIND_VALUE = 12,
    KT_LSP_KIND_KEYWORD = 14,
    KT_LSP_KIND_SNIPPET = 15,
    KT_LSP_KIND_CONSTANT = 21,
    KT_LSP_KIND_STRUCT = 22,
} KtLspKind;

typedef struct KtLspCompletionItem {
    Str label;
    Str insert_text;
    KtLspKind kind;
    Str detail;
    Str documentation;
    int replace_start, replace_end;  // byte columns on the request's line
} KtLspCompletionItem;

typedef struct KtLspHoverInfo {
    bool found;
    Str text;  // markdown
    KtLspRange range;
} KtLspHoverInfo;

typedef struct KtLspSignatureHelp {
    bool found;
    Str label;
    StrList params;  // substrings of label
    Str documentation;
    int active_param;
} KtLspSignatureHelp;

typedef struct KtLspLocation {
    KtLspRange range;
} KtLspLocation;

typedef struct KtLspReference {
    KtLspRange range;
    bool is_definition;
} KtLspReference;

typedef struct KtLspTextEdit {
    KtLspRange range;
    Str new_text;
} KtLspTextEdit;

typedef struct KtLspRenameTarget {
    bool found;
    KtLspRange range;
    Str placeholder;
} KtLspRenameTarget;

typedef enum KtLspSymbolKind {
    KT_LSP_SYMBOL_KIND_FILE = 1,
    KT_LSP_SYMBOL_KIND_MODULE = 2,
    KT_LSP_SYMBOL_KIND_NAMESPACE = 3,
    KT_LSP_SYMBOL_KIND_CLASS = 5,
    KT_LSP_SYMBOL_KIND_METHOD = 6,
    KT_LSP_SYMBOL_KIND_PROPERTY = 7,
    KT_LSP_SYMBOL_KIND_FIELD = 8,
    KT_LSP_SYMBOL_KIND_FUNCTION = 12,
    KT_LSP_SYMBOL_KIND_VARIABLE = 13,
    KT_LSP_SYMBOL_KIND_CONSTANT = 14,
    KT_LSP_SYMBOL_KIND_STRING = 15,
    KT_LSP_SYMBOL_KIND_NUMBER = 16,
    KT_LSP_SYMBOL_KIND_BOOLEAN = 17,
    KT_LSP_SYMBOL_KIND_ARRAY = 18,
    KT_LSP_SYMBOL_KIND_OBJECT = 19,
    KT_LSP_SYMBOL_KIND_KEY = 20,
    KT_LSP_SYMBOL_KIND_NULL = 21,
} KtLspSymbolKind;

typedef struct KtLspSymbol {
    Str name;
    Str detail;
    KtLspSymbolKind kind;
    KtLspRange range;
    KtLspRange sel_range;
    int parent;
} KtLspSymbol;

typedef struct KtLspFold {
    int start_line, end_line;
    Str kind;  // "" or "comment"
} KtLspFold;

typedef ARRAY(KtLspDiagnostic) KtLspDiagnosticList;
typedef ARRAY(KtLspCompletionItem) KtLspCompletionItemList;
typedef ARRAY(KtLspLocation) KtLspLocationList;
typedef ARRAY(KtLspReference) KtLspReferenceList;
typedef ARRAY(KtLspTextEdit) KtLspTextEditList;
typedef ARRAY(KtLspSymbol) KtLspSymbolList;
typedef ARRAY(KtLspFold) KtLspFoldList;

/** @brief Copies the input lines. Release the document with kt_lsp_document_free. */
KtLspDocument *kt_lsp_analyze(const StrView *lines, size_t count);
void kt_lsp_document_free(KtLspDocument *doc);

Str kt_lsp_format_diagnostic(StrView path, const KtLspDiagnostic *diagnostic);
bool kt_lsp_diagnostic_fails(const KtLspDiagnostic *diagnostic);
KtLspTextEditList kt_lsp_rename(const KtLspDocument *doc, int line, int col, StrView new_name, Str *error);
KtLspTextEditList kt_lsp_format(const StrView *lines, size_t count, int width, Str *error);

/** @brief Release each returned list or value with its corresponding free function. */
KtLspDiagnosticList kt_lsp_diagnostics(const KtLspDocument *doc);
KtLspCompletionItemList kt_lsp_completions(const KtLspDocument *doc, int line, int col);
KtLspLocationList kt_lsp_definition(const KtLspDocument *doc, int line, int col);
KtLspReferenceList kt_lsp_references(const KtLspDocument *doc, int line, int col);
KtLspSymbolList kt_lsp_symbols(const KtLspDocument *doc);
KtLspFoldList kt_lsp_folds(const KtLspDocument *doc);
KtLspHoverInfo kt_lsp_hover(const KtLspDocument *doc, int line, int col);
KtLspSignatureHelp kt_lsp_signature_at(const KtLspDocument *doc, int line, int col);
KtLspRenameTarget kt_lsp_prepare_rename(const KtLspDocument *doc, int line, int col);
void kt_lsp_diagnostics_free(KtLspDiagnosticList *list);
void kt_lsp_completions_free(KtLspCompletionItemList *list);
void kt_lsp_definition_free(KtLspLocationList *list);
void kt_lsp_references_free(KtLspReferenceList *list);
void kt_lsp_edits_free(KtLspTextEditList *list);
void kt_lsp_symbols_free(KtLspSymbolList *list);
void kt_lsp_folds_free(KtLspFoldList *list);
void kt_lsp_hover_free(KtLspHoverInfo *value);
void kt_lsp_signature_free(KtLspSignatureHelp *value);
void kt_lsp_rename_target_free(KtLspRenameTarget *value);

#ifdef __cplusplus
}
#endif  // __cplusplus

#endif  // MEP_KOTLIN_LSP_H
