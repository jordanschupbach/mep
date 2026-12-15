#include "gap_lsp_server_bridge.h"

#include "base/fs.h"
#include "gap_lsp_workspace.h"

#include <stdio.h>
#include <string.h>

typedef struct LintOutput {
    StrView path;
    bool failed;
} LintOutput;

static void print_diagnostic(void *data, GapNativeDiagnostic diagnostic) {
    LintOutput *output = data;
    Str rendered = gap_lsp_format_diagnostic(output->path, diagnostic);
    puts(str_cstr(&rendered));
    str_free(&rendered);
    if (gap_lsp_diagnostic_fails(diagnostic.severity)) output->failed = true;
}

static void read_stdin(Str *text) {
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, stdin)) != 0) str_append_n(text, chunk, n);
}

int gap_lsp_run_lint(int count, char **paths) {
    GapWorkspace *workspace = gap_workspace_new();
    bool failed = false, unreadable = false;
    for (int i = 0; i < count || (i == 0 && count == 0); i++) {
        const char *path = count ? paths[i] : "-";
        Str input = {0};
        if (strcmp(path, "-") == 0) {
            read_stdin(&input);
        } else if (!fs_read_file(path, &input)) {
            fprintf(stderr, "mep-gap-lsp: cannot read %s\n", path);
            unreadable = true;
            str_free(&input);
            continue;
        }
        Str text = gap_document_normalize_lines(str_view(&input));
        str_free(&input);
        LintOutput output = {.path = sv_from_cstr(path)};
        GapPackageContext *context = gap_workspace_context(workspace, output.path);
        GapDocumentOptions options = gap_package_options(context);
        GapLspDocument *doc = gap_document_analyze(str_view(&text), &options);
        str_free(&text);
        gap_document_diagnostics(doc, print_diagnostic, &output);
        failed = failed || output.failed;
        gap_document_free(doc);
        gap_package_context_free(context);
    }
    gap_workspace_free(workspace);
    return unreadable ? 2 : failed ? 1 : 0;
}
