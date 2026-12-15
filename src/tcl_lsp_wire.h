#ifndef MEP_TCL_LSP_WIRE_H
#define MEP_TCL_LSP_WIRE_H

#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TclLspMethod {
    TCL_LSP_UNKNOWN,
    TCL_LSP_IGNORE,
    TCL_LSP_INITIALIZE,
    TCL_LSP_SHUTDOWN,
    TCL_LSP_EXIT,
    TCL_LSP_OPEN,
    TCL_LSP_CHANGE,
    TCL_LSP_CLOSE,
    TCL_LSP_COMPLETION,
    TCL_LSP_HOVER,
    TCL_LSP_SYMBOLS,
    TCL_LSP_FOLDS,
    TCL_LSP_DEFINITION,
    TCL_LSP_REFERENCES,
    TCL_LSP_HIGHLIGHTS,
    TCL_LSP_SIGNATURE,
    TCL_LSP_PREPARE_RENAME,
    TCL_LSP_RENAME,
    TCL_LSP_FORMAT,
    TCL_LSP_RESOLVE,
} TclLspMethod;

TclLspMethod tcl_lsp_method(StrView method);

typedef struct TclLspWireDocument TclLspWireDocument;

void tcl_lsp_wire_initialize(const JsonValue *params);
void tcl_lsp_wire_set_paths(const StrList *paths);
void tcl_lsp_wire_uri_path(StrView uri, Str *out);
TclLspWireDocument *tcl_lsp_wire_document_new(StrView uri, StrView source);
void tcl_lsp_wire_split_lines(StrView source, StrList *lines);
void tcl_lsp_wire_document_free(TclLspWireDocument *doc);
JsonValue tcl_lsp_wire_diagnostics(const TclLspWireDocument *doc);
typedef struct {
    StrView uri, new_name;
    int line, col;
    bool include_declaration;
} TclWireQuery;

JsonValue tcl_lsp_wire_query(const TclLspWireDocument *doc, TclLspMethod kind,
                            TclWireQuery params, Str *error);

typedef struct {
    int line, col, end_line, end_col;
} TclWireRange;

typedef struct {
    TclWireRange range, selection;
    StrView name, detail;
    int kind, parent;
} TclWireSymbol;

void tcl_wire_diagnostic(JsonValue *array, TclWireRange range, int severity, StrView code,
                         StrView message, bool unnecessary, bool deprecated);
void tcl_wire_completion(JsonValue *array, int line, int start, int end, StrView label,
                         int kind, StrView insert, StrView detail, StrView documentation);
JsonValue tcl_wire_completion_list(JsonValue items);
JsonValue tcl_wire_hover(TclWireRange range, StrView text);
JsonValue tcl_wire_symbols(const TclWireSymbol *symbols, size_t count);
void tcl_wire_fold(JsonValue *array, int start, int end, StrView kind);
void tcl_wire_location(JsonValue *array, StrView uri, TclWireRange range);
void tcl_wire_highlight(JsonValue *array, TclWireRange range, bool definition);
JsonValue tcl_wire_rename_target(TclWireRange range, StrView placeholder);
void tcl_wire_edit(JsonValue *array, TclWireRange range, StrView text);
JsonValue tcl_wire_rename(StrView uri, JsonValue edits);
JsonValue tcl_wire_signature(StrView label, StrView documentation, const StrView *params,
                             size_t count, int active);

void tcl_lsp_wire_files(const StrList *dirs, StrList *files);
bool tcl_lsp_wire_proc_doc(StrView name, StrView method, const StrList *files, Str *out);
bool tcl_lsp_wire_class_doc(StrView name, const StrList *files, Str *out);
void tcl_lsp_wire_builtin_doc(StrView name, Str *out);
void tcl_lsp_wire_parse_report(StrView source, Str *out);
size_t tcl_lsp_wire_line_count(const TclLspWireDocument *doc);
int tcl_lsp_wire_line_size(const TclLspWireDocument *doc, size_t line);
void tcl_lsp_wire_exercise(const TclLspWireDocument *doc, int line, int col);
bool tcl_lsp_wire_lint(const TclLspWireDocument *doc, StrView path, Str *out);

void tcl_wire_proc_doc(Str *out, bool method, StrView name, StrView params, StrView doc,
                       StrView path, int line);
void tcl_wire_class_doc(Str *out, StrView name, const StrList *supers, const StrList *methods,
                        StrView doc, StrView path, int line);

int tcl_lsp_cli_lint(int count, char **paths);
int tcl_lsp_cli_doc(int count, char **args);
int tcl_lsp_cli_exercise(int count, char **paths);
int tcl_lsp_cli_parse_report(const char *path);

#ifdef __cplusplus
}
#endif

#endif
