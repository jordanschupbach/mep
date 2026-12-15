#include "fish_lsp_server.h"

#include <stdio.h>

#include "base/fs.h"
#include "fish_lsp_document.h"
#include "rpc_stdio.h"

FishServerLines fish_server_split_lines(StrView text) {
    FishServerLines lines = ARRAY_INIT;
    StrView rest = text, line;
    while (sv_split_next(&rest, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        array_push(&lines, line);
    }
    return lines;
}

static Str read_stdin(void) {
    Str text = STR_INIT;
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof chunk, stdin)) != 0) str_append_n(&text, chunk, count);
    return text;
}

static int lint_files(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < count || (i == 0 && count == 0); i++) {
        const char *path = count ? paths[i] : "-";
        Str text = STR_INIT;
        if (strcmp(path, "-") == 0) text = read_stdin();
        else if (!fs_read_file(path, &text)) {
            fprintf(stderr, "mep-fish-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }

        FishServerLines lines = fish_server_split_lines(str_view(&text));
        FishLspDocument *doc = fish_lsp_analyze(lines.items, lines.len);
        size_t diag_count;
        const FishLspNativeDiagnostic *diagnostics = fish_lsp_document_diagnostics(doc, &diag_count);
        for (size_t j = 0; j < diag_count; j++) {
            const FishLspNativeDiagnostic *d = &diagnostics[j];
            Str message = fish_lsp_render_diagnostic(sv_from_cstr(path), d->range.line, d->range.col,
                                                   d->severity, str_view(&d->message), d->code);
            puts(str_cstr(&message));
            str_free(&message);
            if (fish_lsp_diagnostic_fails(d->severity)) failed = true;
        }
        fish_lsp_document_free(doc);
        array_free(&lines);
        str_free(&text);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

static void check_files(int count, char **paths) {
    for (int i = 0; i < count; i++) {
        Str text = STR_INIT;
        if (!fs_read_file(paths[i], &text)) {
            puts("unreadable");
            continue;
        }
        Str message = fish_lsp_fish_check(str_view(&text), sv_from_cstr(paths[i]));
        if (message.len) {
            char *newline = strchr(message.ptr, '\n');
            if (newline) *newline = '\0';
            puts(str_cstr(&message));
        } else {
            puts("ok");
        }
        str_free(&message);
        str_free(&text);
    }
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *first = argv[1];
        if (strcmp(first, "--lint") == 0) return lint_files(argc - 2, argv + 2);
        if (strcmp(first, "--fish-check") == 0) {
            check_files(argc - 2, argv + 2);
            return 0;
        }
        if (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0) {
            fputs("usage: mep-fish-lsp                        run the language server on stdio\n"
                  "       mep-fish-lsp --lint FILE...         print diagnostics (FILE '-' reads stdin)\n"
                  "       mep-fish-lsp --fish-check FILE...   fish --no-execute's first error, or ok\n", stdout);
            return 0;
        }
        if (strcmp(first, "--stdio") != 0) {
            fprintf(stderr, "mep-fish-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    return fish_lsp_run_server();
}
