#include "fortran_lsp_server_bridge.h"
#include "fortran_lsp_vocab.h"
#include "rpc_stdio.h"

#include "base/fs.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int describe_intrinsic(StrView name) {
    Str lower = str_from(name);
    for (size_t i = 0; i < lower.len; ++i) lower.ptr[i] = (char)tolower((unsigned char)lower.ptr[i]);
    size_t count = 0;
    const FortranVocabEntry *all = FortranVocab(&count);
    const FortranVocabEntry *entry = FortranVocabFind(str_cstr(&lower), lower.len);
    if (!entry) {
        str_free(&lower);
        return 1;
    }
    static const char *const kinds[] = {"function", "subroutine", "constant", "type", "module", "keyword"};
    for (bool first = true; entry < all + count && sv_eq_cstr(str_view(&lower), entry->name); ++entry, first = false) {
        if (!first) putchar('\n');
        printf("%s\n\n", entry->signature[0] ? entry->signature : entry->name);
        fputs(entry->klass[0] ? entry->klass : kinds[entry->kind], stdout);
        if (entry->module[0]) printf(" from module %s", entry->module);
        if (entry->standard[0]) printf(" (%s)", entry->standard);
        if (entry->generic[0]) printf(", a specific name of %s", entry->generic);
        printf("\n%s\n", entry->summary);
    }
    str_free(&lower);
    return 0;
}

static bool read_lint_input(const char *path, Str *out) {
    if (strcmp(path, "-") != 0) return fs_read_file(path, out);
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), stdin)) != 0) str_append_n(out, chunk, count);
    return true;
}

static int lint(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < count || i == 0; ++i) {
        const char *path = count ? paths[i] : "-";
        Str text = STR_INIT;
        if (read_lint_input(path, &text)) {
            if (fortran_lsp_lint_text(str_view(&text), sv_from_cstr(path))) failed = true;
        } else {
            fprintf(stderr, "mep-fortran-lsp: cannot read %s\n", path);
            unreadable = true;
        }
        str_free(&text);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

static int syntax_check(int count, char **paths) {
    for (int i = 0; i < count; ++i) {
        Str text = STR_INIT;
        if (fs_read_file(paths[i], &text)) {
            Str message = fortran_lsp_check_text(str_view(&text), sv_from_cstr(paths[i]));
            puts(message.len ? str_cstr(&message) : "ok");
            str_free(&message);
        } else {
            puts("unreadable");
        }
        str_free(&text);
    }
    return 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc == 1 || strcmp(argv[1], "--stdio") == 0) return fortran_lsp_run_stdio();
    const char *option = argv[1];
    if (strcmp(option, "--lint") == 0) return lint(argc - 2, argv + 2);
    if (strcmp(option, "--gfortran-check") == 0) return syntax_check(argc - 2, argv + 2);
    if (strcmp(option, "--intrinsic") == 0) {
        if (argc == 3) return describe_intrinsic(sv_from_cstr(argv[2]));
        fputs("usage: mep-fortran-lsp --intrinsic NAME\n", stderr);
        return 2;
    }
    if (strcmp(option, "--help") == 0 || strcmp(option, "-h") == 0) {
        puts("usage: mep-fortran-lsp                        run the language server on stdio\n"
             "       mep-fortran-lsp --lint FILE...         print diagnostics (FILE '-' reads stdin)\n"
             "       mep-fortran-lsp --gfortran-check FILE...  the reader's first syntax error, or ok\n"
             "       mep-fortran-lsp --intrinsic NAME       documentation of an intrinsic or keyword");
        return 0;
    }
    fprintf(stderr, "mep-fortran-lsp: unknown argument %s (try --help)\n", option);
    return 2;
}
