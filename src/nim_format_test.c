// Drive the formatter directly or print formatted files for tools/format_compare.py.
#include "nim_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"

static void read_stdin(Str *source) {
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), stdin)) != 0) str_append_n(source, chunk, count);
}

static int format_files(int argc, char **argv) {
    NimFormatOptions options = nim_format_defaults();
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char *arg = argv[i];
        if ((strcmp(arg, "-w") == 0 || strcmp(arg, "--width") == 0) && i + 1 < argc) {
            options.width = atoi(argv[++i]);
            continue;
        }
        if (strcmp(arg, "--indent") == 0 && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        Str source = STR_INIT;
        if (strcmp(arg, "-") == 0) {
            read_stdin(&source);
        } else {
            (void)fs_read_file(arg, &source);
        }
        const NimFormatResult result = nim_format(str_view(&source), options);
        if (result.ok) {
            if (result.text.len != 0) fwrite(result.text.ptr, 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: ", arg, result.error_line);
            if (result.error.len != 0) fwrite(result.error.ptr, 1, result.error.len, stderr);
            fputc('\n', stderr);
            status = 1;
        }
        str_free(&source);
    }
    return status;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);

    const NimFormatOptions options = nim_format_defaults();
    const NimFormatResult once = nim_format(SV_LIT("x\n"), options);
    const NimFormatResult twice = nim_format(once.text, options);
    if (!once.ok || !twice.ok || !sv_eq(once.text, twice.text)) {
        fputs("nim_format_test: formatting is not idempotent\n", stderr);
        return 1;
    }
    puts("nim_format_test: 1 checks passed");
    return 0;
}
