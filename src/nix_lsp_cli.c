#include "nix_lsp_cli.h"

#include <stdio.h>
#include <string.h>

#include "nix_lsp_diagnostics.h"
#include "nix_lsp_document.h"

static bool read_input(const char *path, Str *out) {
    const bool from_stdin = strcmp(path, "-") == 0;
    FILE *input = from_stdin ? stdin : fopen(path, "rb");
    if (!input) {
        fprintf(stderr, "mep-nix-lsp: cannot read %s\n", path);
        return false;
    }
    char buffer[8192];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), input)) != 0) str_append_n(out, buffer, count);
    if (!from_stdin) fclose(input);
    return true;
}

static bool lint_input(StrView path, StrView source) {
    NixLspLines lines = nix_lsp_split_lines(source);
    NixLspAnalyzed *doc = nix_lsp_analyze(lines.items, lines.len, (NixParseOptions){path, false});
    array_free(&lines);
    NixDiagnostics diagnostics = nix_lsp_diagnostics(nix_lsp_document_text(doc), doc->parse, doc->index);
    bool failed = false;
    for (size_t i = 0; i < diagnostics.items.len; ++i) {
        const NixDiagnostic *diagnostic = &diagnostics.items.items[i];
        Str text = nix_lsp_format_diagnostic(path, diagnostic);
        puts(str_cstr(&text));
        str_free(&text);
        if (nix_lsp_diagnostic_fails(diagnostic->severity)) failed = true;
    }
    nix_lsp_diagnostics_free(&diagnostics);
    nix_lsp_document_free(doc);
    return failed;
}

static void check_input(StrView path, StrView source) {
    NixCheckResult check = nix_lsp_check(source, (NixParseOptions){path, false});
    if (check.parse_error) {
        for (size_t i = 0; i < check.message.len; ++i) {
            if (check.message.ptr[i] == '\n') check.message.ptr[i] = ' ';
        }
        printf("parse\t%d\t%s\n", check.offset, str_cstr(&check.message));
    } else if (check.undefined.len) {
        printf("undefined");
        for (size_t i = 0; i < check.undefined.len; ++i) {
            const NixCheckName *name = &check.undefined.items[i];
            printf("\t%d\t%s", name->offset, str_cstr(&name->name));
        }
        putchar('\n');
    } else {
        puts("ok");
    }
    nix_lsp_check_free(&check);
}

static int run_inputs(char **paths, int count, bool lint) {
    bool failed = false, unreadable = false;
    char *stdin_path[] = {"-"};
    if (count == 0) {
        paths = stdin_path;
        count = 1;
    }
    for (int i = 0; i < count; ++i) {
        const char *path = paths[i];
        Str source = STR_INIT;
        if (!read_input(path, &source)) {
            unreadable = true;
            if (!lint) puts("unreadable");
        } else if (lint) {
            if (lint_input(sv_from_cstr(path), str_view(&source))) failed = true;
        } else {
            check_input(sv_from_cstr(path), str_view(&source));
        }
        str_free(&source);
    }
    if (!lint) {
        fflush(stdout);
        return 0;
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

bool nix_lsp_cli(int argc, char **argv, int *status) {
    if (argc < 2 || strcmp(argv[1], "--stdio") == 0) return false;
    const char *option = argv[1];
    if (strcmp(option, "--lint") == 0 || strcmp(option, "--nix-check") == 0) {
        *status = run_inputs(argv + 2, argc - 2, strcmp(option, "--lint") == 0);
    } else if (strcmp(option, "--help") == 0 || strcmp(option, "-h") == 0) {
        printf("usage: mep-nix-lsp                        run the language server on stdio\n"
               "       mep-nix-lsp --lint FILE...         print diagnostics (FILE '-' reads stdin)\n"
               "       mep-nix-lsp --nix-check FILE...    what nix-instantiate --parse would report\n");
        *status = 0;
    } else {
        fprintf(stderr, "mep-nix-lsp: unknown argument %s (try --help)\n", option);
        *status = 2;
    }
    return true;
}
