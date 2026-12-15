// `mep-fortran-lsp`: the wire half of mep's own Fortran language server, and a
// command-line linter. Speaks LSP over stdio; every answer comes from
// native Fortran document queries.
//
//   mep-fortran-lsp                    the language server on stdio
//   mep-fortran-lsp --lint FILE...     diagnostics as path:line:col: severity: message [code];
//                                     exit 1 on any error or warning ('-' reads stdin)
//   mep-fortran-lsp --gfortran-check FILE...  the reader's first syntax error per file as
//                                     `LINE: message`, or "ok" -- the shape fortran_check.py
//                                     prints gfortran's in (tools/fortran_parse_check.py)
//   mep-fortran-lsp --intrinsic NAME   the vocabulary's entries for NAME (an intrinsic procedure,
//                                     an intrinsic module's entity, a keyword) as plain text;
//                                     exit 1 when it has none -- the Fortran UI console's
//                                     help for gfortran's intrinsics (language_ui_fortran.h)
//
// A file's source form comes from its name (.f/.for fixed, the rest free;
// upper-case suffixes run the preprocessor model), as gfortran decides it.
//
// A USE of a module from another file is resolved by fortran_lsp_workspace.h:
// the workspace's Fortran files (indexed on initialize) and open files, then
// MEP_FORTRAN_PATH, the -I directories of FFLAGS/FCFLAGS, and the file's own
// directory. Hover, completion, signature help and definition then reach
// into that module, with its FORD documentation.
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_framing.h, full text sync, `positionEncoding: "utf-8"`.
#include "fortran_lsp_server_bridge.h"

#include "fortran_lsp_diagnostics.h"
#include "fortran_lsp_wire_results.h"
#include "fortran_lsp_workspace.h"
#include "fortran_parse_tokens.h"

#include <stdio.h>

static void set_root(void *context, StrView uri) {
    Str path = fortran_lsp_path_of_uri(uri);
    fortran_index_set_root(context, str_view(&path));
    str_free(&path);
}

static void save(void *context, StrView uri) {
    Str path = fortran_lsp_path_of_uri(uri);
    fortran_index_refresh(context, str_view(&path));
    str_free(&path);
}

static void *analyze(void *context, StrView path, const StrList *lines) {
    FortranWorkspaceDocument *doc = fortran_workspace_analyze(context, lines, path);
    fortran_workspace_open(context, path, doc);
    return doc;
}

static bool stale(void *context, const void *analysis) {
    return fortran_index_stale(context, fortran_workspace_document(analysis));
}

static void release(void *analysis) { fortran_workspace_release(analysis); }

static void close_document(void *context, StrView path) { fortran_index_close(context, path); }

static JsonValue diagnostics(const void *analysis) {
    const FortranLspDocument *doc = fortran_workspace_document(analysis);
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < doc->diags.len; i++) {
        const FortranLintDiag *diag = &doc->diags.items[i].diag;
        FortranWireRange range = {diag->pos.line, diag->pos.col, diag->end.line, diag->end.col};
        fortran_wire_diagnostic(&result, range, diag->severity, diag->code, diag->message, diag->unnecessary, false);
    }
    return result;
}

static JsonValue request(FortranLspRequest kind, const FortranLspRequestParams *params, const void *analysis, Str *error) {
    const FortranLspDocument *doc = fortran_workspace_document(analysis);
    switch (kind) {
    case FORTRAN_LSP_COMPLETION: return fortran_wire_document_completion(doc, params->line, params->column);
    case FORTRAN_LSP_HOVER: return fortran_wire_document_hover(doc, params->line, params->column);
    case FORTRAN_LSP_SYMBOLS: return fortran_wire_document_symbols(doc);
    case FORTRAN_LSP_FOLDS: return fortran_wire_document_folds(doc);
    case FORTRAN_LSP_SIGNATURE: return fortran_wire_document_signature(doc, params->line, params->column);
    case FORTRAN_LSP_DEFINITION:
    case FORTRAN_LSP_REFERENCES:
    case FORTRAN_LSP_HIGHLIGHTS:
    case FORTRAN_LSP_PREPARE_RENAME:
    case FORTRAN_LSP_RENAME: return fortran_wire_navigation(kind, params, doc, error);
    case FORTRAN_LSP_FORMAT: return (JsonValue){0};
    }
    return (JsonValue){0};
}

int fortran_lsp_run_stdio(void) {
    static const FortranLspWireOps ops = {set_root, save, analyze, stale, release, close_document, diagnostics, request};
    FortranIndex *workspace = fortran_workspace_new();
    int result = fortran_lsp_wire_run(&ops, workspace);
    fortran_index_free(workspace);
    return result;
}

bool fortran_lsp_lint_text(StrView text, StrView filename) {
    Str decoded = fortran_decode_source(text);
    StrList lines = fortran_source_lines(str_view(&decoded));
    str_free(&decoded);
    StrView path = sv_eq(filename, SV_LIT("-")) ? SV_LIT("stdin.f90") : filename;
    FortranLspDocument *doc = fortran_lsp_analyze(&lines, path, NULL);
    strlist_free(&lines);
    bool failed = false;
    for (size_t i = 0; i < doc->diags.len; i++) {
        const FortranLintDiag *diag = &doc->diags.items[i].diag;
        Str rendered = fortran_diagnostic_format(filename, diag);
        puts(str_cstr(&rendered));
        str_free(&rendered);
        if (fortran_diagnostic_fails(diag->severity)) failed = true;
    }
    fortran_lsp_document_free(doc);
    return failed;
}

Str fortran_lsp_check_text(StrView text, StrView filename) {
    return fortran_diagnostic_check_source(text, filename);
}
