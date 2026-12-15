#include "perl_lsp_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "perl_format.h"
#include "pl_dialect.h"

PerlLspDocument *perl_lsp_analyze_text(StrView text, StrView filename) {
    typedef ARRAY(StrView) Lines;
    Lines lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    PerlLspDocument *doc = perl_lsp_analyze(lines.items, lines.len, filename);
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
    fprintf(stderr, "mep-perl-lsp: cannot read %s\n", path);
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
        PerlLspDocument *doc = perl_lsp_analyze_text(str_view(&text), filename(path));
        PerlSyntaxDiagnostics ds = perl_lsp_diagnostics(doc);
        for (size_t j = 0; j < ds.len; ++j) {
            const PerlSyntaxDiagnostic *d = &ds.items[j];
            Str line = perl_lsp_format_diagnostic(sv_from_cstr(path), d, "error");
            puts(str_cstr(&line));
            str_free(&line);
            failed = true;
        }
        perl_lsp_syntax_diagnostics_free(&ds);
        perl_lsp_document_free(doc);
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
        fputs("usage: mep-perl-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n", stderr);
        array_free(&files);
        return 2;
    }
    const StrView root = sv_from_cstr(dir);
    perl_lsp_workspace_set(&root, 1);
    Str out = STR_INIT;
    for (size_t i = 0; i < files.len && !out.len; ++i) {
        Str source = STR_INIT;
        if (read_file(files.items[i], &source)) {
            PerlLspDocument *doc = perl_lsp_analyze_text(str_view(&source), sv_from_cstr(files.items[i]));
            str_free(&out);
            out = perl_lsp_documentation(doc, sv_from_cstr(name));
            perl_lsp_document_free(doc);
        }
        str_free(&source);
    }
    if (!out.len) {
        str_free(&out);
        out = perl_lsp_documentation(NULL, sv_from_cstr(name));
    }
    const int status = out.len ? 0 : 1;
    if (out.len) puts(str_cstr(&out));
    else fprintf(stderr, "mep-perl-lsp: no documentation for %s\n", name);
    str_free(&out);
    array_free(&files);
    return status;
}

static int outline(int argc, char **argv) {
    if (!argc) {
        fputs("usage: mep-perl-lsp --outline FILE\n", stderr);
        return 2;
    }
    Str text = STR_INIT;
    if (!read_or_report(argv[0], &text)) {
        str_free(&text);
        return 2;
    }
    PerlLspDocument *doc = perl_lsp_analyze_text(str_view(&text), filename(argv[0]));
    PerlOutlineRows result = perl_lsp_outline(doc);
    for (size_t i = 0; i < result.len; ++i) {
        const PerlOutlineRow *row = &result.items[i];
        printf("%d\t%.*s\t%.*s\t%d\t%.*s\t%s\n", row->depth,
               (int)row->kind.len, row->kind.ptr, (int)row->name.len, row->name.ptr, row->line + 1,
               (int)row->signature.len, row->signature.ptr, str_cstr(&row->summary));
    }
    perl_lsp_outline_free(&result);
    perl_lsp_document_free(doc);
    str_free(&text);
    return 0;
}

static int format_files(int argc, char **argv) {
    PerlFormatOptions options = {.width = 100};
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
        } else if (!(strlen(path) > 3 && sv_ends_with(sv_from_cstr(path), SV_LIT(".pm"))) &&
                   strcmp(pl_dialect(str_view(&source)), "perl")) {
            fprintf(stderr, "%s: reads as Prolog, not Perl: not formatted\n", path);
            status = 1;
        } else {
            PerlFormatResult result;
            perl_format(str_view(&source), &options, &result);
            if (result.ok) fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
            else {
                fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
                status = 1;
            }
            perl_format_result_free(&result);
        }
        str_free(&source);
    }
    array_free(&files);
    return status;
}

int perl_lsp_cli(int argc, char **argv) {
    const char *mode = argv[0];
    --argc;
    ++argv;
    if (!strcmp(mode, "--lint")) return lint(argc, argv);
    if (!strcmp(mode, "--doc")) return documentation(argc, argv);
    if (!strcmp(mode, "--outline")) return outline(argc, argv);
    if (!strcmp(mode, "--format")) return format_files(argc, argv);
    if (!strcmp(mode, "--help") || !strcmp(mode, "-h")) {
        fputs("usage: mep-perl-lsp                  run the language server on stdio\n"
              "       mep-perl-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
              "       mep-perl-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's POD as Markdown\n"
              "       mep-perl-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n"
              "       mep-perl-lsp --format [--indent N] FILE...  the files formatted\n", stdout);
        return 0;
    }
    fprintf(stderr, "mep-perl-lsp: unknown argument %s (try --help)\n", mode);
    return 2;
}
