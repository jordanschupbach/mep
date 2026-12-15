#include "pascal_lsp_query.h"

static PascalResolveContext context(const PascalLspDocument *doc, PascalWorkspaceFiles files) {
    return (PascalResolveContext){
        .files = {files.items, files.len},
        .document = &doc->file->view,
        .tokens = &doc->lex.tokens,
        .code = &doc->code,
        .locals = &doc->file->extracted.locals,
        .frames = &doc->file->extracted.frames,
    };
}

Str pascal_lsp_documentation(const PascalWorkspace *workspace, const PascalLspDocument *doc, StrView name) {
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    Str result = pascal_resolve_documentation((PascalResolveFiles){files.items, files.len},
                                              doc ? &doc->file->view : NULL,
                                              doc ? &doc->file->extracted.locals : NULL, name);
    array_free(&files);
    return result;
}

PascalNativeCompletions pascal_lsp_completions(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                               int line, int col, PascalCompletionCursor *cursor) {
    int receiver;
    pascal_lsp_document_completion_cursor(doc, line, col, cursor, &receiver);
    if (cursor->suppressed) return (PascalNativeCompletions){0};
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    PascalNativeCompletions result = pascal_resolve_completions(&ctx, *cursor, receiver);
    array_free(&files);
    return result;
}

void pascal_lsp_hover(const PascalWorkspace *workspace, const PascalLspDocument *doc, int line, int col,
                      PascalNativeHover *hover) {
    const int position = pascal_lsp_name_at(doc, line, col);
    if (position < 0) {
        *hover = (PascalNativeHover){0};
        return;
    }
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    pascal_resolve_hover(&ctx, position, hover);
    array_free(&files);
}

PascalNativeSignature pascal_lsp_signature(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                            int line, int col) {
    if (line < 0 || (size_t)line >= doc->line_count) return (PascalNativeSignature){0};
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    PascalNativeSignature result = pascal_resolve_signature(&ctx, pascal_lsp_call_site(&doc->lex.tokens, &doc->code,
                                                                                      line, col));
    array_free(&files);
    return result;
}

PascalNavigationLocations pascal_lsp_definition(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                                  int line, int col) {
    const int position = pascal_lsp_name_at(doc, line, col);
    if (position < 0) return (PascalNavigationLocations){0};
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    PascalNavigationLocations result = pascal_resolve_definition(&ctx, position);
    array_free(&files);
    return result;
}

PascalNavigationReferences pascal_lsp_references(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                                   int line, int col) {
    const int position = pascal_lsp_name_at(doc, line, col);
    if (position < 0) return (PascalNavigationReferences){0};
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    PascalNavigationReferences result = pascal_resolve_references(&ctx, position);
    array_free(&files);
    return result;
}

void pascal_lsp_prepare_rename(const PascalWorkspace *workspace, const PascalLspDocument *doc, int line, int col,
                                PascalRenameTarget *target) {
    *target = (PascalRenameTarget){0};
    const int position = pascal_lsp_name_at(doc, line, col);
    if (position < 0) return;
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    target->found = pascal_resolve_prepare_rename(&ctx, position, &target->range, &target->placeholder);
    array_free(&files);
}

PascalFormatEdits pascal_lsp_rename(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                    int line, int col, StrView name, Str *error) {
    PascalFormatEdits out = {0};
    str_clear(error);
    if (!pascal_lsp_valid_rename(name)) {
        str_append_cstr(error, "not a Pascal identifier: ");
        str_append(error, name);
        return out;
    }
    const int position = pascal_lsp_name_at(doc, line, col);
    PascalWorkspaceFiles files = pascal_workspace_query_files(workspace, doc);
    const PascalResolveContext ctx = context(doc, files);
    PascalLspRange range;
    StrView placeholder;
    if (position < 0 || !pascal_resolve_prepare_rename(&ctx, position, &range, &placeholder)) {
        str_append_cstr(error, "nothing to rename here (declared outside this file?)");
    } else {
        PascalNavigationReferences refs = pascal_resolve_references(&ctx, position);
        array_reserve(&out, refs.len);
        for (size_t i = 0; i < refs.len; ++i) {
            const PascalFormatEdit edit = {.range = refs.items[i].range, .text = str_from(name)};
            array_push(&out, edit);
        }
        array_free(&refs);
    }
    array_free(&files);
    return out;
}

StrView pascal_lsp_location_path(const PascalLspDocument *doc, const PascalNavigationLocation *location) {
    const PascalLspFile *file = (const PascalLspFile *)location->file;
    return file == doc->file ? SV_LIT("") : str_view(&file->path);
}

Str pascal_lsp_format_diagnostic(StrView path, const PascalLspRange *range, PascalDiagnosticSeverity severity,
                                  StrView message, StrView code) {
    const char *word = severity == PASCAL_DIAGNOSTIC_ERROR ? "error"
                     : severity == PASCAL_DIAGNOSTIC_WARNING ? "warning"
                     : severity == PASCAL_DIAGNOSTIC_INFORMATION ? "info" : "hint";
    Str result = str_from(path);
    str_appendf(&result, ":%d:%d: %s: ", range->line + 1, range->col + 1, word);
    str_append(&result, message);
    str_append_cstr(&result, " [");
    str_append(&result, code);
    str_push(&result, ']');
    return result;
}

bool pascal_lsp_diagnostic_fails(PascalDiagnosticSeverity severity) {
    return severity == PASCAL_DIAGNOSTIC_ERROR || severity == PASCAL_DIAGNOSTIC_WARNING;
}
