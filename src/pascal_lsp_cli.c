#include "pascal_lsp_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "base/fs.h"
#include "pascal_format.h"

PascalLspDocument *pascal_lsp_analyze_text(StrView text, StrView filename) {
    typedef ARRAY(StrView) Lines;
    Lines lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    Str path = lsp_workspace_normalize_path(filename);
    Str real = filename.len ? lsp_workspace_real_path(str_view(&path)) : (Str)STR_INIT;
    PascalLspDocument *doc = pascal_lsp_analyze(lines.items, lines.len, str_view(&path), str_view(&real));
    str_free(&path);
    str_free(&real);
    array_free(&lines);
    return doc;
}

static void read_stream(FILE *stream, Str *text) {
    char buffer[4096];
    size_t size;
    while ((size = fread(buffer, 1, sizeof(buffer), stream)) != 0) str_append_n(text, buffer, size);
}

static bool read_file(const char *path, Str *text) {
#ifdef _WIN32
    return fs_read_file(path, text);
#else
    FILE *stream = fopen(path, "rb");
    if (!stream) return false;
    read_stream(stream, text);
    fclose(stream);
    return true;
#endif
}

static bool read_all(const char *path, Str *text) {
    if (strcmp(path, "-")) return read_file(path, text);
    read_stream(stdin, text);
    return true;
}

static StrView filename(const char *path) {
    return strcmp(path, "-") ? sv_from_cstr(path) : SV_LIT("");
}

static bool read_or_report(const char *path, Str *text) {
    if (read_all(path, text)) return true;
    fprintf(stderr, "mep-pascal-lsp: cannot read %s\n", path);
    return false;
}

static int lint(int argc, char **argv) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (argc ? argc : 1); ++i) {
        const char *path = argc ? argv[i] : "-";
        Str text = STR_INIT;
        if (!read_or_report(path, &text)) {
            unreadable = true;
            str_free(&text);
            continue;
        }
        PascalLspDocument *doc = pascal_lsp_analyze_text(str_view(&text), filename(path));
        PascalSyntaxDiagnostics ds = pascal_lsp_syntax_diagnostics(doc->tree, doc->lines, doc->line_count);
        for (size_t j = 0; j < ds.len; ++j) {
            const PascalSyntaxDiagnostic *d = &ds.items[j];
            Str line = pascal_lsp_format_diagnostic(sv_from_cstr(path), &d->range, PASCAL_DIAGNOSTIC_ERROR,
                                                    str_view(&d->message), sv_from_cstr(d->code));
            puts(str_cstr(&line));
            str_free(&line);
            failed = true;
        }
        pascal_lsp_syntax_diagnostics_free(&ds);
        pascal_lsp_document_free(doc);
        str_free(&text);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

static int documentation(int argc, char **argv) {
    const char *name = "", *dir = ".";
    typedef ARRAY(const char *) Paths;
    Paths files = {0};
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) {
            ++i;
            array_push(&files, argv[i]);
        } else if (!*name) name = argv[i];
        else array_push(&files, argv[i]);
    }
    if (!*name) {
        fputs("usage: mep-pascal-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n", stderr);
        array_free(&files);
        return 2;
    }
    PascalWorkspace workspace;
    pascal_workspace_init(&workspace);
    const StrView root = sv_from_cstr(dir);
    pascal_workspace_set_roots(&workspace, &root, 1);
    Str out = STR_INIT;
    for (size_t i = 0; i < files.len && !out.len; ++i) {
        Str source = STR_INIT;
        if (read_file(files.items[i], &source)) {
            PascalLspDocument *doc = pascal_lsp_analyze_text(str_view(&source), sv_from_cstr(files.items[i]));
            str_free(&out);
            out = pascal_lsp_documentation(&workspace, doc, sv_from_cstr(name));
            pascal_lsp_document_free(doc);
        }
        str_free(&source);
    }
    if (!out.len) {
        str_free(&out);
        out = pascal_lsp_documentation(&workspace, NULL, sv_from_cstr(name));
    }
    const int status = out.len ? 0 : 1;
    if (out.len) puts(str_cstr(&out));
    else fprintf(stderr, "mep-pascal-lsp: no documentation for %s\n", name);
    str_free(&out);
    pascal_workspace_free(&workspace);
    array_free(&files);
    return status;
}

