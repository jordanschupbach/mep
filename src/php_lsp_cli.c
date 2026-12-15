#include "php_lsp_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "php_format.h"
#include "php_lsp_document.h"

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
    fprintf(stderr, "mep-php-lsp: cannot read %s\n", path);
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
        fprintf(stderr, "usage: mep-php-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n");
        return 2;
    }
    const StrView root = sv_from_cstr(dir);
    php_lsp_index_set(&root, 1);
    Str output = {0};
    for (size_t i = 0; i < files.len && !output.len; ++i) {
        Str source = {0};
        if (read_file(files.items[i], &source)) {
            PhpLspDocument *doc = php_lsp_document_from_text(str_view(&source), sv_from_cstr(files.items[i]));
            str_free(&output);
            output = php_lsp_document_doc(doc, sv_from_cstr(name));
            php_lsp_document_free(doc);
        }
        str_free(&source);
    }
    array_free(&files);
    if (!output.len) {
        str_free(&output);
        output = php_lsp_document_doc(NULL, sv_from_cstr(name));
    }
    const bool found = output.len != 0;
    if (found) puts(str_cstr(&output));
    else fprintf(stderr, "mep-php-lsp: no documentation for %s\n", name);
    str_free(&output);
    return found ? 0 : 1;
}

static int outline(int argc, char **argv) {
    if (!argc) {
        fprintf(stderr, "usage: mep-php-lsp --outline FILE\n");
        return 2;
    }
    Str source = {0};
    if (!read_input(argv[0], &source)) {
        str_free(&source);
        return 2;
    }
    PhpLspDocument *doc = php_lsp_document_from_text(str_view(&source), sv_from_cstr(strcmp(argv[0], "-") ? argv[0] : ""));
    str_free(&source);
    const size_t count = php_lsp_document_symbol_count(doc);
    for (size_t i = 0; i < count; ++i) {
        PhpOutline row;
        if (!php_lsp_document_outline_at(doc, i, &row)) break;
        printf("%d\t%s\t%s\t%d\t", row.depth, row.kind, str_cstr(&row.name), row.line + 1);
        if (row.signature.len) fwrite(row.signature.ptr, 1, row.signature.len, stdout);
        printf("\t%s\n", str_cstr(&row.summary));
        str_free(&row.name);
        str_free(&row.summary);
    }
    php_lsp_document_free(doc);
    return 0;
}

static int format_files(int argc, char **argv) {
    PhpFormatOptions opts = {.width = 120, .indent = 4};
    ARRAY(const char *) files = ARRAY_INIT;
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--indent") && i + 1 < argc) opts.indent = atoi(argv[++i]);
        else array_push(&files, argv[i]);
    }
    if (!files.len) array_push(&files, "-");
    int status = 0;
    for (size_t i = 0; i < files.len; ++i) {
        const char *path = files.items[i];
        Str source = {0};
        if (read_input(path, &source)) {
            PhpFormatResult result = {0};
            php_format(str_view(&source), &opts, &result);
            if (result.ok) fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
            else {
                fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
                status = 1;
            }
            php_format_result_free(&result);
        } else {
            status = 2;
        }
        str_free(&source);
    }
    array_free(&files);
    return status;
}

static int lint(int argc, char **argv) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (argc ? argc : 1); ++i) {
        const char *path = argc ? argv[i] : "-";
        Str source = {0};
        if (read_input(path, &source)) {
            PhpLspDocument *doc = php_lsp_document_from_text(str_view(&source), sv_from_cstr(strcmp(path, "-") ? path : ""));
            PhpSyntaxDiagnostics diagnostics = php_lsp_document_diagnostics(doc);
            for (size_t j = 0; j < diagnostics.len; ++j) {
                const PhpSyntaxDiagnostic *d = &diagnostics.items[j];
                Str line = php_lsp_format_diagnostic(sv_from_cstr(path), &d->range, 1,
                                                    sv_from_cstr(d->code), str_view(&d->message));
                puts(str_cstr(&line));
                str_free(&line);
                failed = true;
            }
            php_lsp_syntax_diagnostics_free(&diagnostics);
            php_lsp_document_free(doc);
        } else {
            unreadable = true;
        }
        str_free(&source);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

int php_lsp_cli(int argc, char **argv) {
    if (argc <= 1 || !strcmp(argv[1], "--stdio")) return -1;
    const char *flag = argv[1];
    if (!strcmp(flag, "--lint")) return lint(argc - 2, argv + 2);
    if (!strcmp(flag, "--doc")) return documentation(argc - 2, argv + 2);
    if (!strcmp(flag, "--outline")) return outline(argc - 2, argv + 2);
    if (!strcmp(flag, "--format")) return format_files(argc - 2, argv + 2);
    if (!strcmp(flag, "--help") || !strcmp(flag, "-h")) {
        puts("usage: mep-php-lsp                  run the language server on stdio\n"
             "       mep-php-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
             "       mep-php-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
             "       mep-php-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n"
             "       mep-php-lsp --format [--indent N] FILE...  the files formatted");
        return 0;
    }
    fprintf(stderr, "mep-php-lsp: unknown argument %s (try --help)\n", flag);
    return 2;
}
