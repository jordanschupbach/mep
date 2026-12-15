#include <stdio.h>
#include <string.h>

#include "zig_lsp_entry.h"
#include "rpc_stdio.h"

static void read_text(FILE *file, Str *text) {
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), file)) != 0)
        str_append_n(text, chunk, count);
}

static int lint(int count, char *const *paths) {
    bool unreadable = false;
    for (int i = 0; i < (count ? count : 1); i++) {
        const char *path = count ? paths[i] : "-";
        FILE *file = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
        if (!file) {
            fprintf(stderr, "mep-zig-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }
        Str text = {0};
        read_text(file, &text);
        if (file != stdin) fclose(file);
        // The Zig LSP analysis currently reports no lint diagnostics.
        str_free(&text);
    }
    return unreadable ? 2 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *option = argv[1];
        if (strcmp(option, "--lint") == 0) return lint(argc - 2, argv + 2);
        if (strcmp(option, "--help") == 0 || strcmp(option, "-h") == 0) {
            printf("usage: mep-zig-lsp                  run the language server on stdio\n"
                   "       mep-zig-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n");
            return 0;
        }
        if (strcmp(option, "--stdio") != 0) {
            fprintf(stderr, "mep-zig-lsp: unknown argument %s (try --help)\n", option);
            return 2;
        }
    }
    return zig_lsp_run_server();
}