static int outline(int argc, char **argv) {
    if (!argc) {
        fputs("usage: mep-pascal-lsp --outline FILE\n", stderr);
        return 2;
    }
    Str text = STR_INIT;
    if (!read_or_report(argv[0], &text)) {
        str_free(&text);
        return 2;
    }
    PascalLspDocument *doc = pascal_lsp_analyze_text(str_view(&text), filename(argv[0]));
    PascalNativeOutline result = pascal_resolve_outline(&doc->file->view);
    for (size_t i = 0; i < result.len; ++i) {
        const PascalNativeOutlineRow *row = &result.items[i];
        printf("%d\t%s\t%s\t%d\t%s\t%s\n", row->depth, row->kind, str_cstr(&row->name), row->line + 1,
               row->signature.ptr, str_cstr(&row->summary));
    }
    pascal_resolve_outline_free(&result);
    pascal_lsp_document_free(doc);
    str_free(&text);
    return 0;
}

static int format_files(int argc, char **argv) {
    PascalFormatOptions options = {.width = 100, .indent = 2};
    typedef ARRAY(const char *) Paths;
    Paths files = {0};
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--indent") && i + 1 < argc) options.indent = atoi(argv[++i]);
        else array_push(&files, argv[i]);
    }
    if (!files.len) array_push(&files, "-");
    int status = 0;
    for (size_t i = 0; i < files.len; ++i) {
        const char *path = files.items[i];
        Str source = STR_INIT;
        if (!read_or_report(path, &source)) {
            status = 2;
        } else {
            PascalFormatResult result;
            pascal_format(str_view(&source), &options, &result);
            if (result.ok) fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
            else {
                fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
                status = 1;
            }
            pascal_format_result_free(&result);
        }
        str_free(&source);
    }
    array_free(&files);
    return status;
}

static int run(int argc, char **argv, bool print_only) {
    if (!argc) {
        fputs("usage: mep-pascal-lsp --run FILE [ARGS...]\n", stderr);
        return 2;
    }
    Str command = pascal_lsp_run_file_command(sv_from_cstr(argv[0]));
    if (print_only) {
        puts(str_cstr(&command));
        str_free(&command);
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        pascal_lsp_run_append_argument(&command, sv_from_cstr(argv[i]));
    }
    fflush(stdout);
#ifdef _WIN32
    const int status = system(str_cstr(&command)) == 0 ? 0 : 1;
    str_free(&command);
    return status;
#else
    execl("/bin/sh", "sh", "-c", str_cstr(&command), (char *)NULL);
    perror("mep-pascal-lsp: /bin/sh");
    str_free(&command);
    return 127;
#endif
}

int pascal_lsp_cli(int argc, char **argv) {
    const char *mode = argv[0];
    --argc;
    ++argv;
    if (!strcmp(mode, "--lint")) return lint(argc, argv);
    if (!strcmp(mode, "--doc")) return documentation(argc, argv);
    if (!strcmp(mode, "--outline")) return outline(argc, argv);
    if (!strcmp(mode, "--format")) return format_files(argc, argv);
    if (!strcmp(mode, "--run")) return run(argc, argv, false);
    if (!strcmp(mode, "--run-command")) return run(argc, argv, true);
    if (!strcmp(mode, "--help") || !strcmp(mode, "-h")) {
        fputs("usage: mep-pascal-lsp                  run the language server on stdio\n"
              "       mep-pascal-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
              "       mep-pascal-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
              "       mep-pascal-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n"
              "       mep-pascal-lsp --format [--indent N] FILE...  the files formatted\n"
              "       mep-pascal-lsp --run FILE [ARGS...]  compile FILE with fpc and run it\n"
              "       mep-pascal-lsp --run-command FILE  print the command --run uses\n", stdout);
        return 0;
    }
    fprintf(stderr, "mep-pascal-lsp: unknown argument %s (try --help)\n", mode);
    return 2;
}
