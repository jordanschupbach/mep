#include "ocaml_lsp_cli.h"

#include <stdio.h>
#include <string.h>

#include "base/fs.h"
#include "ocaml_lsp_analysis.h"

static Str absolute_path(StrView path) {
    if (!path.len) return (Str){0};
    if (path_is_absolute(path)) return str_from(path);
    Str cwd = STR_INIT;
    if (!fs_cwd(&cwd)) return cwd;
    Str absolute = path_join(str_view(&cwd), path);
    str_free(&cwd);
    return absolute;
}

static void read_stdin(Str *text) {
    char buf[4096];
    size_t count;
    while ((count = fread(buf, 1, sizeof buf, stdin)) != 0) str_append_n(text, buf, count);
}

static int lint(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (count ? count : 1); ++i) {
        const char *path = count ? paths[i] : "-";
        const bool stdin_input = strcmp(path, "-") == 0;
        Str text = STR_INIT;
        if (stdin_input) {
            read_stdin(&text);
        } else if (!fs_read_file(path, &text)) {
            fprintf(stderr, "mep-ocaml-lsp: cannot read %s\n", path);
            str_free(&text);
            unreadable = true;
            continue;
        }
        Str absolute = stdin_input ? (Str){0} : absolute_path(sv_from_cstr(path));
        OcamlDocument *document = ocaml_analysis_open_text(str_view(&text), str_view(&absolute));
        str_free(&absolute);
        str_free(&text);
        OcamlDiagnostics diagnostics = ocaml_analysis_diagnostics(document);
        for (size_t j = 0; j < diagnostics.len; ++j) {
            const OcamlDiagnostic *d = &diagnostics.items[j];
            Str message = ocaml_lsp_format_diagnostic(sv_from_cstr(path), (int)d->start.row,
                (int)d->start.column, d->severity, str_view(&d->message), sv_from_cstr(d->code));
            printf("%s\n", str_cstr(&message));
            str_free(&message);
            if (ocaml_lsp_diagnostic_fails(d->severity)) failed = true;
        }
        ocaml_lsp_diagnostics_free(&diagnostics);
        ocaml_analysis_close(document);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

static void append_include(Str *includes, StrView dir) {
    Str absolute = absolute_path(dir);
    str_append_cstr(includes, " -I ");
    str_append(includes, str_view(&absolute));
    str_free(&absolute);
}

static int documentation(int count, char **args) {
    const char *name = "", *context = "";
    Str includes = STR_INIT;
    for (int i = 0; i < count; ++i) {
        const StrView arg = sv_from_cstr(args[i]);
        if (sv_eq_cstr(arg, "-I") && i + 1 < count) {
            append_include(&includes, sv_from_cstr(args[++i]));
        } else if (arg.len > 2 && sv_starts_with(arg, SV_LIT("-I"))) {
            append_include(&includes, sv_tail(arg, 2));
        } else if (sv_eq_cstr(arg, "--context") && i + 1 < count) {
            context = args[++i];
        } else if (!*name) {
            name = args[i];
        }
    }
    if (!*name) {
        fprintf(stderr, "usage: mep-ocaml-lsp --doc NAME [-I DIR]... [--context FILE]\n");
        str_free(&includes);
        return 2;
    }

    Str text = STR_INIT;
    Str path = absolute_path(sv_from_cstr(*context ? context : "toplevel.ml"));
    if (includes.len) {
        str_append_cstr(&text, "(* CMD: ocaml");
        str_append(&text, str_view(&includes));
        str_append_cstr(&text, " *)");
    }
    str_free(&includes);
    if (*context) {
        Str contents = STR_INIT;
        if (fs_read_file(context, &contents)) {
            if (text.len) str_push(&text, '\n');
            str_append(&text, str_view(&contents));
        }
        str_free(&contents);
    }
    OcamlDocument *document = ocaml_analysis_open_text(str_view(&text), str_view(&path));
    str_free(&text);
    str_free(&path);
    Str markdown = ocaml_analysis_documentation(document, sv_from_cstr(name));
    ocaml_analysis_close(document);
    const bool found = markdown.len != 0;
    if (found) printf("%s\n", str_cstr(&markdown));
    else fprintf(stderr, "mep-ocaml-lsp: no documentation for %s\n", name);
    str_free(&markdown);
    return found ? 0 : 1;
}

int ocaml_lsp_run_cli(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "--stdio")) return -1;
    const char *mode = argv[1];
    if (!strcmp(mode, "--lint")) return lint(argc - 2, argv + 2);
    if (!strcmp(mode, "--doc")) return documentation(argc - 2, argv + 2);
    if (!strcmp(mode, "--help") || !strcmp(mode, "-h")) {
        printf("usage: mep-ocaml-lsp                  run the language server on stdio\n"
               "       mep-ocaml-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
               "       mep-ocaml-lsp --doc NAME [-I DIR]... [--context FILE]\n"
               "                                      NAME's documentation (Markdown)\n");
        return 0;
    }
    fprintf(stderr, "mep-ocaml-lsp: unknown argument %s (try --help)\n", mode);
    return 2;
}
