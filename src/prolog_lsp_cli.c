#include "prolog_lsp_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prolog_lsp_help.h"
#include "prolog_lsp_outline.h"
#include "prolog_lsp_swipl.h"
#include "prolog_lsp_document.h"

static bool read_stream(FILE *stream, Str *text) {
    char buffer[4096];
    size_t len;
    while ((len = fread(buffer, 1, sizeof(buffer), stream))) str_append_n(text, buffer, len);
    return !ferror(stream);
}

static bool read_file(const char *path, Str *text) {
    FILE *stream = fopen(path, "rb");
    if (!stream) return false;
    const bool ok = read_stream(stream, text);
    fclose(stream);
    return ok;
}

static bool read_input(const char *path, Str *text) {
    if (!strcmp(path, "-") ? read_stream(stdin, text) : read_file(path, text)) return true;
    fprintf(stderr, "mep-prolog-lsp: cannot read %s\n", path);
    return false;
}

static int documentation(int argc, char **argv) {
    const char *name = NULL, *dir = ".";
    ARRAY(const char *) files = ARRAY_INIT;
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) {
            ++i;
            array_push(&files, argv[i]);
        } else if (!name || !*name) name = argv[i];
        else array_push(&files, argv[i]);
    }
    if (!name || !*name) {
        array_free(&files);
        fprintf(stderr, "usage: mep-prolog-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n");
        return 2;
    }
    const StrView root = sv_from_cstr(dir);
    prolog_lsp_set_workspace(&root, 1);
    Str output = {0};
    for (size_t i = 0; i < files.len && !output.len; ++i) {
        Str source = {0};
        if (read_file(files.items[i], &source)) {
            PrologLspDocument *doc = prolog_lsp_document_from_text(str_view(&source), sv_from_cstr(files.items[i]));
            str_free(&output);
            output = prolog_lsp_documentation(doc, sv_from_cstr(name), prolog_lsp_swipl_module);
            prolog_lsp_document_free(doc);
        }
        str_free(&source);
    }
    array_free(&files);
    if (!output.len) {
        str_free(&output);
        output = prolog_lsp_documentation(NULL, sv_from_cstr(name), prolog_lsp_swipl_module);
    }
    const bool found = output.len != 0;
    if (found) puts(str_cstr(&output));
    else fprintf(stderr, "mep-prolog-lsp: no documentation for %s\n", name);
    str_free(&output);
    return found ? 0 : 1;
}

static int outline(int argc, char **argv) {
    if (!argc) {
        fprintf(stderr, "usage: mep-prolog-lsp --outline FILE\n");
        return 2;
    }
    Str source = {0};
    if (!read_input(argv[0], &source)) {
        str_free(&source);
        return 2;
    }
    PrologLspDocument *doc = prolog_lsp_document_from_text(str_view(&source), sv_from_cstr(strcmp(argv[0], "-") ? argv[0] : ""));
    str_free(&source);
    PrologOutline rows = prolog_lsp_outline(&doc->decls->native);
    for (size_t i = 0; i < rows.len; ++i) {
        const PrologOutlineRow *row = &rows.items[i];
        printf("0\t%s\t%s\t%d\t%s\t%s\n", row->kind, str_cstr(&row->name), row->line + 1,
               str_cstr(&row->signature), str_cstr(&row->summary));
    }
    prolog_lsp_outline_free(&rows);
    prolog_lsp_document_free(doc);
    return 0;
}

static int lint(int argc, char **argv) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (argc ? argc : 1); ++i) {
        const char *path = argc ? argv[i] : "-";
        Str source = {0};
        if (read_input(path, &source)) {
            PrologLspDocument *doc = prolog_lsp_document_from_text(str_view(&source), sv_from_cstr(strcmp(path, "-") ? path : ""));
            PrologDiagnostics diagnostics = prolog_lsp_all_diagnostics(doc);
            for (size_t j = 0; j < diagnostics.len; ++j) {
                const PrologDiagnostic *d = &diagnostics.items[j];
                Str line = prolog_lsp_format_diagnostic(sv_from_cstr(path), d->line, d->col,
                                                     d->warning ? 2 : 1,
                                                    sv_from_cstr(d->code), str_view(&d->message));
                puts(str_cstr(&line));
                str_free(&line);
                failed = true;
            }
            prolog_lsp_tree_diagnostics_free(&diagnostics);
            prolog_lsp_document_free(doc);
        } else {
            unreadable = true;
        }
        str_free(&source);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

int prolog_lsp_cli(int argc, char **argv) {
    if (argc <= 1 || !strcmp(argv[1], "--stdio")) return -1;
    const char *flag = argv[1];
    if (!strcmp(flag, "--lint")) return lint(argc - 2, argv + 2);
    if (!strcmp(flag, "--doc")) return documentation(argc - 2, argv + 2);
    if (!strcmp(flag, "--outline")) return outline(argc - 2, argv + 2);
    if (!strcmp(flag, "--help") || !strcmp(flag, "-h")) {
        puts("usage: mep-prolog-lsp                  run the language server on stdio\n"
             "       mep-prolog-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
             "       mep-prolog-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
             "       mep-prolog-lsp --outline FILE   the file's declarations (depth kind name line signature summary)");
        return 0;
    }
    fprintf(stderr, "mep-prolog-lsp: unknown argument %s (try --help)\n", flag);
    return 2;
}
